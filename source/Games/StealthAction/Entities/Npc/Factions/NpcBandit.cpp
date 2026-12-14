// The bandits: hostile to the watch and to strangers.

#include "../NpcGuard.h"

#include <RegisterLevelObject.h>

class NpcBanditGuardRanged : public NpcGuardRanged
{
public:
	NpcBanditGuardRanged() { profile.faction = "bandit"; }
};

class NpcBanditGuardMelee : public NpcGuardMelee
{
public:
	NpcBanditGuardMelee() { profile.faction = "bandit"; }
};

class NpcBanditGuardHybrid : public NpcGuardHybrid
{
public:
	NpcBanditGuardHybrid() { profile.faction = "bandit"; }
};

REGISTER_ENTITY(NpcBanditGuardRanged, "npc_bandit")
REGISTER_ENTITY(NpcBanditGuardMelee, "npc_bandit_melee")
REGISTER_ENTITY(NpcBanditGuardHybrid, "npc_bandit_hybrid")
