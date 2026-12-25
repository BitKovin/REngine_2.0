#pragma once

#include "NpcBase.h"
#include "Animators/NpcMeleeAnimator.h"

// A guard with a sword. How he fights is in CombatMelee.
class NpcGuardMelee : public NpcBase
{
public:

	NpcGuardMelee();

	std::shared_ptr<CombatBase> CreateCombat() override;

	bool IsPlayingRootMotionAnimation() override;

protected:

	// Moves him by the root motion of his swings and passes their events to the combat.
	void UpdateAnimations(bool forceFullUpdate = false) override;

	// Also works for derived classes with a subclass of NpcMeleeAnimator.
	NpcMeleeAnimator* GetMeleeAnimator() const
	{
		return static_cast<NpcMeleeAnimator*>(animator.get());
	}
};
