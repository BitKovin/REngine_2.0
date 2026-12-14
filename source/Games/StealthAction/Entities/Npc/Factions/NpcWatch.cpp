// The town watch: guards of the law, friends of the townspeople.

#include "../NpcGuard.h"

#include <RegisterLevelObject.h>

class NpcWatchGuardRanged : public NpcGuardRanged
{
public:
	NpcWatchGuardRanged() { profile.faction = "watch"; }
};

class NpcWatchGuardMelee : public NpcGuardMelee
{
public:
	NpcWatchGuardMelee() { profile.faction = "watch"; }
};

class NpcWatchGuardHybrid : public NpcGuardHybrid
{
public:
	NpcWatchGuardHybrid() { profile.faction = "watch"; }
};

// A watch officer: a gunman with a radio and sharper eyes.
class NpcWatchOfficer : public NpcGuardRanged
{
public:
	NpcWatchOfficer()
	{
		profile.faction = "watch";
		profile.voice = "Officer";
		profile.acuity = 1.2f;
		profile.radio = true;
	}
};

REGISTER_ENTITY(NpcWatchGuardRanged, "npc_guard")
REGISTER_ENTITY(NpcWatchGuardMelee, "npc_guard_melee")
REGISTER_ENTITY(NpcWatchGuardHybrid, "npc_guard_hybrid")
REGISTER_ENTITY(NpcWatchOfficer, "npc_officer")
