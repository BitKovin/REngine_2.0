#include "NpcCombatCoordinator.h"

#include <Level.hpp>
#include <LevelObjectFactory.h>
#include <Time.hpp>

#include <imgui/imgui.h>
#include <tracy/tracy/Tracy.hpp>

#include <algorithm>

static const std::string coordinatorName = "npc_combat_coordinator";

NpcCombatCoordinator::NpcCombatCoordinator()
{
	ClassName = coordinatorName;
	Name = coordinatorName;
	SaveGame = true;
}

NpcCombatCoordinator* NpcCombatCoordinator::Find()
{
	return static_cast<NpcCombatCoordinator*>(Level::Current->FindEntityWithName(coordinatorName));
}

NpcCombatCoordinator* NpcCombatCoordinator::Get()
{
	if (NpcCombatCoordinator* coordinator = Find()) return coordinator;

	Entity* coordinator = Spawn(coordinatorName);
	coordinator->Start();

	return static_cast<NpcCombatCoordinator*>(coordinator);
}

CombatOrder NpcCombatCoordinator::Report(const CombatReport& report)
{
	return GetSquad(report.targetId, report.fraction).Report(report);
}

CombatSquad& NpcCombatCoordinator::GetSquad(const std::string& targetId, const std::string& fraction)
{
	for (CombatSquad& squad : squads)
	{
		if (squad.targetId == targetId && squad.fraction == fraction) return squad;
	}

	squads.push_back(CombatSquad(targetId, fraction));
	return squads.back();
}

HuntOrder NpcCombatCoordinator::Report(const HuntReport& report)
{
	return GetHunt(report).Report(report);
}

Hunt& NpcCombatCoordinator::GetHunt(const HuntReport& report)
{
	for (Hunt& hunt : hunts)
	{
		if (hunt.targetId == report.targetId && hunt.Has(report.npcId)) return hunt;
	}

	// He is new.
	for (Hunt& hunt : hunts)
	{
		if (hunt.targetId != report.targetId || hunt.fraction != report.fraction) continue;

		// Guards who lost it somewhere else, far away from there, know nothing about this hunt.
		const vec3 huntPosition = hunt.map.GetLostPosition();
		const bool isSamePlace = distance(huntPosition, report.lastSeenPosition) < 25.0f || distance(huntPosition, report.search.position) < 40.0f;

		if (isSamePlace && hunt.map.CanBeReachedFrom(report.search.position)) return hunt; // else he is on another roof and searches there
	}

	Hunt hunt(report.targetId, report.fraction);

	// They have searched already before they gave up the fight.
	for (const CombatSquad& squad : squads)
	{
		if (squad.targetId == report.targetId && squad.fraction == report.fraction && squad.GetSearchMap().CanBeReachedFrom(report.search.position))
			hunt.map = squad.GetSearchMap();
	}

	if (hunt.map.GetLostTime() < report.lastSeenTime)
		hunt.map.Start(report.lastSeenPosition, report.lastSeenVelocity, report.lastSeenTime, report.search.position);

	hunts.push_back(hunt);
	return hunts.back();
}

FleeWay NpcCombatCoordinator::Report(const PanicReport& report)
{
	auto crowd = std::find_if(crowds.begin(), crowds.end(), [&](const PanicCrowd& crowd) { return crowd.dangerId == report.danger.id; });

	if (crowd == crowds.end())
		crowd = crowds.insert(crowds.end(), PanicCrowd(report.danger.id));

	return crowd->Report(report);
}

bool NpcCombatCoordinator::IsAnybodyAfter(const std::string& targetId) const
{
	return std::any_of(squads.begin(), squads.end(), [&](const CombatSquad& squad) { return squad.targetId == targetId; })
		|| std::any_of(hunts.begin(), hunts.end(), [&](const Hunt& hunt) { return hunt.targetId == targetId; });
}

float NpcCombatCoordinator::GetCombatTimeLeft(const std::string& targetId) const
{
	float timeLeft = -1.0f;

	for (const CombatSquad& squad : squads)
	{
		if (squad.targetId == targetId)
			timeLeft = std::max(timeLeft, squad.GetTimeLeft());
	}

	return timeLeft < 0.0f ? 1.0f : timeLeft; // only civilians are after it
}

float NpcCombatCoordinator::GetHuntTimeLeft(const std::string& targetId) const
{
	float timeLeft = 0.0f;

	for (const Hunt& hunt : hunts)
	{
		if (hunt.targetId == targetId)
			timeLeft = std::max(timeLeft, hunt.GetTimeLeft());
	}

	return timeLeft;
}

void NpcCombatCoordinator::AsyncUpdate()
{
	ZoneScopedN("NpcCombatCoordinator::AsyncUpdate");

	for (CombatSquad& squad : squads)
		squad.Update(Time::DeltaTimeF);

	for (Hunt& hunt : hunts)
		hunt.Update(Time::DeltaTimeF);

	for (PanicCrowd& crowd : crowds)
		crowd.Update();

	squads.erase(std::remove_if(squads.begin(), squads.end(), [](const CombatSquad& squad) { return squad.IsEmpty(); }), squads.end());
	hunts.erase(std::remove_if(hunts.begin(), hunts.end(), [](const Hunt& hunt) { return hunt.IsEmpty(); }), hunts.end());
	crowds.erase(std::remove_if(crowds.begin(), crowds.end(), [](const PanicCrowd& crowd) { return crowd.IsEmpty(); }), crowds.end());
}

void NpcCombatCoordinator::Serialize(json& target)
{
	Entity::Serialize(target);

	SERIALIZE_FIELD(target, squads);
	SERIALIZE_FIELD(target, hunts);
}

void NpcCombatCoordinator::Deserialize(json& source)
{
	Entity::Deserialize(source);

	DESERIALIZE_FIELD(source, squads);
	DESERIALIZE_FIELD(source, hunts);
}

void NpcCombatCoordinator::UpdateDebugUI()
{
	ImGui::Begin("npc combat coordinator");

	for (const CombatSquad& squad : squads)
	{
		ImGui::Text("%s against %s", squad.fraction.c_str(), squad.targetId.c_str());

		for (const CombatMember& member : squad.members)
		{
			const CombatOrder& order = member.order;

			ImGui::BulletText("%s: %s%s%s%s%s", member.report.npcId.c_str(), GetCombatRoleName(order.role),
				member.report.seesTarget ? ", sees the target" : "",
				order.isBehindCover ? ", has cover" : "",
				order.aimsToHit ? ", aims to hit" : "",
				order.maySwing ? ", may swing" : "");
		}
	}

	for (const Hunt& hunt : hunts)
	{
		ImGui::Text("%s hunts %s: %.0f %% of the time left, looked at %.0f %% of the ground around", hunt.fraction.c_str(), hunt.targetId.c_str(),
			hunt.GetTimeLeft() * 100.0f, hunt.map.GetLookedPart(25.0f) * 100.0f);

		for (const Hunter& hunter : hunt.hunters)
			ImGui::BulletText("%s", hunter.report.npcId.c_str());
	}

	for (const PanicCrowd& crowd : crowds)
	{
		ImGui::Text("%d run from %s, %.0f m are far enough%s", crowd.GetSize(), crowd.dangerId.c_str(), crowd.GetSafeDistance(),
			crowd.GetMap().IsReady() ? "" : ", no map yet");
	}

	ImGui::End();
}

REGISTER_ENTITY(NpcCombatCoordinator, "npc_combat_coordinator")
