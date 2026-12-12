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

	std::unique_ptr<NpcSituation> MakeSituation(SituationKind kind, const std::string& subject, int id)
	{
		switch (kind)
		{
		case SituationKind::Investigate: return std::make_unique<InvestigateSituation>(subject, id);
		case SituationKind::Combat: return std::make_unique<CombatSituation>(subject, id);
		case SituationKind::Escort: return std::make_unique<EscortSituation>(subject, id);
		case SituationKind::Panic: return std::make_unique<PanicSituation>(subject, id);
		default: return std::make_unique<SearchSituation>(subject, id);
		}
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

NpcDirector::NpcDirector()
{
	ClassName = "npc_director";
	SaveGame = true;
}

NpcDirector::~NpcDirector()
{
	if (instance == this)
		instance = nullptr;
}

NpcDirector& NpcDirector::Ensure()
{
	if (instance != nullptr && Level::Current != nullptr && Level::Current->FindEntityWithId(instance->Id) == instance)
		return *instance;

	NpcDirector* director = static_cast<NpcDirector*>(LevelObjectFactory::instance().create("npc_director"));
	director->Name = "npcDirector";
	Level::Current->AddEntity(director);
	director->Start();
	return *director;
}

void NpcDirector::Start()
{
	Entity::Start();
	instance = this;
}

void NpcDirector::LateUpdate()
{
	ZoneScopedN("NpcDirector::Step");
	Step(Time::GameTime, Time::DeltaTimeF);
}

// ── NPCs ────────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::Register(Npc* npc)
{
	if (std::find(npcs.begin(), npcs.end(), npc) == npcs.end())
		npcs.push_back(npc);
}

void NpcDirector::Unregister(Npc* npc)
{
	if (instance == nullptr) return;

	std::vector<Npc*>& list = instance->npcs;
	list.erase(std::remove(list.begin(), list.end(), npc), list.end());
}

Npc* NpcDirector::FindActing(const std::string& npcId) const
{
	for (Npc* npc : npcs)
	{
		if (npc->Id == npcId)
			return npc->CanAct() ? npc : nullptr;
	}
	return nullptr;
}

// ── Reading ─────────────────────────────────────────────────────────────────────────────────────────────────────

bool NpcDirector::FindMembership(const std::string& npcId, SituationKind kind, Membership& membership) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() != kind || situation->FindMember(npcId) == nullptr) continue;

		membership.situation = situation.get();
		membership.order = situation->OrderOf(npcId);
		return true;
	}
	return false;
}

bool NpcDirector::FindOrder(const std::string& npcId, SituationKind kind, NpcOrder& order, std::string& subject)
{
	Membership membership;
	if (instance == nullptr || instance->FindMembership(npcId, kind, membership) == false) return false;

	order = membership.order;
	subject = membership.situation->Subject();
	return true;
}

void NpcDirector::MembershipsOf(const std::string& npcId, std::vector<std::pair<SituationKind, std::string>>& out) const
{
	for (const auto& situation : situations)
	{
		if (situation->FindMember(npcId))
			out.emplace_back(situation->Kind(), situation->Subject());
	}
}

bool NpcDirector::IsMember(const std::string& npcId, SituationKind kind, const std::string& subject) const
{
	return FindSituationOf(npcId, kind, subject) != nullptr;
}

const NpcSituation* NpcDirector::FindSituation(SituationKind kind, const std::string& subject) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject)
			return situation.get();
	}
	return nullptr;
}

const NpcSituation* NpcDirector::FindSituation(SituationKind kind, const std::string& subject, int statusId) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject && situation->StatusId() == statusId)
			return situation.get();
	}
	return nullptr;
}

const NpcSituation* NpcDirector::FindSituationOf(const std::string& npcId, SituationKind kind, const std::string& subject) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject && situation->FindMember(npcId) != nullptr)
			return situation.get();
	}
	return nullptr;
}

NpcSituation* NpcDirector::FindSituationMutable(SituationKind kind, const std::string& subject, int statusId)
{
	return const_cast<NpcSituation*>(FindSituation(kind, subject, statusId));
}

NpcSituation* NpcDirector::FindSituationOfMutable(const std::string& npcId, SituationKind kind, const std::string& subject)
{
	return const_cast<NpcSituation*>(FindSituationOf(npcId, kind, subject));
}

const NpcRecord* NpcDirector::Freshest(const NpcSituation& situation) const
{
	const NpcRecord* best = nullptr;

	for (const SituationMember& member : situation.Members())
	{
		Npc* npc = FindActing(member.npcId);
		if (npc == nullptr) continue;

		// A person, or the body that is what the situation is round: whichever the member knows of, the newest.
		const NpcMemory& memory = npc->GetMind().memory;
		const NpcRecord* record = memory.Find(situation.Subject(), NpcRecordKind::Person);
		const NpcRecord* body = memory.Find(situation.Subject(), NpcRecordKind::Body);
		if (body != nullptr && (record == nullptr || body->time > record->time))
			record = body;

		if (record != nullptr && (best == nullptr || record->time > best->time))
			best = record;
	}

	return best;
}

// ── The step ────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::Step(double now, float dt)
{
	NpcPerf::Scope cost(NpcPerf::Layer::Director);

	LayScent(now);
	CollectFromNpcs(now);
	DeliverMessages(now);
	StepSituations(now, dt);
	StepStatuses(now);
	ArbitrateBarks(now);

	// A floor that has run out and leaves nothing behind is gone.
	floors.erase(std::remove_if(floors.begin(), floors.end(),
		[&](const AreaFloor& floor) { return floor.until >= 0.0 && now >= floor.until && floor.then == NpcAlert::Calm; }), floors.end());
}

NpcSituation& NpcDirector::OpenSituation(SituationKind kind, const std::string& subject, int statusId)
{
	situations.push_back(MakeSituation(kind, subject, nextSituationId++));
	situations.back()->SetStatusId(statusId);

	return *situations.back();
}

// What the NPCs queued on their own threads: messages wait for their time, requests are handled at once.
void NpcDirector::CollectFromNpcs(double now)
{
	const NpcMessageTuning& tuning = NpcSituationTuning::Get().messages;

	// Copied: a request can change who is registered (nothing does yet, but the loop must not care).
	const std::vector<Npc*> list = npcs;

	for (Npc* npc : list)
	{
		NpcOutbox& outbox = npc->mind.outbox;

		// Off means off: whoever cannot act sends nothing, not even what it queued just before.
		if (npc->CanAct() == false)
		{
			outbox = NpcOutbox();
			continue;
		}

		for (const NpcBarkRequest& bark : outbox.barks)
		{
			PendingBark pending;
			pending.npc = npc;
			pending.bark = bark.bark;
			pending.priority = NpcBarkTuning::Get().PriorityOf(bark.bark);
			barkQueue.push_back(std::move(pending));
		}

		for (NpcMessage& message : outbox.messages)
		{
			// Only those with a radio can use one; a bell is rung at an alarm point (RaiseAlarm), not sent.
			if (message.kind == NpcMessageKind::Radio && npc->GetProfile().radio == false) continue;
			if (message.kind == NpcMessageKind::Alarm) continue;

			// A shared fight (25.20) is not spoken: it is there at once, and its reach is the share radius.
			static const NpcMessageKindTuning instant{ 0.0f, 0.0f };
			const NpcMessageKindTuning& kind = message.kind == NpcMessageKind::Shout ? tuning.shout
				: (message.kind == NpcMessageKind::Report ? tuning.report : (message.kind == NpcMessageKind::Share ? instant : tuning.radio));

			message.senderId = npc->Id;
			message.origin = npc->Position;
			message.sentAt = now;
			message.deliverAt = now + kind.delay;

			// Told face to face: the one who is told stands and listens while it is told (7).
			if (message.kind == NpcMessageKind::Report)
			{
				if (Npc* listener = FindActing(message.toId))
				{
					NpcListen listen;
					listen.at = npc->Position;
					listen.until = message.deliverAt;
					listener->mind.inbox.listens.push_back(listen);
				}
			}

			pending.push_back(std::move(message));
		}

		const std::vector<NpcRequest> requests = std::move(outbox.requests);
		outbox = NpcOutbox();

		for (const NpcRequest& request : requests)
			HandleRequest(*npc, request, now);
	}
}

void NpcDirector::HandleRequest(Npc& npc, const NpcRequest& request, double now)
{
	switch (request.type)
	{
	case NpcRequestType::Join:
	{
		const int statusId = StatusIdForJoin(npc, request.kind, request.subject, now);
		NpcSituation* situation = FindSituationMutable(request.kind, request.subject, statusId);

		const bool opening = situation == nullptr;
		if (opening)
			situation = &OpenSituation(request.kind, request.subject, statusId);

		if (situation->FindMember(npc.Id) == nullptr)
			situation->Join(npc.Id);

		if (opening)
			situation->Open(*this, now);
		break;
	}

	case NpcRequestType::Leave:
		if (NpcSituation* situation = FindSituationOfMutable(npc.Id, request.kind, request.subject))
			situation->Leave(npc.Id);
		break;

	case NpcRequestType::Progress:
		if (NpcSituation* situation = FindSituationOfMutable(npc.Id, request.kind, request.subject))
			situation->OnProgress(*this, npc.Id, request.progress, now);
		break;

	case NpcRequestType::AreaEvent:
		RaiseAreaEvent(request.areaEvent, request.position, now);
		break;

	case NpcRequestType::RaiseAlarm:
		RingAlarm(npc, request, now);
		break;

	case NpcRequestType::Crime:
		ApplyCrime(npc.GetFractionTag(), request.subject, request.record.detail, now);
		break;

	case NpcRequestType::WakeBody:
	{
		// Somebody shakes a body awake: the one that lies there (it cannot act, so it is not looked for among those who can).
		for (Npc* other : npcs)
		{
			if (other->Id == request.subject && other->IsUnconscious())
				other->WakeUp();
		}
		break;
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

// A message is heard when its time comes and its sender can still act: killing the one who shouts before then keeps the
// others in the dark (§7).
void NpcDirector::DeliverMessages(double now)
{
	std::vector<NpcMessage> due;

	pending.erase(std::remove_if(pending.begin(), pending.end(), [&](NpcMessage& message)
	{
		if (message.deliverAt > now) return false;
		due.push_back(std::move(message));
		return true;
	}), pending.end());

	for (const NpcMessage& message : due)
	{
		if (FindActing(message.senderId) == nullptr) continue;
		Deliver(message);
	}
}

void NpcDirector::Deliver(const NpcMessage& message)
{
	const NpcMessageTuning& tuning = NpcSituationTuning::Get().messages;
	const Npc* sender = FindActing(message.senderId);

	for (Npc* receiver : npcs)
	{
		if (receiver->Id == message.senderId || receiver->CanAct() == false || receiver->observer == nullptr) continue;

		const glm::vec3 ear = receiver->observer->position;
		bool heard = false;

		switch (message.kind)
		{
		case NpcMessageKind::Shout:
			heard = AiPerceptionSystem::MuffledDistance(message.origin, ear) <= tuning.shout.radius;
			break;

		case NpcMessageKind::Report:
			heard = glm::distance(message.origin, ear) <= tuning.report.radius;
			break;

		case NpcMessageKind::Radio:
			heard = receiver->GetFractionTag() == sender->GetFractionTag() && glm::distance(message.origin, ear) <= tuning.radio.radius;
			break;

		case NpcMessageKind::Alarm:
			heard = glm::distance(message.origin, ear) <= message.radius || (message.bell.empty() == false && receiver->ReserveOf() == message.bell);
			break;

		case NpcMessageKind::Share:
			heard = ShareReaches(message, *sender, *receiver);
			break;
		}

		if (heard)
		{
			receiver->mind.inbox.messages.push_back(message);
			LinkStatuses(message, *receiver);
		}
	}
}

// A fight that `sender` passes on (25.20) reaches `receiver` when: they are within the share radius (eye to eye), the receiver can fight (a skill of
// the fight, not broken or given up), the two factions are friends of each other (a faction is its own friend; neutral and hostile ones are not), the
// receiver is not in Combat with that target already, and nothing of the world stands between the two pairs of eyes. The checks run from the cheapest
// to the line trace, so the trace is made only for the few receivers that would take the fight over.
bool NpcDirector::ShareReaches(const NpcMessage& message, const Npc& sender, const Npc& receiver) const
{
	if (sender.observer == nullptr) return false;

	const NpcShareTuning& tuning = NpcSituationTuning::Get().share;
	const glm::vec3 from = sender.observer->position;
	const glm::vec3 to = receiver.observer->position;

	if (glm::dot(from - to, from - to) > tuning.radius * tuning.radius) return false;

	const NpcMind& mind = receiver.GetMind();
	if (mind.CanFight() == false) return false;

	const std::string& a = sender.GetFractionTag();
	const std::string& b = receiver.GetFractionTag();
	if (RelationOf(a, b) != NpcRelation::Friend || RelationOf(b, a) != NpcRelation::Friend) return false;

	for (const NpcRecord& record : message.records)
	{
		if (record.kind != NpcRecordKind::Person) continue;
		if (record.subject == receiver.Id || mind.InCombatWith(record.subject)) return false;
	}

	return Physics::LineTrace(from, to, BodyType::WorldOpaque).hasHit == false;
}

// ── The hunt for a player (10.1) ────────────────────────────────────────────────────────────────────────────────

const TargetStatus* NpcDirector::StatusFor(const std::string& npcId, const std::string& subject) const
{
	for (const TargetStatus& status : statuses)
	{
		if (status.subject == subject && status.Has(npcId))
			return &status;
	}
	return nullptr;
}

TargetStatus* NpcDirector::MutableStatusFor(const std::string& npcId, const std::string& subject)
{
	return const_cast<TargetStatus*>(StatusFor(npcId, subject));
}

const TargetStatus* NpcDirector::StatusOfSubject(const std::string& subject) const
{
	const TargetStatus* best = nullptr;
	for (const TargetStatus& status : statuses)
	{
		if (status.subject == subject && (best == nullptr || status.phase < best->phase))
			best = &status;
	}
	return best;
}

bool NpcDirector::SubjectActive(const std::string& subject) const
{
	if (subject.empty()) return false;
	if (StatusOfSubject(subject) != nullptr) return true;

	// One of those a status of the hunt covers: a guard that is still after the player, fighting or hunting, is about (14.2).
	for (const TargetStatus& status : statuses)
		if (status.Has(subject)) return true;

	for (const auto& situation : situations)
	{
		if (situation->Kind() != SituationKind::Combat) continue;
		const CombatSituation* combat = dynamic_cast<const CombatSituation*>(situation.get());
		if (combat == nullptr || combat->Live() == false) continue;

		// The target of the fight, or one of the fighters in it: a witness that only hears the shots fears the guard who fires, and the fight goes
		// on while he does.
		if (situation->Subject() == subject) return true;
		for (const SituationMember& member : situation->Members())
			if (member.npcId == subject) return true;
	}
	return false;
}

// The status a Combat or Search situation of this NPC belongs to when it is after a player (10.1). A fighter with none starts its own; a plain
// search (an alarm, no fight yet) and every other subject have none.
int NpcDirector::StatusIdForJoin(const Npc& npc, SituationKind kind, const std::string& subject, double now)
{
	if ((kind != SituationKind::Combat && kind != SituationKind::Search) || dynamic_cast<const Player*>(Level::Current->FindEntityWithId(subject)) == nullptr)
		return 0;

	if (const TargetStatus* status = StatusFor(npc.Id, subject))
		return status->id;

	if (kind == SituationKind::Search) return 0;

	TargetStatus status;
	status.id = nextStatusId++;
	status.subject = subject;
	status.since = status.newsAt = now;
	status.members.push_back(npc.Id);
	statuses.push_back(std::move(status));
	return statuses.back().id;
}

bool NpcDirector::Engaged(const std::string& npcId, const std::string& subject) const
{
	return IsMember(npcId, SituationKind::Combat, subject) || IsMember(npcId, SituationKind::Search, subject);
}

void NpcDirector::CombatSubjectsOf(const std::string& npcId, std::vector<std::string>& out) const
{
	out.clear();

	for (const TargetStatus& status : statuses)
	{
		if (status.phase == TargetPhase::Combat && status.Has(npcId) && Engaged(npcId, status.subject))
			out.push_back(status.subject);
	}
}

// Contact: news of a hostile player that one NPC gave another (a shout, a report, the radio, the bell) puts them under one status.
// A sender that is not after the player (a civilian's scream) links nothing.
void NpcDirector::LinkStatuses(const NpcMessage& message, const Npc& receiver)
{
	std::string subject;
	for (const NpcRecord& record : message.records)
	{
		if (record.kind == NpcRecordKind::Person && record.detail == "hostile" && dynamic_cast<const Player*>(Level::Current->FindEntityWithId(record.subject)) != nullptr)
		{
			subject = record.subject;
			break;
		}
	}
	if (subject.empty()) return;

	TargetStatus* from = MutableStatusFor(message.senderId, subject);
	if (from == nullptr) return;

	TargetStatus* to = MutableStatusFor(receiver.Id, subject);
	if (to == from) return;

	if (to == nullptr)
	{
		from->members.push_back(receiver.Id);
		return;
	}

	// Two statuses that were apart are one: the more urgent phase, the older fight, the newer news.
	if (to->phase < from->phase)
	{
		from->phase = to->phase;
		from->since = to->since;
	}

	if (from->phase == TargetPhase::Combat)
		from->lostSince = from->lostSince < 0.0 || to->lostSince < 0.0 ? -1.0 : std::min(from->lostSince, to->lostSince);
	from->newsAt = std::max(from->newsAt, to->newsAt);

	for (const std::string& member : to->members)
	{
		if (from->Has(member) == false)
			from->members.push_back(member);
	}

	const int gone = to->id;
	MergeSituations(gone, from->id);
	statuses.erase(std::remove_if(statuses.begin(), statuses.end(), [&](const TargetStatus& status) { return status.id == gone; }), statuses.end());
}

// The situations of a status that was joined into another become the other's: where both have one of a kind, the one with the fresher belief
// takes the members of the other (their roles kept where the role is free, 10.1); where only the gone one has it, it changes owner.
void NpcDirector::MergeSituations(int gone, int kept)
{
	for (const auto& situation : situations)
	{
		if (situation->StatusId() != gone) continue;

		NpcSituation* same = FindSituationMutable(situation->Kind(), situation->Subject(), kept);
		if (same == nullptr)
		{
			situation->SetStatusId(kept);
			continue;
		}

		const NpcRecord* theirs = Freshest(*situation);
		const NpcRecord* ours = Freshest(*same);

		NpcSituation* keep = same;
		NpcSituation* drop = situation.get();
		if (theirs != nullptr && (ours == nullptr || theirs->time > ours->time))
			std::swap(keep, drop);

		keep->Absorb(*drop);
		keep->SetStatusId(kept);
		drop->Members().clear();
	}
}

// Combat, while the target is in view or not lost, and for `combatHold` after he is lost; Hunting after that; Rest (the status ends) after
// `huntTime` without a sign. A sight of the player starts the fight again (a sound or report of him ends the hold: he is not lost).
void NpcDirector::StepStatuses(double now)
{
	const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;
	const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
	const float identify = NpcPerceptionTuning::Get().meter.identify;

	for (TargetStatus& status : statuses)
	{
		status.members.erase(std::remove_if(status.members.begin(), status.members.end(),
			[&](const std::string& npcId) { return FindActing(npcId) == nullptr; }), status.members.end());

		// Who is after the player decides what the hunt is; the ones that were only told count when they take it up.
		bool engaged = false;
		bool seen = false;
		double news = -1.0e9;

		for (const std::string& npcId : status.members)
		{
			const Npc* npc = FindActing(npcId);
			if (npc == nullptr || Engaged(npcId, status.subject) == false) continue;

			engaged = true;
			// Once it is lost, a glimpse is not the fight again: it has to be made out (the red half of the meter).
			seen |= npc->GetMind().Sees(status.subject) && (status.phase == TargetPhase::Combat || npc->GetMind().MeterValue(status.subject) >= identify);

			if (const NpcRecord* record = npc->GetMind().memory.Find(status.subject, NpcRecordKind::Person))
				news = std::max(news, record->time);
		}

		if (engaged == false)
		{
			status.members.clear();
			continue;
		}

		status.newsAt = std::max(status.newsAt, news);

		const CombatSituation* fight = dynamic_cast<const CombatSituation*>(FindSituation(SituationKind::Combat, status.subject, status.id));
		const double emptyAt = fight != nullptr ? fight->EmptyAt() : -1.0e9;

		status.seen = seen;
		status.lost = seen == false && (now - status.newsAt >= combat.unconfirmedTime || emptyAt >= status.newsAt);

		if (seen && status.phase != TargetPhase::Combat)
		{
			status.phase = TargetPhase::Combat;
			status.since = now;
		}

		switch (status.phase)
		{
		case TargetPhase::Combat:
			if (status.lost == false)
				status.lostSince = -1.0;
			else if (status.lostSince < 0.0)
				status.lostSince = now;

			if (status.lostSince >= 0.0 && now - status.lostSince >= tuning.combatHold)
			{
				status.phase = TargetPhase::Hunting;
				status.since = now;
			}
			break;

		case TargetPhase::Hunting:
			if (now - std::max(status.since, status.newsAt) >= tuning.huntTime)
				status.members.clear();
			break;
		}
	}

	statuses.erase(std::remove_if(statuses.begin(), statuses.end(), [](const TargetStatus& status) { return status.members.empty(); }), statuses.end());
}

void NpcDirector::StepSituations(double now, float dt)
{
	for (auto& situation : situations)
	{
		// Off means off: whoever cannot act holds no role (§4.1 rule 4).
		std::vector<std::string> gone;
		for (const SituationMember& member : situation->Members())
		{
			if (FindActing(member.npcId) == nullptr)
				gone.push_back(member.npcId);
		}
		for (const std::string& npcId : gone)
			situation->Leave(npcId);

		if (situation->Finished() || situation->Members().empty())
			continue;

		situation->Step(*this, now, dt);
	}

	// A situation that is over tells whoever is left in it that the subject is settled.
	for (auto& situation : situations)
	{
		if (situation->Finished() == false && situation->Members().empty() == false) continue;

		for (const SituationMember& member : situation->Members())
		{
			if (Npc* npc = FindActing(member.npcId))
			{
				NpcEnded ended;
				ended.kind = situation->Kind();
				ended.subject = situation->Subject();
				npc->mind.inbox.ended.push_back(std::move(ended));
			}
		}
	}

	situations.erase(std::remove_if(situations.begin(), situations.end(), [](const std::unique_ptr<NpcSituation>& situation)
	{
		return situation->Finished() || situation->Members().empty();
	}), situations.end());
}

// ── Voices ──────────────────────────────────────────────────────────────────────────────────────────────────────

int NpcDirector::SituationIdOf(const std::string& npcId) const
{
	for (const auto& situation : situations)
	{
		if (situation->FindMember(npcId))
			return situation->Id();
	}
	return 0;
}

// Who says what (18.2): the most important of the barks asked for goes first; a bark is dropped when its speaker or its
// situation spoke a moment ago, when another voice that began lately is within earshot, or when enough barks have started
// in the last second already. The use counts of a bark in this level choose the tier of its line.
void NpcDirector::ArbitrateBarks(double now)
{
	if (barkQueue.empty()) return;

	const NpcBarkTuning& tuning = NpcBarkTuning::Get();

	std::stable_sort(barkQueue.begin(), barkQueue.end(), [](const PendingBark& a, const PendingBark& b) { return a.priority > b.priority; });

	const double keep = std::max({ static_cast<double>(tuning.situationSpacing), static_cast<double>(tuning.npcSpacing),
		static_cast<double>(tuning.overlapTime), static_cast<double>(tuning.globalWindow) });
	voices.erase(std::remove_if(voices.begin(), voices.end(), [&](const Voice& voice) { return now - voice.time > keep; }), voices.end());

	for (const PendingBark& request : barkQueue)
	{
		Npc* npc = request.npc;
		if (npc->CanAct() == false) continue;

		const int situation = SituationIdOf(npc->Id);

		bool allowed = true;
		int started = 0;

		for (const Voice& voice : voices)
		{
			const double age = now - voice.time;

			const bool outranks = request.priority > voice.priority;
			if (voice.npcId == npc->Id && age < tuning.npcSpacing && outranks == false) allowed = false;
			if (situation != 0 && voice.situation == situation && age < tuning.situationSpacing && outranks == false) allowed = false;
			if (voice.npcId != npc->Id && age < tuning.overlapTime && glm::distance(voice.position, npc->Position) <= tuning.overlapRadius && outranks == false) allowed = false;
			if (age < tuning.globalWindow) ++started;
		}

		if (started >= tuning.globalCap) allowed = false;
		if (allowed == false) continue;

		BarkEntry entry;
		entry.time = now;
		entry.npcId = npc->Id;
		entry.bark = request.bark;
		entry.tier = tuning.TierForUse(barkUses[request.bark]++);
		entry.event = NpcBarkTuning::EventFor(npc->GetProfile().voice, request.bark, entry.tier);

		npc->Speak(entry.event);

		Voice voice;
		voice.npcId = npc->Id;
		voice.position = npc->Position;
		voice.time = now;
		voice.situation = situation;
		voice.priority = request.priority;
		voices.push_back(std::move(voice));

		barkLog.push_back(std::move(entry));
		if (barkLog.size() > 128)
			barkLog.erase(barkLog.begin(), barkLog.begin() + 32);
	}

	barkQueue.clear();
}

// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::Serialize(json& target)
{
	Entity::Serialize(target);

	const double now = Time::GameTime;

	json data;
	data["nextSituationId"] = nextSituationId;
	data["nextStatusId"] = nextStatusId;

	json statusList = json::array();
	for (const TargetStatus& status : statuses)
	{
		json item;
		item["id"] = status.id;
		item["subject"] = status.subject;
		item["phase"] = static_cast<int>(status.phase);
		item["sinceAge"] = now - status.since;
		item["lostAge"] = status.lostSince < 0.0 ? -1.0 : now - status.lostSince;
		item["newsAge"] = now - status.newsAt;
		item["members"] = status.members;
		statusList.push_back(std::move(item));
	}
	data["statuses"] = std::move(statusList);

	json situationList = json::array();
	for (const auto& situation : situations)
		situationList.push_back(situation->Serialize(now));
	data["situations"] = std::move(situationList);

	json messageList = json::array();
	for (const NpcMessage& message : pending)
	{
		json item = message;
		item["sentAt"] = now - message.sentAt;
		item["deliverAt"] = message.deliverAt - now;
		item["records"] = NpcMemory::RecordsToJson(message.records, now);
		messageList.push_back(std::move(item));
	}
	data["pending"] = std::move(messageList);

	json floorList = json::array();
	for (const AreaFloor& floor : floors)
	{
		json item;
		item["type"] = floor.type;
		item["zone"] = floor.zone;
		item["center"] = floor.center;
		item["radius"] = floor.radius;
		item["level"] = floor.level;
		item["then"] = floor.then;
		item["remaining"] = floor.until < 0.0 ? -1.0 : floor.until - now;
		floorList.push_back(std::move(item));
	}
	data["floors"] = std::move(floorList);
	data["alarmsRung"] = alarmsRung;
	data["barkUses"] = barkUses;
	data["relations"] = relations;
	data["standing"] = standing;
	data["likeness"] = likeness;
	data["unnatural"] = unnatural;
	data["bellsCalled"] = bellsCalled;

	json applied = json::object();
	for (const auto& entry : crimesApplied)
		applied[entry.first] = now - entry.second;
	data["crimesApplied"] = std::move(applied);

	target["npcDirector"] = std::move(data);
}

void NpcDirector::Deserialize(json& source)
{
	Entity::Deserialize(source);

	situations.clear();
	statuses.clear();
	pending.clear();
	floors.clear();
	barkQueue.clear();
	voices.clear();
	barkLog.clear();
	barkUses.clear();
	relations.clear();
	standing.clear();
	likeness.clear();
	unnatural.clear();
	crimesApplied.clear();
	bellsCalled.clear();

	if (source.contains("npcDirector") == false) return;

	const json& data = source["npcDirector"];
	const double now = Time::GameTime;

	nextSituationId = data.value("nextSituationId", 1);
	nextStatusId = data.value("nextStatusId", 1);
	alarmsRung = data.value("alarmsRung", 0);
	barkUses = data.value("barkUses", std::map<std::string, int>());
	relations = data.value("relations", std::map<std::string, std::string>());
	standing = data.value("standing", std::map<std::string, std::map<std::string, float>>());
	likeness = data.value("likeness", std::map<std::string, std::string>());
	unnatural = data.value("unnatural", std::map<std::string, int>());
	bellsCalled = data.value("bellsCalled", std::vector<std::string>());

	for (const auto& entry : data.value("crimesApplied", json::object()).items())
		crimesApplied[entry.key()] = now - entry.value().get<double>();

	for (const json& item : data.value("floors", json::array()))
	{
		AreaFloor floor;
		floor.type = item.value("type", NpcAreaEvent::BodyFound);
		floor.zone = item.value("zone", std::string());
		floor.center = item.value("center", glm::vec3(0.0f));
		floor.radius = item.value("radius", 30.0f);
		floor.level = item.value("level", NpcAlert::Wary);
		floor.then = item.value("then", NpcAlert::Wary);

		const double remaining = item.value("remaining", -1.0);
		floor.until = remaining < 0.0 ? -1.0 : now + remaining;
		floors.push_back(floor);
	}

	for (const json& item : data.value("situations", json::array()))
	{
		const SituationKind kind = item.value("kind", SituationKind::Investigate);
		const std::string subject = item.value("subject", std::string());
		const int id = item.value("id", 0);

		std::unique_ptr<NpcSituation> situation = MakeSituation(kind, subject, id);

		situation->Deserialize(item, now);
		situations.push_back(std::move(situation));
	}

	for (const json& item : data.value("statuses", json::array()))
	{
		TargetStatus status;
		status.id = item.value("id", 0);
		status.subject = item.value("subject", std::string());
		status.phase = item.value("phase", 0) == 0 ? TargetPhase::Combat : TargetPhase::Hunting;
		status.since = now - item.value("sinceAge", 0.0);
		const double lostAge = item.value("lostAge", -1.0);
		status.lostSince = lostAge < 0.0 ? -1.0 : now - lostAge;
		status.newsAt = now - item.value("newsAge", 0.0);
		status.members = item.value("members", std::vector<std::string>());
		statuses.push_back(std::move(status));
	}

	for (const json& item : data.value("pending", json::array()))
	{
		NpcMessage message = item.get<NpcMessage>();
		message.sentAt = now - message.sentAt;
		message.deliverAt = now + message.deliverAt;
		message.records = NpcMemory::RecordsFromJson(item.value("records", json::array()), now);
		pending.push_back(std::move(message));
	}
}

// ── Debug panel ─────────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::UpdateDebugUI()
{
	if (situations.empty() && statuses.empty() && pending.empty() && floors.empty() && barkLog.empty()) return;

	const double now = Time::GameTime;

	ImGui::Begin("npc director");

	ImGui::Text("%d NPCs, %d messages on the way", static_cast<int>(npcs.size()), static_cast<int>(pending.size()));

	for (const AreaFloor& floor : floors)
	{
		ImGui::Text("floor %s round %.0f %.0f %.0f (%.0f m): %s%s", floor.type == NpcAreaEvent::Alarm ? "alarm" : (floor.type == NpcAreaEvent::BodyFound ? "body" : "event"),
			floor.center.x, floor.center.y, floor.center.z, floor.radius, NpcAlertName(floor.level),
			floor.until < 0.0 ? ", for good" : (std::string(", ") + std::to_string(static_cast<int>(std::max(0.0, floor.until - now))) + " s").c_str());
	}

	if (barkLog.empty() == false)
	{
		const BarkEntry& last = barkLog.back();
		ImGui::Text("last bark: %s (%s, t%d) %.1f s ago", last.bark.c_str(), last.npcId.c_str(), last.tier, now - last.time);
	}

	static const char* const phaseNames[] = { "combat", "hunting" };
	for (const TargetStatus& status : statuses)
	{
		ImGui::Text("status of %s: %s for %.0f s (lost for %.0f s, news %.0f s old%s), %d NPCs", status.subject.c_str(), phaseNames[static_cast<int>(status.phase)],
			now - status.since, status.lostSince < 0.0 ? 0.0 : now - status.lostSince, now - status.newsAt, status.lost ? ", lost" : "", static_cast<int>(status.members.size()));
	}

	for (const auto& situation : situations)
	{
		ImGui::Separator();
		ImGui::Text("%s of %s: %s", SituationKindName(situation->Kind()), situation->Subject().c_str(), situation->Describe(now).c_str());

		for (const SituationMember& member : situation->Members())
			ImGui::Text("  %s: %s", member.npcId.c_str(), NpcRoleName(member.order.role));
	}

	ImGui::End();
}

REGISTER_ENTITY(NpcDirector, "npc_director")
