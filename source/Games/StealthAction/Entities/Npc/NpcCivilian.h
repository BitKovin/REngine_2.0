#pragma once

#include "NpcBase.h"

// A townsperson (NPC_AI_DESIGN.md 14): unarmed, panics and runs from danger, and tells a guard what it saw.
class NpcCivilian : public NpcBase
{
public:
	bool UsesBodyReaction() const override { return true; }

	NpcCivilian();
};
