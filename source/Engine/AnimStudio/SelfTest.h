#pragma once

#include <string>

// Checks of the .skmm document, foot contacts and body building against the real files and models. Run headless in a
// game, after its level is up: prints one line per check and returns whether all passed.

namespace AnimStudio
{
	struct SelfTestConfig
	{
		std::string gamesFolder;   // the folder holding the games, each with a GameData
		std::string gameData;      // this game's GameData: ragdolls are dropped for its models
		std::string humanModel;    // the model the contact and body checks use, with a hand-made body beside it
		std::string otherModel;    // one with the same bone names, to copy the body to
		float walkSpeed = 0.0f;    // the measured own speeds of its "walk" and "run" clips, m/s
		float runSpeed = 0.0f;
		std::string graph;         // an anim graph of this game, empty = none
		bool graphOnly = false;
	};

	bool RunSelfTest(const SelfTestConfig& config);
}
