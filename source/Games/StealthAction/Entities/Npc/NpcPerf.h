#pragma once

// What the AI layers cost per frame (NPC_AI_DESIGN.md 21). The benchmark (-perf_crowd) and the budget scenario switch it on and read the
// totals; otherwise a scope is a branch on a flag. The times of the NPCs that run on worker threads are added up, so a layer's total can be
// more than a frame (it is thread time, not frame time).

#include <atomic>
#include <chrono>
#include <cstdint>

namespace NpcPerf
{
	enum class Layer : int
	{
		Async,       // NpcBase::AsyncUpdate: the whole of an NPC's own update (worker threads)
		Brain,       // ...of which NpcBase::UpdateBrain: everything the brain does
		Mind,        // ......of which the Mind: inbox, senses, memory, concerns, situations sync
		Skill,       // ......of which choosing and running a skill
		Animation,   // ...of which the pose
		Hitboxes,    // ...of which the hitbox pose
		Director,    // CombatCoordinator::Step (main thread)
		Late,        // NpcBase::LateUpdate (main thread)
		Count
	};

	inline std::atomic<bool> enabled{ false };
	inline std::atomic<int64_t> nanoseconds[static_cast<int>(Layer::Count)] = {};

	inline const char* Name(Layer layer)
	{
		static const char* const names[] = { "async", "brain", "mind", "skill", "animation", "hitboxes", "director", "late" };
		return names[static_cast<int>(layer)];
	}

	// Adds the time between its construction and its end to a layer.
	class Scope
	{
	public:
		explicit Scope(Layer layerToTime) : layer(layerToTime), active(enabled.load(std::memory_order_relaxed))
		{
			if (active)
				started = std::chrono::steady_clock::now();
		}

		~Scope()
		{
			if (active)
				nanoseconds[static_cast<int>(layer)] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
		}

		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		Layer layer;
		bool active;
		std::chrono::steady_clock::time_point started;
	};

	// Milliseconds a layer has taken since the last call (and the counter starts again).
	inline double Take(Layer layer)
	{
		return static_cast<double>(nanoseconds[static_cast<int>(layer)].exchange(0)) * 1.0e-6;
	}
}
