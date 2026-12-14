#include "AiTest.h"

#ifndef DISTRIBUTION

#include <AiPerception/ObservationTarget.h>
#include <AiPerception/Observer.h>

#include "../../Entities/Npc/NpcBase.h"
#include "../../Entities/Npc/Combat/CombatCoordinator.h"

#include <Time.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace AiTest
{
	void Probe::Begin(const std::string& scenario)
	{
		latest.clear();
		perceivedAt.clear();
		lastPositions.clear();
		lastTime = 0.0;
		lastRow = -1.0;
		csv = "time,name,class,alive,x,y,z,speed,yaw,distance,detection,attacking,sees,perceives,hears,role,skill,alert,mode\n";
	}

	const Snapshot* Probe::Find(const std::string& name) const
	{
		for (const Snapshot& snapshot : latest)
		{
			if (snapshot.name == name) return &snapshot;
		}
		return nullptr;
	}

	double Probe::PerceivedAt(const std::string& subject) const
	{
		const auto found = perceivedAt.find(subject);
		return found == perceivedAt.end() ? -1.0 : found->second;
	}

	void Probe::Sample(double time, const Puppet& puppet, const World& world)
	{
		const double dt = time - lastTime;
		lastTime = time;

		const std::string playerId = puppet.Id();
		const glm::vec3 playerPosition = puppet.Position();

		std::vector<Snapshot> snapshots;
		perceived = false;

		for (NpcBase* npc : world.Npcs())
		{
			Snapshot snapshot;
			snapshot.name = npc->Name;
			snapshot.id = npc->Id;
			snapshot.className = npc->ClassName;
			snapshot.alive = npc->ShowsAwareness();
			snapshot.position = npc->Position;
			snapshot.yaw = npc->Rotation.y;
			snapshot.distanceToPlayer = glm::distance(glm::vec2(npc->Position.x, npc->Position.z), glm::vec2(playerPosition.x, playerPosition.z));

			if (npc->observer)
			{
				const glm::vec3 forward = npc->observer->forward;
				snapshot.yaw = glm::degrees(std::atan2(forward.x, forward.z));
			}

			for (const auto& last : lastPositions)
			{
				if (last.first == snapshot.id && dt > 1.0e-4)
				{
					const glm::vec3 moved = snapshot.position - last.second;
					snapshot.speed = static_cast<float>(glm::length(glm::vec2(moved.x, moved.z)) / dt);
				}
			}

			std::vector<NpcBase::AwarenessReading> readings;
			npc->GetAwareness(readings);
			for (const NpcBase::AwarenessReading& reading : readings)
			{
				if (reading.subject == playerId)
					snapshot.detection = std::max(snapshot.detection, reading.value);
			}

			if (npc->observer)
			{
				for (const std::shared_ptr<ObservationTarget>& target : npc->observer->visibleTargets)
				{
					if (target->ownerId == playerId) snapshot.perceives = true;
				}
				for (const HeardSound& sound : npc->observer->heardSounds)
				{
					if (sound.causerId == playerId) snapshot.hears = true;
				}
				perceived |= snapshot.perceives || snapshot.hears;

				// What each NPC senses of everybody (sight, sounds): the knowledge watch of the NPC subjects reads it.
				for (const SightResult& result : npc->observer->sightResults)
				{
					if (result.target != nullptr)
						perceivedAt[result.target->ownerId] = Time::GameTime;
				}
				for (const HeardSound& sound : npc->observer->heardSounds)
					perceivedAt[sound.causerId] = Time::GameTime;
			}

			snapshot.skill = npc->CurrentSkillId();
			snapshot.mode = npc->CurrentSkillDescription(Time::GameTime);
			for (char& c : snapshot.mode)
				if (c == ',' || c == '\n') c = ';';
			snapshot.alert = static_cast<int>(npc->GetMind().alert);
			snapshot.sees = npc->GetMind().Sees(playerId);
			snapshot.attacking = snapshot.skill == std::string("fight");

			NpcOrder order;
			std::string subject;
			if (CombatCoordinator::FindOrder(npc->Id, SituationKind::Combat, order, subject))
				snapshot.role = NpcRoleName(order.role);

			snapshots.push_back(snapshot);
		}

		lastPositions.clear();
		for (const Snapshot& snapshot : snapshots)
			lastPositions.emplace_back(snapshot.id, snapshot.position);

		latest = snapshots;

		// A trace row per NPC four times a second.
		if (time - lastRow < 0.25) return;
		lastRow = time;

		char row[768];
		for (const Snapshot& s : snapshots)
		{
			snprintf(row, sizeof(row), "%.2f,%s,%s,%d,%.2f,%.2f,%.2f,%.2f,%.0f,%.2f,%.2f,%d,%d,%d,%d,%s,%s,%d,%s\n",
				time, s.name.c_str(), s.className.c_str(), s.alive ? 1 : 0, s.position.x, s.position.y, s.position.z, s.speed,
				s.yaw, s.distanceToPlayer, s.detection, s.attacking ? 1 : 0, s.sees ? 1 : 0, s.perceives ? 1 : 0, s.hears ? 1 : 0,
				s.role.c_str(), s.skill.c_str(), s.alert, s.mode.c_str());
			csv += row;
		}
	}
}

#endif
