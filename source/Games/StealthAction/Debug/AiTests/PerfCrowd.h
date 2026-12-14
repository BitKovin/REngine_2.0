#pragma once

// The crowd benchmark (NPC_AI_DESIGN.md 21, 25.16): hundreds of NPCs on a real map, put through a calm routine, a player who makes
// everything active (a gunman in the middle of them), and the hunt that follows, with the frame time of every phase.
//
//   StealthAction.exe -no_map -perf_crowd [count] [civilianShare]            rendered: the real frame, render cost included
//   StealthAction.exe -headless -no_map -perf_crowd [count] [civilianShare]  no window: the game update and the AI
//
// The run opens the map itself (the one in the file, or -map <file>). The numbers of the script are in GameData/ai/perf_crowd.json. The
// results go to stdout and SaveData/perf_crowd.log. The test suite runs a smaller crowd through the same script (Scenarios/Perf.cpp).

#ifndef DISTRIBUTION

#include "AiTest.h"

#include <glm.h>
#include <Helpers/JsonHelper.hpp>
#include <Helpers/StringHelper.h> // the global `json` alias

#include <map>
#include <random>
#include <string>
#include <vector>

namespace AiTest
{
	struct CrowdTuning
	{
		std::string map = "test3.bsp";    // in GameData/maps (-map picks another)
		int count = 500;                  // NPCs
		float civilianShare = 0.6f;       // of them: the rest are guards
		std::map<std::string, float> guardMix = { { "npc_guard", 13.0f }, { "npc_guard_melee", 4.0f }, { "npc_guard_hybrid", 2.0f }, { "npc_officer", 1.0f } };
		float spacing = 1.6f;             // metres between two NPCs at the start
		float maxRadius = 250.0f;         // the crowd is spread over the map no further from the player than this
		int routeSteps = 10;              // a route is the walk of this many cells from where the NPC stands
		float waitMin = 2.0f;             // seconds an NPC stays at the end of its route
		float waitMax = 8.0f;
		float settleSeconds = 3.0f;       // after the spawn, not measured
		float calmSeconds = 20.0f;
		float hostileSeconds = 25.0f;
		float searchSeconds = 20.0f;
		float shotInterval = 0.35f;       // the gunman fires this often
		float sampleInterval = 1.0f;      // what the NPCs are doing is counted this often

		NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CrowdTuning, map, count, civilianShare, guardMix, spacing, maxRadius, routeSteps, waitMin, waitMax,
			settleSeconds, calmSeconds, hostileSeconds, searchSeconds, shotInterval, sampleInterval)

		static CrowdTuning Load();
	};

	// What one phase of the script cost.
	struct CrowdPhaseReport
	{
		std::string name;
		int frames = 0;
		double meanMs = 0.0;
		double p99Ms = 0.0;
		double worstMs = 0.0;
		double layerMs[8] = {};            // NpcPerf layers, thread time per frame
		std::map<std::string, double> census; // mean number of NPCs in each state over the samples
	};

	class PerfCrowd
	{
	public:
		enum class Phase { Calm, Hostile, Search, Done };

		// Removes the map's NPCs and spreads the crowd over the map around the player. False, with the reason, when the map has not room for it.
		bool Spawn(Puppet& puppet, const CrowdTuning& tuning, std::string& problem);

		// One frame of the script. `frameMs` is the time the frame took, `dt` the game's step; the puppet is updated by the caller before the game
		// step. Returns false once the last phase is over.
		bool Frame(Puppet& puppet, double frameMs, float dt);

		// True while the crowd settles after the spawn (its frames are not counted).
		bool Settling() const { return phase == Phase::Calm && settleLeft > 0.0f; }

		Phase CurrentPhase() const { return phase; }
		const std::vector<CrowdPhaseReport>& Reports() const { return reports; }
		int Count() const { return static_cast<int>(npcCount); }

		// The text of the results, one block per phase.
		std::string Text() const;

	private:
		CrowdTuning tuning;
		World world;
		size_t npcCount = 0;
		Phase phase = Phase::Calm;
		float settleLeft = 0.0f;
		float phaseLeft = 0.0f;
		float shotTimer = 0.0f;
		float sampleTimer = 0.0f;
		int samples = 0;
		std::vector<double> frameTimes;
		std::mt19937 tourRandom;
		CrowdPhaseReport current;
		std::vector<CrowdPhaseReport> reports;

		void BeginPhase(Phase next, Puppet& puppet);
		void EndPhase();
		void Sample();
	};

	// -perf_crowd: installs the frame hook that runs the script on the loaded map and quits when it is over. No-op without the flag.
	void InitPerfCrowdFromArguments();
}

#endif
