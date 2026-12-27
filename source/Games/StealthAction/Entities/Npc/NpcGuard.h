#pragma once

#include "NpcBase.h"

// The guards (NPC_AI_DESIGN.md 17): armed, they run to the alarm, confront a trespasser and fight. The faction classes (Factions/)
// derive from these and only say whose side they are on.
class NpcGuardBase : public NpcBase
{
public:
	bool UsesBodyReaction() const override { return true; }

	NpcGuardBase();
};

// A gunman: shoots, and shoves with a kick when a hostile is on top of him.
class NpcGuardRanged : public NpcGuardBase
{
public:
	NpcGuardRanged();
};

// A swordsman: fights with the blade only.
class NpcGuardMelee : public NpcGuardBase
{
public:
	NpcGuardMelee();
};

// A gunman with a sword: draws it when a hostile comes within 4 m.
class NpcGuardHybrid : public NpcGuardRanged
{
public:
	NpcGuardHybrid();
};
