#pragma once

#include "CombatBase.h"

// A guard attacks his target, or follows it: a trespasser, or somebody he warns before he attacks.
class GuardCombat : public CombatBase
{
public:
	GuardCombat(NpcBase* owner) : CombatBase(owner) {}

	void Update(float deltaTime) override;
	std::string GetDebugText() const override;

private:
	void UpdateAttack(float deltaTime);
	void UpdateFollow(float deltaTime);
};
