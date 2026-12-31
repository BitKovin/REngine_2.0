#pragma once

#include "CombatRanged.h"
#include "CombatMelee.h"

// Has a gun and a sword: owns both fights and uses one of them, chosen by the distance to the target.
//
//   closer than meleeDistance    - sword
//   farther than rangedDistance  - gun
//   in between                   - what he has in his hand
class CombatHybrid : public CombatBase
{
public:
	CombatHybrid(NpcBase* owner) : CombatBase(owner), ranged(owner), melee(owner) {}

	void Enter() override { active->Enter(); }
	void Update(float deltaTime) override;
	void LateUpdate() override { active->LateUpdate(); }
	void StopFight() override { active->StopFight(); }

	bool FacesTarget() override { return active->FacesTarget(); }
	float GetSlowSpeed() override { return active->GetSlowSpeed(); }

	bool UsesSword() const override { return active->UsesSword(); }
	bool AimsAtTarget() override { return active->AimsAtTarget(); }
	bool IsBlocking() const override { return active->IsBlocking(); }
	bool IsSwinging() override { return active->IsSwinging(); }
	bool IsDucking() override { return active->IsDucking(); }

	void OnAnimationEvent(const AnimNotify& event) override { active->OnAnimationEvent(event); }
	void OnHurt() override { active->OnHurt(); }
	bool BlocksHit(float damage, Entity* attacker) override { return active->BlocksHit(damage, attacker); }

	// Without the gun he only fights with the sword.
	void DisableRangedWeapon();
	void EnableRangedWeapon() { rangedDisabled = false; }
	bool IsRangedWeaponDisabled() const { return rangedDisabled; }

	std::string GetDebugText() const override { return active->GetDebugText(); }

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

	float meleeDistance = 4.0f;
	float rangedDistance = 6.0f;

private:
	void SelectWeapon();
	void UseWeapon(AttackCombatBase& weapon);

	CombatRanged ranged;
	CombatMelee melee;
	AttackCombatBase* active = &ranged;

	bool rangedDisabled = false;
};
