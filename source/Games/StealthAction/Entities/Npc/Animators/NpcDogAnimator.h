#pragma once

#include "NpcAnimatorBase.h"

// The dog (NPC_AI_DESIGN.md 16.6): the quadruped rig has its own clips (idle, run, attack, stun) and carries no weapon, so there is no
// weapon layer: the locomotion is idle or run, and the bite and the stun are the action animation of the base.
class NpcDogAnimator : public NpcAnimatorBase
{
public:

	NpcDogAnimator(Entity* ownerEntity) : NpcAnimatorBase(ownerEntity) {}

	void Update() override;

protected:

	void LoadAssets() override;
};
