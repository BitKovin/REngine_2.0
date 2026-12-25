#pragma once

#include "NpcGuardMelee.h"
#include "Animators/NpcHybridAnimator.h"

// A guard with a gun and a sword. How he fights, and when he changes the weapon, is in CombatHybrid.
//
// Here are the two weapon meshes: weaponMesh (inherited from NpcBase) is the gun, meleeWeaponMesh the sword. Only the one
// he uses is visible.
class NpcGuardHybrid : public NpcGuardMelee
{
public:

	NpcGuardHybrid();

	std::shared_ptr<CombatBase> CreateCombat() override;

	// Disarmed: he only fights with the sword until he gets the gun back.
	void DisableRangedWeapon();
	void EnableRangedWeapon();
	bool IsRangedWeaponDisabled() const;

	void UpdateWeaponMesh() override;

protected:

	StaticMesh* meleeWeaponMesh = nullptr;

	void LoadAssets() override;

	class CombatHybrid* GetHybridCombat() const;

	NpcHybridAnimator* GetHybridAnimator() const
	{
		return static_cast<NpcHybridAnimator*>(animator.get());
	}
};
