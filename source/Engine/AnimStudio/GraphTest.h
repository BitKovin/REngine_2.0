#pragma once

#include <functional>
#include <string>

// Checks of the anim graph with the real graph of a game: headless, one line per check.

namespace AnimStudio
{
	using CheckFunction = std::function<void(bool passed, const char* name, const std::string& measured)>;

	void RunGraphTest(const std::string& graphPath, const CheckFunction& check);

	// The part about additive poses and the nodes that sample, blend and change poses (PoseTest.cpp).
	void RunPoseTest(const std::string& graphPath, const CheckFunction& check);

	// Graphs that change a few things of another one (ChildTest.cpp).
	void RunChildTest(const std::string& graphPath, const CheckFunction& check);

	// Root motion of montages through slots, blends and switches, with clips made for it.
	void RunRootMotionTest(const std::string& graphPath, const CheckFunction& check);

	// Notifies and montages (NotifyTest.cpp).
	void RunNotifyTest(const std::string& graphPath, const CheckFunction& check);

	// A character that is saved and loaded (SaveTest.cpp).
	void RunSaveTest(const std::string& graphPath, const CheckFunction& check);
}
