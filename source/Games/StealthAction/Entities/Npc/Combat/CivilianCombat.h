#pragma once

#include "CombatBase.h"

// A civilian does not fight. While he is scared he runs away and hides, that is Panic. As soon as he has calmed down, or stands
// next to a guard, he tells what he saw: WitnessInvestigation.
class CivilianCombat : public CombatBase
{
public:
	CivilianCombat(NpcBase* owner) : CombatBase(owner) {}

	void Update(float deltaTime) override;
	std::string GetDebugText() const override { return "Combat"; }
};
