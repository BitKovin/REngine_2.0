// What the director keeps of the world (NPC_AI_DESIGN.md §6.4, §17 and §18): the areas and the alarms rung in
// them, and the factions and their crimes.

#include "CombatCoordinator.h"

#include "../AlarmPoint.h"
#include "../AreaZone.h"
#include "../NpcBase.h"
#include "../NpcPerf.h"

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
}

// ── Areas and alarms ────────────────────────────────────────────────────────────────────────────────────────────

bool CombatCoordinator::InAlarmArea(const glm::vec3& position, double now) const
{
	for (const AreaAlarm& alarm : alarms)
	{
		if (now < alarm.until && glm::distance(alarm.centre, position) <= alarm.radius)
			return true;
	}
	return false;
}

bool CombatCoordinator::AlarmActive(const AlarmPoint& point, double now) const
{
	for (const AreaAlarm& alarm : alarms)
	{
		if (now < alarm.until && glm::distance(alarm.centre, point.Position) < 1.0f)
			return true;
	}
	return false;
}

bool CombatCoordinator::ReservesCalled(const AlarmPoint& point) const
{
	return std::find(bellsCalled.begin(), bellsCalled.end(), point.Name) != bellsCalled.end();
}

// ── Factions and crimes ─────────────────────────────────────────────────────────────────────────────────────────────────

NpcRelation CombatCoordinator::RelationOf(const std::string& from, const std::string& to)
{
	if (instance != nullptr)
	{
		const auto changed = instance->relations.find(from + ">" + to);
		if (changed != instance->relations.end())
			return changed->second == "friend" ? NpcRelation::Friend : (changed->second == "hostile" ? NpcRelation::Hostile : NpcRelation::Neutral);
	}

	return NpcFactionTable::RelationOf(from, to);
}

void CombatCoordinator::SetRelation(const std::string& from, const std::string& to, NpcRelation relation)
{
	relations[from + ">" + to] = relation == NpcRelation::Friend ? "friend" : (relation == NpcRelation::Hostile ? "hostile" : "neutral");
}

void CombatCoordinator::CommitCrime(const std::string& crime, const std::string& culprit, const std::string& victim, const glm::vec3& where)
{
	const AreaZone* zone = AreaZone::At(where);
	if (zone != nullptr && zone->Allows(crime)) return;

	NpcWitnessed seen;
	seen.crime = crime;
	seen.culprit = culprit;
	seen.where = where;
	Witness(seen, victim);
}

// Whoever is looking at the culprit at this moment (but the victim) and can see the place has seen it (15.4).
void CombatCoordinator::Witness(const NpcWitnessed& seen, const std::string& except)
{
	for (NpcBase* witness : npcs)
	{
		if (witness->Id == except || witness->CanAct() == false || witness->observer == nullptr) continue;
		if (witness->GetMind().Sees(seen.culprit) == false && witness->GetMind().InView(seen.culprit) == false) continue;

		// It has to be able to see the place: in front of its eyes, with nothing in between.
		if (witness->observer->ZoneAt(seen.where) == VisionZone::None) continue;
		if (Physics::LineTrace(witness->observer->position, seen.where, BodyType::WorldOpaque).hasHit) continue;

		witness->mind.inbox.witnessed.push_back(seen);
	}
}

// The runner rings the bell it stands at: the area is on alert, and everybody in it is told where the intruder is, roughly.
void CombatCoordinator::RingAlarm(NpcBase& runner, const NpcRequest& request, double now)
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
	alarms.push_back(AreaAlarm{ point->Position, area, now + AlarmTime });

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

	NpcBase::Deliver(message);
}
