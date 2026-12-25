#include "NpcGuardMelee.h"
#include "Combat/CombatMelee.h"

NpcGuardMelee::NpcGuardMelee()
{
	npcType = NpcType::Guard;
	modelPath = "GameData/models/npc/guard.glb";
	hostileTags.insert("bandit");

	animator = std::make_unique<NpcMeleeAnimator>(this);
}

std::shared_ptr<CombatBase> NpcGuardMelee::CreateCombat()
{
	return make_shared<CombatMelee>(this);
}

bool NpcGuardMelee::IsPlayingRootMotionAnimation()
{
	return GetMeleeAnimator()->actionAnimation->IsAnimationPlaying();
}

void NpcGuardMelee::UpdateAnimations(bool forceFullUpdate)
{
	NpcMeleeAnimator* meleeAnimator = GetMeleeAnimator();

	// actionAnimation is now in NpcAnimatorBase, accessible via the melee cast
	meleeAnimator->actionAnimation->Rotation = mesh->Rotation;

	NpcBase::UpdateAnimations(forceFullUpdate);

	if (!controller) return;

	// Apply root motion from the action animation (attacks, stun)
	vec3 currPos = controller->GetPosition();
	auto rootMotion = meleeAnimator->actionAnimation->PullRootMotion();
	controller->SetPosition(currPos + rootMotion.Position);

	auto events = meleeAnimator->PullAnimationEvents();
	for (auto& event : events) combat->OnAnimationEvent(event);
}

REGISTER_ENTITY(NpcGuardMelee, "npc_guard_melee")
