#include "CombatHybrid.h"
#include "../NpcBase.h"
#include "../Animators/NpcHybridAnimator.h"

void CombatHybrid::Update(float deltaTime)
{
	if (owner->SeesTarget())
		SelectWeapon();

	active->Update(deltaTime);
}

void CombatHybrid::SelectWeapon()
{
	if (active->IsSwinging()) return; // he finishes the swing first

	const float targetDistance = distance(owner->Position, owner->currentTarget.lastSeenPosition);

	if (rangedDisabled || targetDistance < meleeDistance)
		UseWeapon(melee);
	else if (targetDistance > rangedDistance)
		UseWeapon(ranged);
}

void CombatHybrid::UseWeapon(AttackCombatBase& weapon)
{
	if (active == &weapon) return;

	active->Exit();
	active = &weapon;
	active->Enter();

	static_cast<NpcHybridAnimator*>(owner->animator.get())->targetCombatMode = active == &melee ? CombatMode::Melee : CombatMode::Ranged;
}

void CombatHybrid::DisableRangedWeapon()
{
	rangedDisabled = true;
	UseWeapon(melee);
}

nlohmann::json CombatHybrid::Serialize()
{
	nlohmann::json data = CombatBase::Serialize();

	const bool usesMelee = active == &melee;
	SERIALIZE_FIELD(data, usesMelee);
	SERIALIZE_FIELD(data, rangedDisabled);

	data["ranged"] = ranged.Serialize();
	data["melee"] = melee.Serialize();

	return data;
}

void CombatHybrid::Deserialize(nlohmann::json& data)
{
	CombatBase::Deserialize(data);

	bool usesMelee = false;
	DESERIALIZE_FIELD(data, usesMelee);
	DESERIALIZE_FIELD(data, rangedDisabled);

	if (usesMelee)
		UseWeapon(melee);
	else
		UseWeapon(ranged);

	if (data.contains("ranged")) ranged.Deserialize(data["ranged"]);
	if (data.contains("melee")) melee.Deserialize(data["melee"]);
}
