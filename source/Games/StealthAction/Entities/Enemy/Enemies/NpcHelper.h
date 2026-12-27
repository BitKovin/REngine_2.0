#pragma once

#include <glm.h>
#include <Entity.h>


class NpcHelper
{
public:

	static bool CheckParry(vec3 npcForward, Entity* entity);
	static bool CheckBlock(vec3 npcForward, Entity* entity);

	static vec3 GetVelocity(Entity* entity);

private:

};
