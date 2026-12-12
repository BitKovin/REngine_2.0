#pragma once

#include "NpcSkill.h"

// A VIP and its bodyguards (NPC_AI_DESIGN.md §14.3): does what the Escort situation orders. A bodyguard walks to its slot round the
// VIP and covers the sector outward from it (its gaze sweeps it); in an evacuation the lead runs ahead to the safe room, the rear
// stays between the VIP and the threat, and the VIP itself runs to the safe room.
class EscortSkill : public NpcSkill
{
public:

	const char* Id() const override { return "escort"; }

	float Want(const NpcContext& context) const override;
	void Update(NpcContext& context) override;

	std::string Describe(double now) const override { return mode; }

private:

	std::string mode = "idle";
};
