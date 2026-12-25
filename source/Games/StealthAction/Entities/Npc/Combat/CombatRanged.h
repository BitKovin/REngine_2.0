#pragma once

#include "AttackCombatBase.h"

class Entity;

// Keeps his distance, changes his place now and then and shoots.
class CombatRanged : public AttackCombatBase
{
public:
	CombatRanged(NpcBase* owner) : AttackCombatBase(owner) {}

	void Fight(float deltaTime) override;
	void StopFight() override;

	std::string GetFightText() const override { return "ranged"; }

private:
	void UpdateShooting();
	void Shoot(Entity* target);

	vec3 FindAttackLocation();
	bool CheckAttackLocation(vec3 location, vec3 targetLocation);
	bool CheckAttackLOS(vec3 location, vec3 targetLocation);

	float attackDesiredRange = 10.0f; // he tries to keep this distance
};
