#pragma once

// Dodging (NPC_AI_DESIGN.md §17.9): a trained NPC that sees a player aim a gun at it for a moment steps out of the line with a
// slide, after a small dip that gives the player something to read (and to bait). One cooldown, never in the middle of its
// own committed blow. The skills that fight call it first; while it returns true the dodge is the only writer of the intent.

#include "../Skills/NpcSkill.h"

class NpcDodge
{
public:

	// `sees`: the NPC is looking at the target (the aim of somebody it cannot see means nothing to it).
	bool Update(NpcContext& context, const std::string& subject, bool sees);

	int Count() const { return dodges; }

	// The player `target` holds a gun and points it at `at` within `cone` degrees, from no farther than `range`.
	static bool AimsAt(const Entity* target, const vec3& at, float range, float cone);

private:

	enum class Phase { None, Tell, Step };

	Phase phase = Phase::None;
	double aimedSince = -1.0;
	double lastDodge = -1.0e9;
	double until = 0.0;
	vec3 destination = vec3();
	int dodges = 0;

	bool Begin(NpcContext& context, const std::string& subject);
};
