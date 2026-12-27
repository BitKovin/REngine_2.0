#pragma once

#include "NpcBase.h"
#include "Animators/NpcMeleeAnimator.h"

// A guard with a sword. How he fights is in CombatMelee.
class NpcGuardMelee : public NpcBase
{
public:

	NpcGuardMelee();

	std::shared_ptr<CombatBase> CreateCombat() override;
};
