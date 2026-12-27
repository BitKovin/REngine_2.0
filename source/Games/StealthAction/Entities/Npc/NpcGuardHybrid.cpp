#include "NpcGuardHybrid.h"
#include "Combat/CombatHybrid.h"

NpcGuardHybrid::NpcGuardHybrid()
{
	animator = std::make_unique<NpcHybridAnimator>(this);
}

std::shared_ptr<CombatBase> NpcGuardHybrid::CreateCombat()
{
	return make_shared<CombatHybrid>(this);
}

CombatHybrid* NpcGuardHybrid::GetHybridCombat() const
{
	return static_cast<CombatHybrid*>(combat.get());
}

void NpcGuardHybrid::DisableRangedWeapon()
{
	GetHybridCombat()->DisableRangedWeapon();
}

void NpcGuardHybrid::EnableRangedWeapon()
{
	GetHybridCombat()->EnableRangedWeapon();
}

bool NpcGuardHybrid::IsRangedWeaponDisabled() const
{
	return GetHybridCombat()->IsRangedWeaponDisabled();
}

void NpcGuardHybrid::LoadAssets()
{
	NpcBase::LoadAssets();

	meleeWeaponMesh = new StaticMesh(this);
	meleeWeaponMesh->LoadFromFile("GameData/models/pickups/key.obj");
	meleeWeaponMesh->TexturesLocation = "GameData/models/pickups/";
	meleeWeaponMesh->Scale = vec3(1.f/32.f);
	Drawables.push_back(meleeWeaponMesh);
}

void NpcGuardHybrid::UpdateWeaponMesh()
{
	NpcBase::UpdateWeaponMesh();

	meleeWeaponMesh->Position = weaponMesh->Position;
	meleeWeaponMesh->Rotation = weaponMesh->Rotation;

	const bool holdsWeapon = weaponMesh->Visible;
	const bool usesGun = GetHybridAnimator()->targetCombatMode == CombatMode::Ranged;

	weaponMesh->Visible = holdsWeapon && usesGun;
	meleeWeaponMesh->Visible = holdsWeapon && usesGun == false;
}

REGISTER_ENTITY(NpcGuardHybrid, "npc_guard_hybrid")
