#include "WeaponBase.h"

#include "../Player.hpp"
#include "../../Npc/NpcBase.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <AiPerception/Observer.h>

bool Weapon::CanAttack()
{
	// Not while the kick has the weapons hidden: a shot from an invisible weapon would read as a bug.
	return owner->RunProgress < 0.01f && owner->dead == false && !owner->kick.HidesWeapons();
}

void Weapon::LoadAssets()
{

	SkeletalMesh* skm = new SkeletalMesh(this);

	skm->LoadFromFile(thirdPersonModelPath);
	skm->PreloadAssets();
	delete skm;


}

bool Weapon::IsOwnerLaunched() const
{
	return owner != nullptr && owner->launch.IsLaunched();
}

bool WeaponOffhand::IsSuppressedByMainWeapon() const
{
	return owner != nullptr && owner->currentWeapon != nullptr && owner->currentWeapon->SupressOffhandWeapon();
}

void WeaponOffhand::NotifyNpcs(float radius) const
{
	Player* player = Player::Instance;

	AiPerceptionSystem::EmitSoundAt(player->Position, radius, (int)InvestigationReason::WeaponFire, player->Id);

	for (auto observer : AiPerceptionSystem::GetObserversInRadius(player->Position, radius))
	{
		NpcBase* npc = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(observer->owner));
		if (npc)
			npc->TryStartInvestigation(InvestigationReason::Noise, player->Position, player->Id);
	}
}
