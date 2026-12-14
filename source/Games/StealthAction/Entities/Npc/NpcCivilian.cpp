#include "NpcCivilian.h"

#include <RegisterLevelObject.h>

NpcCivilian::NpcCivilian()
{
	profile.model = "GameData/models/npc/base.glb";
	profile.voice = "Civilian";
	profile.skills = { "avoid_hazard", "flee", "report", "investigate", "routine" };
	profile.acuity = 0.8f;
	profile.walkSpeed = 1.7f;
	profile.runSpeed = 4.5f;
	profile.glanceTime = 1.2f;
	profile.armed = false;
	profile.witness = true;
	profile.panics = true;
	profile.investigate.speed = 1.9f;
}

REGISTER_ENTITY(NpcCivilian, "npc_civilian")
