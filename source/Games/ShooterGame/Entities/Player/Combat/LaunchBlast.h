#pragma once

#include <vector>

#include <glm/glm.hpp>

class Entity;
class NpcHumanBase;

// What the launching blasts share: a bowling hit, the slam's shockwave and the concussion grenade (COMBAT_DESIGN.md,
// sections 5 and 7). They throw enemies, their damage is plain damage (no stagger, no gore).
class LaunchBlast
{
public:

	// Every enemy that can be thrown (NpcHumanBase family, alive, not in a ragdoll) touching the sphere. Walls do not count.
	static std::vector<NpcHumanBase*> FindEnemies(const glm::vec3& center, float radius, const Entity* ignore = nullptr);

	// Plain damage by the player.
	static void Damage(NpcHumanBase* npc, float damage);

	// Launches the enemy away from the center and up, with real speeds (m/s) and lowered gravity. `carry` (may be zero)
	// bends the way it goes: the direction of whatever set off the blast. An enemy that resists launches stays.
	static void Throw(NpcHumanBase* npc, const glm::vec3& center, const glm::vec3& carry, float speed, float upSpeed);

	// The explosion effect without its damage.
	static void ShowPop(const glm::vec3& center, float radius);
};
