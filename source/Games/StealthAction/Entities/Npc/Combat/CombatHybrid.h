#pragma once

#include "CombatRanged.h"
#include "CombatMelee.h"

// Has a gun and a sword: owns both fights and uses one of them, chosen by the distance to the target.
//
//   closer than meleeDistance    - sword
//   farther than rangedDistance  - gun
//   in between                   - what he has in his hand
//
// The NPC needs an NpcHybridAnimator (NpcGuardHybrid).
class CombatHybrid : public AttackCombatBase
{
public:
	CombatHybrid(NpcBase* owner) : AttackCombatBase(owner), ranged(owner), melee(owner) {}

	void Fight(float deltaTime) override;
	void StopFight() override { active->StopFight(); }

	bool AimsAtTarget() override { return active->AimsAtTarget(); }
	bool IsSwinging() override { return active->IsSwinging(); }

	void OnAnimationEvent(const AnimationEvent& event) override { active->OnAnimationEvent(event); }
	void WarnAboutAttack(Entity* from) override { active->WarnAboutAttack(from); }

	// Without the gun he only fights with the sword.
	void DisableRangedWeapon();
	void EnableRangedWeapon() { rangedDisabled = false; }
	bool IsRangedWeaponDisabled() const { return rangedDisabled; }

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

	std::string GetFightText() const override { return active->GetFightText(); }

	float meleeDistance = 4.0f;
	float rangedDistance = 10.0f;

private:
	void SelectWeapon();
	void UseWeapon(AttackCombatBase& weapon);

	CombatRanged ranged;
	CombatMelee melee;
	AttackCombatBase* active = &ranged;

	bool rangedDisabled = false;
};
