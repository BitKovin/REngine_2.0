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

REGISTER_ENTITY(NpcGuardMelee, "npc_guard_melee")
