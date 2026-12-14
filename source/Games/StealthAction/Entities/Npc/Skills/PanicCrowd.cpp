// The crowd of the civilians that run from one danger (NPC_AI_DESIGN.md §14): the flight of those who run from one danger.

#include "PanicCrowd.h"

#include "../Combat/CombatCoordinator.h"
#include "../Detection/NpcMind.h"
#include "../NpcBase.h"
#include "../NpcTuning.h"

#include <MathHelper.hpp>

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
}

std::map<std::string, PanicCrowd> PanicCrowd::crowds;

// ── The registry ──────────────────────────────────────────────────────────────────────────────────────────────────

void PanicCrowd::StepAll(double now, float dt)
{
	CombatCoordinator* director = CombatCoordinator::Get();
	if (director == nullptr) return;

	// Who is running: every NPC that can act, is panicking and knows of a danger, under the subject of that danger.
	std::map<std::string, std::vector<std::string>> gathered;
	for (NpcBase* npc : director->Npcs())
	{
		if (npc->CanAct() == false || npc->IsPanicking() == false) continue;

		const NpcRecord* danger = npc->GetMind().Danger(now);
		if (danger == nullptr) continue;

		gathered[NpcMind::DangerSubject(*danger)].push_back(npc->Id);
	}

	// The runners a crowd no longer has are out of it, and a crowd with no runners is gone.
	for (auto it = crowds.begin(); it != crowds.end();)
	{
		const auto found = gathered.find(it->first);
		if (found == gathered.end())
		{
			it = crowds.erase(it);
			continue;
		}

		const std::vector<std::string>& runners = found->second;
		for (auto step = it->second.steps.begin(); step != it->second.steps.end();)
		{
			if (std::find(runners.begin(), runners.end(), step->first) == runners.end())
				step = it->second.steps.erase(step);
			else
				++step;
		}
		++it;
	}

	// A danger that has runners and no crowd yet gets one.
	for (const auto& entry : gathered)
	{
		PanicCrowd& crowd = crowds[entry.first];
		for (const std::string& npcId : entry.second)
			crowd.steps[npcId];
	}

	for (auto& entry : crowds)
		entry.second.Step(*director, now, dt);
}

const FleeStep* PanicCrowd::StepFor(const std::string& npcId)
{
	for (const auto& entry : crowds)
	{
		const auto found = entry.second.steps.find(npcId);
		if (found != entry.second.steps.end()) return &found->second;
	}
	return nullptr;
}

const PanicCrowd* PanicCrowd::CrowdOf(const std::string& npcId)
{
	for (const auto& entry : crowds)
		if (entry.second.steps.count(npcId) > 0) return &entry.second;
	return nullptr;
}

const PanicCrowd* PanicCrowd::Find(const std::string& dangerSubject)
{
	const auto found = crowds.find(dangerSubject);
	return found == crowds.end() ? nullptr : &found->second;
}

void PanicCrowd::Clear()
{
	crowds.clear();
}

// ── One crowd ─────────────────────────────────────────────────────────────────────────────────────────────────────

void PanicCrowd::Step(CombatCoordinator& director, double now, float dt)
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

// Who is running: the runners of the crowd that are still acting and where they are, and the freshest danger any of them knows of.
void PanicCrowd::GatherTheRunners(CombatCoordinator& director, double now, std::vector<Runner>& runners, const NpcRecord*& freshest)
{
	for (auto& entry : steps)
	{
		const NpcBase* npc = director.FindActing(entry.first);
		if (npc == nullptr) continue;

		runners.push_back({ entry.first, &entry.second, npc->Position });

		// Where the danger is: the shooter (a hostile, then an armed stranger, then a shot heard, then a body), the freshest record of that kind that
		// any runner holds.
		const NpcRecord* danger = npc->GetMind().Danger(now);
		if (danger != nullptr && (freshest == nullptr || DangerRank(*danger) > DangerRank(*freshest)
			|| (DangerRank(*danger) == DangerRank(*freshest) && danger->time > freshest->time)))
			freshest = danger;
	}
}

// Where it is: the newest that any runner knows of that same danger, seen or only heard, so a shooter that walks on while it fires is
// followed. A shot heard is placed off by a part of the distance (the farther, the more), so of what the runners took in at about the same
// moment the crowd goes by the surest: a sighting, else the one who heard it from nearest. Otherwise every shot would move the danger by
// the blur alone, and the field and the crowd with it.
glm::vec3 PanicCrowd::WhereTheDangerIs(CombatCoordinator& director, const NpcRecord* freshest, const std::string& subject, const std::vector<Runner>& runners)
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
		const NpcBase* npc = director.FindActing(runner.npcId);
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

// The shooting goes on: every shot of the danger that a runner hears after this moves "far enough" out, and the crowd on with it. The shots
// there already were when the danger was first known do not count (the start is `farStart`), and neither do the ones of a danger that is
// new to the crowd.
void PanicCrowd::PushTheDangerFartherOut(CombatCoordinator& director, const std::string& subject, bool first, const std::vector<Runner>& runners)
{
	const NpcPanicTuning& tuning = NpcSituationTuning::Get().panic;

	std::vector<double> shots;
	for (const Runner& runner : runners)
	{
		const NpcBase* npc = director.FindActing(runner.npcId);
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
void PanicCrowd::ResolveTheCrowdLoad(double now, const std::vector<Runner>& runners)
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
void PanicCrowd::PushTheRunnersApart(const NpcPanicTuning& tuning, const NpcRecord* freshest, const std::vector<Runner>& runners)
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
		FleeStep& step = *runners[i].step;
		const glm::vec3& position = runners[i].position;

		step = freshest != nullptr ? field.Step(position) : FleeStep();
		if (step.state != FleeStep::State::Flow) continue;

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

		const glm::vec3 direction = step.direction + push * tuning.separationWeight;
		if (glm::length(direction) > 0.01f)
			step.direction = glm::normalize(direction);
	}
}

std::string PanicCrowd::Describe(double now) const
{
	int flowing = 0;
	for (const auto& entry : steps)
		flowing += entry.second.state == FleeStep::State::Flow ? 1 : 0;

	char text[128];
	snprintf(text, sizeof(text), "%d running, %d on the field (%d cells, far enough %.0f m), %.2f ms", static_cast<int>(steps.size()), flowing,
		field.Cells(), field.Far(), stepMs);
	return text;
}
