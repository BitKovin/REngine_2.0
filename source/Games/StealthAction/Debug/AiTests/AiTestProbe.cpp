#include "AiTest.h"

#ifndef DISTRIBUTION

#include <AiPerception/ObservationTarget.h>
#include <AiPerception/Observer.h>

#include "../../Entities/Npc/NpcBase.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace AiTest
{
	namespace
	{
		const char* InvestigationName(InvestigationReason reason)
		{
			switch (reason)
			{
			case InvestigationReason::Hunting: return "Hunting";
			case InvestigationReason::Attacked: return "Attacked";
			case InvestigationReason::NpcInTrouble: return "NpcInTrouble";
			case InvestigationReason::WeaponFire: return "WeaponFire";
			case InvestigationReason::Body: return "Body";
			case InvestigationReason::Explosion: return "Explosion";
			case InvestigationReason::Scream: return "Scream";
			case InvestigationReason::Suspicious: return "Suspicious";
			case InvestigationReason::LoudNoise: return "LoudNoise";
			case InvestigationReason::Noise: return "Noise";
			case InvestigationReason::Trespasser: return "Trespasser";
			case InvestigationReason::LookAt: return "LookAt";
			default: return "?";
			}
		}
	}

	void Probe::Begin(const std::string& scenario)
	{
		latest.clear();
		lastPositions.clear();
		lastTime = 0.0;
		lastRow = -1.0;
		csv = "time,name,class,alive,x,y,z,speed,yaw,distance,detection,attacking,following,sees,perceives,hears,investigation,job\n";
	}

	const Snapshot* Probe::Find(const std::string& name) const
	{
		for (const Snapshot& snapshot : latest)
		{
			if (snapshot.name == name) return &snapshot;
		}
		return nullptr;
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
			}

			if (npc->currentInvestigation)
				snapshot.investigation = InvestigationName(npc->currentInvestigation->reason);
			snapshot.doingJob = npc->DoingTask;

			snapshot.attacking = npc->IsInCombat();
			snapshot.following = npc->IsDealingWithTarget();
			snapshot.sees = npc->SeesTarget();

			snapshots.push_back(snapshot);
		}

		lastPositions.clear();
		for (const Snapshot& snapshot : snapshots)
			lastPositions.emplace_back(snapshot.id, snapshot.position);

		latest = snapshots;

		// A trace row per NPC four times a second.
		if (time - lastRow < 0.25) return;
		lastRow = time;

		char row[512];
		for (const Snapshot& s : snapshots)
		{
			snprintf(row, sizeof(row), "%.2f,%s,%s,%d,%.2f,%.2f,%.2f,%.2f,%.0f,%.2f,%.2f,%d,%d,%d,%d,%d,%s,%d\n",
				time, s.name.c_str(), s.className.c_str(), s.alive ? 1 : 0, s.position.x, s.position.y, s.position.z, s.speed,
				s.yaw, s.distanceToPlayer, s.detection, s.attacking ? 1 : 0, s.following ? 1 : 0, s.sees ? 1 : 0, s.perceives ? 1 : 0, s.hears ? 1 : 0,
				s.investigation.c_str(), s.doingJob ? 1 : 0);
			csv += row;
		}
	}
}

#endif
