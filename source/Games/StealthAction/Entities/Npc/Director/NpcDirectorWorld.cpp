// What the director keeps of the world (NPC_AI_DESIGN.md §6.4, §17 and §18): the areas and the alarms rung in
// them, the factions with their reputation and their crimes, and the identity of the people and the powers of the
// player.

#include "NpcDirector.h"

#include "../AlarmPoint.h"
#include "../AreaZone.h"
#include "../Npc.h"
#include "../NpcPerf.h"
#include "../../Player/Player.hpp"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <LevelObjectFactory.h>
#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <Time.hpp>

#include <imgui/imgui.h>

#include <tracy/tracy/Tracy.hpp>

#include <algorithm>
#include <cmath>
#include <functional>

namespace
{
	float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	// Where the area is told the intruder is: a fixed offset from the truth (the same intruder and the same alarm always give
	// the same answer), between the minimum and the radius of the data, on the navigation grid. Not the exact place.
	glm::vec3 RoughPosition(const glm::vec3& truth, const std::string& subject, int alarmNumber, const NpcAlarmTuning& tuning)
	{
		const size_t hash = std::hash<std::string>()(subject) ^ (static_cast<size_t>(alarmNumber) * 0x9E3779B97F4A7C15ull);
		const float first = static_cast<float>((hash >> 8) & 0xFFFF) / 65535.0f;
		const float second = static_cast<float>((hash >> 32) & 0xFFFF) / 65535.0f;

		const float distance = tuning.roughRadius * (tuning.roughMinFraction + (1.0f - tuning.roughMinFraction) * first);
		const float angle = second * glm::two_pi<float>();

		// A direction that leads somewhere walkable: turn on in sixths of a circle until the grid has a cell there.
		for (int turn = 0; turn < 6; ++turn)
		{
			const float a = angle + static_cast<float>(turn) * glm::pi<float>() / 3.0f;
			const glm::vec3 point = truth + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * distance;

			if (NavGrid::IsReady() == false) return point;

			const int cell = NavGrid::FindCell(point, 2.0f);
			if (cell >= 0)
				return NavGrid::GetCell(cell).floor;
		}

		return truth;
	}

	const NpcFloorRule& RuleFor(const NpcFloorsTuning& tuning, NpcAreaEvent type)
	{
		switch (type)
		{
		case NpcAreaEvent::BodyFound: return tuning.bodyFound;
		case NpcAreaEvent::Fight: return tuning.fight;
		case NpcAreaEvent::Power: return tuning.power;
		case NpcAreaEvent::Alarm: return tuning.alarm;
		default: return tuning.noise;
		}
	}
}

// ── Areas and alarms ────────────────────────────────────────────────────────────────────────────────────────────

// What happens in a named zone keeps the whole zone on alert; elsewhere, the circle round it.
void NpcDirector::RaiseAreaEvent(NpcAreaEvent type, const glm::vec3& position, double now)
{
	const AreaZone* zone = AreaZone::At(position);

	RaiseFloor(type, position, NpcSituationTuning::Get().floors.radius, zone != nullptr ? zone->Name : std::string(), now);
}

void NpcDirector::RaiseFloor(NpcAreaEvent type, const glm::vec3& position, float radius, const std::string& zone, double now)
{
	const NpcFloorRule& rule = RuleFor(NpcSituationTuning::Get().floors, type);

	const NpcAlert level = NpcAlertByName(rule.level);
	if (level == NpcAlert::Calm) return;

	// The same kind of event close by keeps the area it already has; it only holds the floor for longer.
	for (AreaFloor& floor : floors)
	{
		if (floor.type != type || floor.zone != zone) continue;
		if (zone.empty() && Flat(floor.center, position) > floor.radius * 0.5f) continue;

		if (rule.duration < 0.0f)
			floor.until = -1.0;
		else if (floor.until >= 0.0)
			floor.until = std::max(floor.until, now + rule.duration);

		return;
	}

	AreaFloor floor;
	floor.type = type;
	floor.zone = zone;
	floor.center = position;
	floor.radius = radius;
	floor.level = level;
	floor.then = NpcAlertByName(rule.then);
	floor.until = rule.duration < 0.0f ? -1.0 : now + rule.duration;
	floors.push_back(floor);
}

NpcAlert NpcDirector::FloorAt(const glm::vec3& position, double now) const
{
	NpcAlert result = NpcAlert::Calm;

	for (const AreaFloor& floor : floors)
	{
		if (floor.zone.empty())
		{
			if (glm::distance(floor.center, position) > floor.radius) continue;
		}
		else
		{
			const AreaZone* zone = AreaZone::Find(floor.zone);
			if (zone == nullptr || zone->Contains(position) == false) continue;
		}

		result = std::max(result, floor.until < 0.0 || now < floor.until ? floor.level : floor.then);
	}

	return result;
}

bool NpcDirector::AlarmActive(const AlarmPoint& point, double now) const
{
	for (const AreaFloor& floor : floors)
	{
		if (floor.type == NpcAreaEvent::Alarm && floor.zone.empty() && glm::distance(floor.center, point.Position) < 1.0f && (floor.until < 0.0 || now < floor.until))
			return true;
	}
	return false;
}

bool NpcDirector::ReservesCalled(const AlarmPoint& point) const
{
	return std::find(bellsCalled.begin(), bellsCalled.end(), point.Name) != bellsCalled.end();
}

// ── Factions, reputation and crimes ─────────────────────────────────────────────────────────────────────────────

NpcRelation NpcDirector::RelationOf(const std::string& from, const std::string& to)
{
	if (instance != nullptr)
	{
		const auto changed = instance->relations.find(from + ">" + to);
		if (changed != instance->relations.end())
			return changed->second == "friend" ? NpcRelation::Friend : (changed->second == "hostile" ? NpcRelation::Hostile : NpcRelation::Neutral);
	}

	return NpcFactionTable::RelationOf(from, to);
}

void NpcDirector::SetRelation(const std::string& from, const std::string& to, NpcRelation relation)
{
	relations[from + ">" + to] = relation == NpcRelation::Friend ? "friend" : (relation == NpcRelation::Hostile ? "hostile" : "neutral");
}

float NpcDirector::Reputation(const std::string& player, const std::string& faction) const
{
	const auto person = standing.find(player);
	if (person == standing.end()) return 0.0f;

	const auto found = person->second.find(faction);
	return found == person->second.end() ? 0.0f : found->second;
}

void NpcDirector::ChangeReputation(const std::string& player, const std::string& faction, float delta)
{
	const float limit = NpcFactionTable::Get().standing.limit;
	float& value = standing[player][faction];
	value = std::clamp(value + delta, -limit, limit);
}

// A faction learned of a crime (it saw it, or was told): the culprit's standing with it changes, once in the crime's cooldown.
void NpcDirector::ApplyCrime(const std::string& faction, const std::string& culprit, const std::string& crime, double now)
{
	const NpcCrimeTuning* tuning = NpcFactionTable::CrimeOf(crime);
	if (tuning == nullptr) return;

	const std::string key = faction + "|" + culprit + "|" + crime;
	const auto last = crimesApplied.find(key);
	if (last != crimesApplied.end() && now - last->second < tuning->cooldown) return;

	crimesApplied[key] = now;
	ChangeReputation(culprit, faction, tuning->reputation);

	// A power that reaches a faction is a rumour of something unnatural (16.6).
	if (crime == "powerUse")
		++unnatural[faction];
}

void NpcDirector::CommitCrime(const std::string& crime, const std::string& culprit, const std::string& victim, const glm::vec3& where)
{
	const AreaZone* zone = AreaZone::At(where);
	if (zone != nullptr && zone->Allows(crime)) return;

	NpcWitnessed seen;
	seen.crime = crime;
	seen.culprit = culprit;
	seen.identity = ApparentOf(culprit);
	seen.where = where;
	Witness(seen, victim);
}

// Whoever is looking at the culprit at this moment (but the victim) and can see the place has seen it (15.4).
void NpcDirector::Witness(const NpcWitnessed& seen, const std::string& except)
{
	for (Npc* witness : npcs)
	{
		if (witness->Id == except || witness->CanAct() == false || witness->observer == nullptr) continue;
		if (witness->GetMind().Sees(seen.culprit) == false && witness->GetMind().InView(seen.culprit) == false) continue;

		// It has to be able to see the place: in front of its eyes, with nothing in between.
		if (witness->observer->ZoneAt(seen.where) == VisionZone::None) continue;
		if (Physics::LineTrace(witness->observer->position, seen.where, BodyType::WorldOpaque).hasHit) continue;

		witness->mind.inbox.witnessed.push_back(seen);
	}
}

// ── Identity and the player's powers ────────────────────────────────────────────────────────────────────────────

const std::string& NpcDirector::ApparentOf(const std::string& id) const
{
	const auto face = likeness.find(id);
	return face == likeness.end() ? id : face->second;
}

// The player's body leaves its path on the ground: a point every `scentStep` seconds, kept for `scentLife`.
void NpcDirector::LayScent(double now)
{
	const NpcPowerTuning& powers = NpcPerceptionTuning::Get().powers;

	const Player* player = Player::Instance;
	if (player == nullptr) return;

	std::deque<ScentPoint>& trail = scent[player->Id];

	if (trail.empty() || now - trail.back().time >= powers.scentStep)
		trail.push_back({ player->Position, now });

	while (trail.empty() == false && now - trail.front().time > powers.scentLife)
		trail.pop_front();
}

bool NpcDirector::ScentNear(const std::string& subject, const glm::vec3& from, float radius, double now, glm::vec3& where, double& laid) const
{
	const auto found = scent.find(subject);
	if (found == scent.end()) return false;

	const float life = NpcPerceptionTuning::Get().powers.scentLife;
	bool any = false;

	for (const ScentPoint& point : found->second)
	{
		if (now - point.time > life || Flat(point.position, from) > radius) continue;

		if (any == false || point.time > laid)
		{
			where = point.position;
			laid = point.time;
			any = true;
		}
	}
	return any;
}

NpcLore NpcDirector::LoreOf(const std::string& faction)
{
	if (NpcFactionTable::TraitsOf(faction).knowsVampires) return NpcLore::Knows;

	if (instance != nullptr)
	{
		const auto reached = instance->unnatural.find(faction);
		if (reached != instance->unnatural.end() && reached->second >= NpcPerceptionTuning::Get().powers.rumourAfter)
			return NpcLore::Rumoured;
	}

	return NpcLore::Ignorant;
}

bool NpcDirector::UsePower(NpcPower power, const std::string& user, const glm::vec3& where, const std::string& victim)
{
	Npc* other = nullptr;
	for (Npc* npc : npcs)
	{
		if (npc->Id == victim)
			other = npc;
	}

	// What stops it (16.6): the ward of a hunter that stands near, holy water on the one it is for, or a map that does not allow it.
	bool works = true;

	if (power == NpcPower::Possession || power == NpcPower::Feeding || power == NpcPower::Mesmerize)
	{
		for (const Npc* npc : npcs)
		{
			if (npc->CanAct() && npc->GetProfile().ward > 0.0f && glm::distance(npc->Position, where) <= npc->GetProfile().ward)
				works = false;
		}
	}

	if ((power == NpcPower::Possession || power == NpcPower::Feeding) && other != nullptr && other->GetProfile().holyWater)
		works = false;
	if (power == NpcPower::Possession && (other == nullptr || other->Possessable() == false))
		works = false;
	if (power == NpcPower::Likeness && (other == nullptr || other->LikenessAllowed() == false))
		works = false;

	// It was seen, whether it worked or not.
	NpcWitnessed seen;
	seen.crime = "powerUse";
	seen.culprit = user;
	seen.identity = ApparentOf(user);
	seen.where = where;
	seen.power = power;
	seen.victim = victim;

	const AreaZone* zone = AreaZone::At(where);
	if (zone == nullptr || zone->Allows("powerUse") == false)
		Witness(seen, victim);

	if (works == false) return false;

	switch (power)
	{
	case NpcPower::Possession: other->BeginPossession(user); break;
	case NpcPower::Release: if (other != nullptr) other->EndPossession(); break;
	case NpcPower::Likeness: likeness[user] = victim; break;
	case NpcPower::Mesmerize: if (other != nullptr) other->Mesmerize(NpcPerceptionTuning::Get().powers.mesmerize); break;
	default: break;
	}

	return true;
}

// The runner rings the bell it stands at: the area is on alert, and everybody in it is told where the intruder is, roughly.
void NpcDirector::RingAlarm(Npc& runner, const NpcRequest& request, double now)
{
	const NpcAlarmTuning& tuning = NpcSituationTuning::Get().alarm;

	const AlarmPoint* point = nullptr;
	for (const AlarmPoint* candidate : AlarmPoint::All())
	{
		if (glm::distance(candidate->Position, request.position) < 1.0f)
			point = candidate;
	}

	// There is such a bell, nobody has rung it already, and the one who rings it stands at it.
	if (point == nullptr || AlarmActive(*point, now)) return;
	if (Flat(runner.Position, point->StandingPlace()) > tuning.arriveRadius + 1.5f) return;

	const float area = point->Radius();
	RaiseFloor(NpcAreaEvent::Alarm, point->Position, area, std::string(), now);

	NpcRecord rough = request.record;
	rough.position = RoughPosition(request.record.position, request.record.subject, ++alarmsRung, tuning);
	rough.velocity = glm::vec3(0.0f);
	rough.certainty = tuning.roughCertainty;
	rough.detail = "hostile";

	NpcMessage message;
	message.kind = NpcMessageKind::Alarm;
	message.senderId = runner.Id;
	message.origin = point->Position;
	message.radius = area;
	message.sentAt = now;
	message.deliverAt = now;
	message.records.push_back(std::move(rough));

	// The reserves of this bell come the first time it is rung (17.11): they are real NPCs, and they walk or run from where they are.
	if (point->Name.empty() == false && ReservesCalled(*point) == false)
	{
		bellsCalled.push_back(point->Name);
		message.bell = point->Name;
	}

	Deliver(message);
}
