#pragma once

#include "NpcSkill.h"

// Uneasy and scared (NPC_AI_DESIGN.md §14.1): short of a panic, an NPC that fears something it knows of gives ground. Uneasy it
// glances at it, steps away and mutters; scared it backs away facing it, with its hands up when a gun is on it. It stops at its own
// distance (the profile's `afraid`); a panic is FleeSkill's. Once the fear is gone it stays and watches the place until it has been calm
// for the profile's calm time (14.2); only then does the routine go on.
class AfraidSkill : public NpcSkill
{
public:

	const char* Id() const override { return "afraid"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override;
	void Update(NpcContext& context) override;

	std::string Describe(double now) const override { return mode; }

private:

	std::string mode = "idle";
};
