// The situations of the civilians (NPC_AI_DESIGN.md §14): Panic, the flight of those who run from one danger, and Escort, a VIP and
// its bodyguards.

#include "NpcSituation.h"

#include "NpcDirector.h"
#include "../Npc.h"
#include "../AreaZone.h"
#include "../SafeRoom.h"
#include "../Spatial/PostQuery.h"

#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <unordered_map>

namespace
{
	float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	// The floor of the navigation grid at a point (the point itself when the grid has nothing there).
	glm::vec3 OnGrid(const glm::vec3& point)
	{
		if (NavGrid::IsReady())
		{
			const int cell = NavGrid::FindCell(point, 2.0f);
			if (cell >= 0)
				return NavGrid::GetCell(cell).floor;
		}
		return point;
	}

	// How much of a danger a record is (14.1): the shooter in view or known, then an armed stranger, then a shot or a blast that was only heard, then a body.
	int DangerRank(const NpcRecord& record)
	{
		if (record.kind == NpcRecordKind::Person) return record.detail == "hostile" ? 3 : 2;
		return record.kind == NpcRecordKind::Event ? 1 : 0;
	}

	bool IsGunshot(const NpcRecord& record)
	{
		return record.kind == NpcRecordKind::Event && record.subject.rfind("sound:gunshot:", 0) == 0;
	}

	// Whether the straight way from `from` to `to` keeps `radius` clear of `point`.
	bool WayIsClear(const glm::vec3& from, const glm::vec3& to, const glm::vec3& point, float radius)
	{
		return PostQuery::AvoidsPoint(from, point, radius).score(PostCandidate{ -1, to }) > 0.0f;
	}
}

// ── Panic ───────────────────────────────────────────────────────────────────────────────────────────────────────

void PanicSituation::Step(NpcDirector& director, double now, float dt)
{
	const auto started = std::chrono::steady_clock::now();
	const NpcPanicTuning& tuning = NpcSituationTuning::Get().panic;

	std::vector<Runner> runners;
	const NpcRecord* freshest = nullptr;

	GatherTheRunners(director, now, runners, freshest);

	if (freshest != nullptr)
	{
		const std::string subject = NpcMind::DangerSubject(*freshest);
		const bool first = subject != dangerSubject;
		dangerSubject = subject;

		const glm::vec3 dangerAt = WhereTheDangerIs(director, freshest, subject, runners);

		if (begun == false || Flat(dangerAt, field.BuildingFor()) > tuning.rebuildDistance)
		{
			if (begun == false)
			{
				farEnough = tuning.farStart;
				shotHandled = -1.0e9;
			}

			field.Begin(dangerAt, tuning, farEnough);
			begun = true;
		}

		PushTheDangerFartherOut(director, subject, first, runners);

		field.Advance();

		ResolveTheCrowdLoad(now, runners);
	}

	PushTheRunnersApart(tuning, freshest, runners);

	stepMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
}

// Who is running: the members that are still acting and where they are, and the freshest danger any of them knows of.
void PanicSituation::GatherTheRunners(NpcDirector& director, double now, std::vector<Runner>& runners, const NpcRecord*& freshest)
{
	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		runners.push_back({ &member, npc->Position });

		// Where the danger is: the shooter (a hostile, then an armed stranger, then a shot heard, then a body), the freshest record of that kind that
		// any member holds.
		const NpcRecord* danger = npc->GetMind().Danger(now);
		if (danger != nullptr && (freshest == nullptr || DangerRank(*danger) > DangerRank(*freshest)
			|| (DangerRank(*danger) == DangerRank(*freshest) && danger->time > freshest->time)))
			freshest = danger;
	}
}

// Where it is: the newest that any member knows of that same danger, seen or only heard, so a shooter that walks on while it fires is
// followed. A shot heard is placed off by a part of the distance (the farther, the more), so of what the members took in at about the same
// moment the crowd goes by the surest: a sighting, else the one who heard it from nearest. Otherwise every shot would move the danger by
// the blur alone, and the field and the crowd with it.
glm::vec3 PanicSituation::WhereTheDangerIs(NpcDirector& director, const NpcRecord* freshest, const std::string& subject, const std::vector<Runner>& runners)
{
	const std::string sound = "sound:gunshot:" + subject;

	struct Sighting
	{
		glm::vec3 position;
		double time = -1.0e9;
		float blur = 0.0f; // 0 for a sighting, else how far the one who heard it stood
	};

	std::vector<Sighting> sightings;
	double newest = freshest->time;

	for (const Runner& runner : runners)
	{
		const Npc* npc = director.FindActing(runner.member->npcId);
		if (npc == nullptr) continue;

		for (const NpcRecord& record : npc->GetMind().memory.Records())
		{
			const bool seen = record.kind == NpcRecordKind::Person && record.subject == subject;
			const bool heard = IsGunshot(record) && record.subject == sound;
			if (seen == false && heard == false) continue;

			sightings.push_back({ record.position, record.time, seen ? 0.0f : Flat(npc->Position, record.position) });
			newest = std::max(newest, record.time);
		}
	}

	glm::vec3 dangerAt = freshest->position;
	float surest = 1.0e9f;
	for (const Sighting& sighting : sightings)
	{
		if (sighting.time < newest - 0.5 || sighting.blur >= surest) continue;
		surest = sighting.blur;
		dangerAt = sighting.position;
	}

	return dangerAt;
}

// The shooting goes on: every shot of the danger that a member hears after this moves "far enough" out, and the crowd on with it. The shots
// there already were when the danger was first known do not count (the start is `farStart`), and neither do the ones of a danger that is
// new to the situation.
void PanicSituation::PushTheDangerFartherOut(NpcDirector& director, const std::string& subject, bool first, const std::vector<Runner>& runners)
{
	const NpcPanicTuning& tuning = NpcSituationTuning::Get().panic;

	std::vector<double> shots;
	for (const Runner& runner : runners)
	{
		const Npc* npc = director.FindActing(runner.member->npcId);
		if (npc == nullptr) continue;

		for (const NpcRecord& record : npc->GetMind().memory.Records())
		{
			if (IsGunshot(record) && NpcMind::DangerSubject(record) == subject && record.time > shotHandled + 0.01)
				shots.push_back(record.time);
		}
	}

	if (shots.empty() == false)
	{
		std::sort(shots.begin(), shots.end());

		int fresh = 0;
		double last = -1.0e9;
		for (const double time : shots)
		{
			fresh += time - last > 0.05 ? 1 : 0;
			last = time;
		}

		if (first == false)
		{
			farEnough = std::min(farEnough + tuning.farPerShot * static_cast<float>(fresh), tuning.maxRadius);
			field.SetFar(farEnough);
		}
		shotHandled = shots.back();
	}
}

// The load of the crowd on the narrow ways, so that the next solve sends part of it another way.
void PanicSituation::ResolveTheCrowdLoad(double now, const std::vector<Runner>& runners)
{
	const NpcPanicTuning& tuning = NpcSituationTuning::Get().panic;

	if (field.Ready() == false || field.Busy() || now - resolvedAt < tuning.resolveInterval) return;

	std::vector<glm::vec3> crowd;
	crowd.reserve(runners.size());
	for (const Runner& runner : runners)
		crowd.push_back(runner.position);

	field.Resolve(crowd);
	resolvedAt = now;
}

// Neighbours push each other apart: the field says where each of them goes, this keeps them from running through one another.
void PanicSituation::PushTheRunnersApart(const NpcPanicTuning& tuning, const NpcRecord* freshest, const std::vector<Runner>& runners)
{
	std::unordered_map<int64_t, std::vector<int>> grid;
	const float square = std::max(0.1f, tuning.separationRadius);
	const auto key = [square](const glm::vec3& position)
	{
		return (static_cast<int64_t>(std::floor(position.x / square)) << 32) ^ static_cast<int64_t>(static_cast<uint32_t>(static_cast<int>(std::floor(position.z / square))));
	};

	for (size_t i = 0; i < runners.size(); ++i)
		grid[key(runners[i].position)].push_back(static_cast<int>(i));

	for (size_t i = 0; i < runners.size(); ++i)
	{
		SituationMember& member = *runners[i].member;
		const glm::vec3& position = runners[i].position;

		member.order.flee = freshest != nullptr ? field.Step(position) : FleeStep();
		if (member.order.flee.state != FleeStep::State::Flow) continue;

		glm::vec3 push = glm::vec3(0.0f);
		const int cx = static_cast<int>(std::floor(position.x / square));
		const int cz = static_cast<int>(std::floor(position.z / square));

		for (int dx = -1; dx <= 1; ++dx)
		{
			for (int dz = -1; dz <= 1; ++dz)
			{
				const auto found = grid.find((static_cast<int64_t>(cx + dx) << 32) ^ static_cast<int64_t>(static_cast<uint32_t>(cz + dz)));
				if (found == grid.end()) continue;

				for (const int other : found->second)
				{
					if (other == static_cast<int>(i)) continue;

					const glm::vec3 away = MathHelper::XZ(position - runners[other].position);
					const float distance = glm::length(away);
					if (distance < tuning.separationRadius)
						push += (distance > 0.01f ? away / distance : glm::vec3(1.0f, 0.0f, 0.0f)) * (1.0f - distance / tuning.separationRadius);
				}
			}
		}

		const glm::vec3 direction = member.order.flee.direction + push * tuning.separationWeight;
		if (glm::length(direction) > 0.01f)
			member.order.flee.direction = glm::normalize(direction);
	}
}

std::string PanicSituation::Describe(double now) const
{
	int flowing = 0;
	for (const SituationMember& member : members)
		flowing += member.order.flee.state == FleeStep::State::Flow ? 1 : 0;

	char text[128];
	snprintf(text, sizeof(text), "%d running, %d on the field (%d cells, far enough %.0f m), %.2f ms", static_cast<int>(members.size()), flowing,
		field.Cells(), field.Far(), stepMs);
	return text;
}

// ── Escort ──────────────────────────────────────────────────────────────────────────────────────────────────────

// Where the VIP is: what its bodyguards last saw of it (the freshest record). A VIP with nobody who has seen it knows where it is
// itself, which is all the evacuation of a VIP without bodyguards needs.
bool EscortSituation::FindVip(NpcDirector& director, glm::vec3& position) const
{
	const NpcRecord* best = nullptr;

	for (const SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || npc->GetProfile().bodyguard == false) continue;

		const NpcRecord* record = npc->GetMind().memory.Find(subject, NpcRecordKind::Ally);
		if (record != nullptr && (best == nullptr || record->time > best->time))
			best = record;
	}

	if (best != nullptr)
	{
		position = OnGrid(best->position);
		return true;
	}

	if (const Npc* vip = director.FindActing(subject))
	{
		position = vip->Position;
		return true;
	}

	return false;
}

// A danger near the VIP that a member knows of (its own memory): the newest of them is where the threat is.
bool EscortSituation::FindThreat(NpcDirector& director, const glm::vec3& vip, double now)
{
	const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;
	const NpcRecord* best = nullptr;

	for (const SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		const NpcRecord* danger = npc->GetMind().Danger(now);
		if (danger == nullptr || now - danger->time > tuning.threatAge || Flat(danger->position, vip) > tuning.threatDistance) continue;

		if (best == nullptr || danger->time > best->time)
			best = danger;
	}

	if (best == nullptr) return false;

	threat = best->position;
	lastThreatAt = now;
	return true;
}

// The nearest safe room whose way from the VIP keeps clear of the threat; with none, the one farthest from the threat.
void EscortSituation::ChooseRoom(const glm::vec3& vip)
{
	const float avoid = NpcSituationTuning::Get().escort.avoidRadius;

	const SafeRoom* nearest = nullptr;
	const SafeRoom* farthest = nullptr;
	float nearestDistance = std::numeric_limits<float>::max();
	float farthestDistance = 0.0f;

	// A room of a zone is for the VIPs in that zone.
	const AreaZone* zoneOfVip = AreaZone::At(vip);

	for (const SafeRoom* candidate : SafeRoom::All())
	{
		if (candidate->Zone().empty() == false && (zoneOfVip == nullptr || zoneOfVip->Name != candidate->Zone())) continue;

		const glm::vec3 place = candidate->StandingPlace();

		if (WayIsClear(vip, place, threat, avoid) && Flat(vip, place) < nearestDistance)
		{
			nearestDistance = Flat(vip, place);
			nearest = candidate;
		}

		if (Flat(threat, place) > farthestDistance)
		{
			farthestDistance = Flat(threat, place);
			farthest = candidate;
		}
	}

	room = nearest != nullptr ? nearest : farthest;
}

// A slot behind the VIP, spread to the sides by how many there are, with the sector it covers: outward from the VIP.
void EscortSituation::PlanSlot(SituationMember& member, int index, int count, const glm::vec3& vip)
{
	const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

	const float yaw = (static_cast<float>(index) - static_cast<float>(count - 1) * 0.5f) * tuning.slotSpread;
	const glm::vec3 outward = MathHelper::RotateVector(-heading, glm::vec3(0.0f, yaw, 0.0f));
	const float distance = tuning.slotMin + (tuning.slotMax - tuning.slotMin) * static_cast<float>(index % 2);

	member.post = OnGrid(vip + outward * distance);
	member.postThreat = vip;
	member.hasPost = true;

	member.order.hasDestination = true;
	member.order.destination = member.post;
	member.order.hasLook = true;
	member.order.look = member.post + outward * 8.0f;
}

void EscortSituation::Step(NpcDirector& director, double now, float dt)
{
	const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

	glm::vec3 vip;
	if (FindVip(director, vip) == false)
	{
		for (SituationMember& member : members)
			member.order = NpcOrder();
		return;
	}

	UpdateTheHeading(vip);

	FindThreat(director, vip, now);

	evacuating = now - lastThreatAt <= tuning.clearAfter && SafeRoom::All().empty() == false;
	if (evacuating == false)
		room = nullptr;

	glm::vec3 roomPlace = glm::vec3(0.0f);
	bool arrived = false;

	if (evacuating)
		PlanTheWayToTheRoom(vip, roomPlace, arrived);

	SituationMember* vipMember = nullptr;
	std::vector<SituationMember*> guards = GatherTheGuards(director, vipMember);

	if (vipMember != nullptr)
		OrderTheVip(vipMember, roomPlace);

	SituationMember* lead = nullptr;
	SituationMember* rear = nullptr;
	PickTheLeadAndTheRear(director, guards, roomPlace, arrived, lead, rear);

	const int holders = CountTheSlots(guards, lead, rear);

	// A bodyguard that joins or leaves moves everyone's slot.
	if (holders != slotsFor)
	{
		for (SituationMember* member : guards)
			member->hasPost = false;
		slotsFor = holders;
	}

	int index = 0;
	for (SituationMember* member : guards)
	{
		if (member == lead)
			OrderTheLead(member, roomPlace);
		else if (member == rear)
			OrderTheRear(member, vip, tuning);
		else
		{
			OrderTheEscort(*member, index, holders, vip);
			++index;
		}
	}
}

// The way the VIP goes, worked out from where it was last: the formation is behind that.
void EscortSituation::UpdateTheHeading(const glm::vec3& vip)
{
	if (headingKnown == false)
	{
		headingFrom = vip;
		headingKnown = true;
	}
	else if (Flat(vip, headingFrom) > 0.5f)
	{
		heading = glm::normalize(MathHelper::XZ(vip - headingFrom));
		headingFrom = vip;
	}
}

// Where the VIP is to stand in the room, and whether it is there already.
void EscortSituation::PlanTheWayToTheRoom(const glm::vec3& vip, glm::vec3& roomPlace, bool& arrived)
{
	const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

	if (room != nullptr)
	{
		roomPlace = room->StandingPlace();
		arrived = Flat(vip, roomPlace) <= tuning.arriveRadius * 2.0f;
	}

	// The way to the room runs into the threat now (and the VIP is not there yet): another room.
	if (room == nullptr || (arrived == false && WayIsClear(vip, roomPlace, threat, tuning.avoidRadius) == false))
		ChooseRoom(vip);

	// No room is for the zone the VIP stands in: there is nowhere to take it.
	if (room == nullptr)
	{
		evacuating = false;
	}
	else
	{
		roomPlace = room->StandingPlace();
		arrived = Flat(vip, roomPlace) <= tuning.arriveRadius * 2.0f;
	}
}

// The bodyguards, in the order their ids come (so the slots do not change from frame to frame), and the VIP's own member.
std::vector<SituationMember*> EscortSituation::GatherTheGuards(NpcDirector& director, SituationMember*& vipMember)
{
	std::vector<SituationMember*> guards;

	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		if (member.npcId == subject)
			vipMember = &member;
		else if (npc->GetProfile().bodyguard)
			guards.push_back(&member);
	}

	std::sort(guards.begin(), guards.end(), [](const SituationMember* a, const SituationMember* b) { return a->npcId < b->npcId; });

	return guards;
}

// The VIP has no post of its own: while it is evacuating it is told where to stand.
void EscortSituation::OrderTheVip(SituationMember* vipMember, const glm::vec3& roomPlace)
{
	vipMember->order = NpcOrder();
	if (evacuating)
	{
		vipMember->order.role = NpcRole::Evacuee;
		vipMember->order.hasDestination = true;
		vipMember->order.destination = roomPlace;
	}
}

// The lead is the bodyguard nearest the room and runs ahead to it; the rear is the nearest one to the threat that is not the lead, and
// stands between it and the VIP. The VIP that is there already has neither.
void EscortSituation::PickTheLeadAndTheRear(NpcDirector& director, const std::vector<SituationMember*>& guards, const glm::vec3& roomPlace, bool arrived, SituationMember*& lead, SituationMember*& rear)
{
	if (evacuating == false || arrived || guards.empty()) return;

	float best = std::numeric_limits<float>::max();
	for (SituationMember* member : guards)
	{
		const float distance = Flat(director.FindActing(member->npcId)->Position, roomPlace);
		if (distance < best)
		{
			best = distance;
			lead = member;
		}
	}

	best = std::numeric_limits<float>::max();
	for (SituationMember* member : guards)
	{
		const float distance = Flat(director.FindActing(member->npcId)->Position, threat);
		if (member != lead && distance < best)
		{
			best = distance;
			rear = member;
		}
	}
}

// How many bodyguards are left to give a slot to: the lead and the rear are off the formation.
int EscortSituation::CountTheSlots(const std::vector<SituationMember*>& guards, const SituationMember* lead, const SituationMember* rear) const
{
	int holders = 0;
	for (const SituationMember* member : guards)
		holders += member == lead || member == rear ? 0 : 1;

	return holders;
}

// The lead runs ahead to the room, looking at the threat it is leaving.
void EscortSituation::OrderTheLead(SituationMember* member, const glm::vec3& roomPlace)
{
	member->order = NpcOrder();
	member->order.role = NpcRole::Lead;
	member->order.hasDestination = true;
	member->order.destination = roomPlace;
	member->order.hasLook = true;
	member->order.look = threat;
	member->hasPost = false;
}

// The rear stands between the VIP and the threat, at the distance the tuning says, and watches it.
void EscortSituation::OrderTheRear(SituationMember* member, const glm::vec3& vip, const NpcEscortTuning& tuning)
{
	const glm::vec3 toThreat = MathHelper::XZ(threat - vip);
	const glm::vec3 direction = glm::length(toThreat) > 0.01f ? glm::normalize(toThreat) : heading;

	member->order = NpcOrder();
	member->order.role = NpcRole::Rear;
	member->order.hasDestination = true;
	member->order.destination = OnGrid(vip + direction * tuning.rearDistance);
	member->order.hasLook = true;
	member->order.look = threat;
	member->hasPost = false;
}

// On its slot of the formation round the VIP, kept until the VIP has moved away from it or the slots have changed.
void EscortSituation::OrderTheEscort(SituationMember& member, int index, int holders, const glm::vec3& vip)
{
	const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

	if (member.hasPost == false || Flat(member.postThreat, vip) > tuning.slotKeep || member.order.role != NpcRole::Escort)
	{
		member.order = NpcOrder();
		member.order.role = NpcRole::Escort;
		PlanSlot(member, index, holders, vip);
	}
}

std::string EscortSituation::Describe(double now) const
{
	char text[96];
	snprintf(text, sizeof(text), "%d members%s", static_cast<int>(members.size()), evacuating ? ", evacuating" : "");
	return text;
}
