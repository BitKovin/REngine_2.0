#pragma once

// The pain ladder (NPC_AI_DESIGN.md §17.8): what one hit does to an NPC. Its damage picks the step (flinch, falter, stagger,
// knockdown) and poise, which a run of hits wears down, staggers it when it is gone. Poise comes back whole after a pause
// without hits. Main thread (it is asked when the hit arrives); the numbers are the profile's `pain` block.

#include "../NpcData.h"

enum class NpcPainLevel : int
{
	None,
	Flinch,      // a short stun that never cancels a committed swing
	Falter,      // cancels the current action
	Stagger,     // helpless for a while; a feeding target (player verbs, later)
	Knockdown    // ragdoll
};

inline const char* NpcPainLevelName(NpcPainLevel level)
{
	switch (level)
	{
	case NpcPainLevel::Flinch: return "flinch";
	case NpcPainLevel::Falter: return "falter";
	case NpcPainLevel::Stagger: return "stagger";
	case NpcPainLevel::Knockdown: return "knockdown";
	default: return "none";
	}
}

// What the tests read: how many times each step happened and how long the last one lasts.
struct NpcPainStats
{
	int flinches = 0;
	int falters = 0;
	int staggers = 0;
	int knockdowns = 0;
	NpcPainLevel last = NpcPainLevel::None;
	double lastTime = -1.0e9;
};

class NpcPain
{
public:

	NpcPainLevel Hit(const NpcPainTuning& tuning, float damage, double now)
	{
		if (poise < 0.0f || now - lastHit > tuning.regenDelay)
			poise = tuning.poise;

		lastHit = now;
		poise -= damage;

		NpcPainLevel level = NpcPainLevel::None;
		if (damage >= tuning.knockdownDamage) level = NpcPainLevel::Knockdown;
		else if (damage >= tuning.staggerDamage) level = NpcPainLevel::Stagger;
		else if (damage >= tuning.falterDamage) level = NpcPainLevel::Falter;
		else if (damage >= tuning.flinchDamage) level = NpcPainLevel::Flinch;

		// Out of poise: it staggers, and has all of it again afterwards.
		if (poise <= 0.0f)
		{
			if (level < NpcPainLevel::Stagger) level = NpcPainLevel::Stagger;
			poise = tuning.poise;
		}

		return level;
	}

	// How long a step lasts (a knockdown lasts as long as the ragdoll does).
	static float Duration(const NpcPainTuning& tuning, NpcPainLevel level)
	{
		switch (level)
		{
		case NpcPainLevel::Flinch: return tuning.flinchTime;
		case NpcPainLevel::Falter: return tuning.falterTime;
		case NpcPainLevel::Stagger: return tuning.staggerTime;
		default: return 0.0f;
		}
	}

private:

	float poise = -1.0f;
	double lastHit = -1.0e9;
};
