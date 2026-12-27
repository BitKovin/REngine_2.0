#include "AnimSelfTest.h"

#ifndef DISTRIBUTION

#include <cstdio>
#include <cstdlib>

#include <AnimStudio/SelfTest.h>
#include <EngineMain.h>

#include "NpcAnimRival.h"

void InitAnimSelfTestFromArguments()
{
	EngineMain* engine = EngineMain::MainInstance;
	if (engine == nullptr) return;

	if (engine->Arguments.count("anim_selftest") > 0 || engine->Arguments.count("anim_preview") > 0) RegisterNpcAnimRival();
	if (engine->Arguments.count("anim_selftest") == 0) return;

	// The first frame: the level and the physics are up by then.
	engine->FrameHook = []() -> bool
	{
		AnimStudio::SelfTestConfig config;
		config.gamesFolder = "..";
		config.gameData = "GameData";
		config.humanModel = "GameData/models/npc/base.glb";
		config.otherModel = "GameData/models/npc/guard.glb";
		config.walkSpeed = 1.5f;
		config.runSpeed = 3.5f;
		config.graph = "GameData/animations/npc/graph/guard.animgraph.json";
		config.graphOnly = EngineMain::MainInstance->Arguments.count("anim_graph_only") > 0;

		const bool passed = AnimStudio::RunSelfTest(config);

		// Ending in the middle of a frame: without the destructors of a running game, only the output is flushed.
		std::fflush(stdout);
		std::fflush(stderr);
		std::_Exit(passed ? 0 : 1);
	};
}

#endif
