#include "CombatHybrid.h"
#include "../NpcBase.h"
#include "../Animators/NpcHybridAnimator.h"

void CombatHybrid::Fight(float deltaTime)
{
	SelectWeapon();
	active->Fight(deltaTime);
}

void CombatHybrid::SelectWeapon()
{
	if (active->IsSwinging()) return; // he finishes the swing first

	Entity* target = owner->GetTarget();
	if (target == nullptr) return;

	const float targetDistance = distance(owner->Position, target->Position);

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
	nlohmann::json data = AttackCombatBase::Serialize();

	const bool usesMelee = active == &melee;
	SERIALIZE_FIELD(data, usesMelee);
	SERIALIZE_FIELD(data, rangedDisabled);

	data["ranged"] = ranged.Serialize();
	data["melee"] = melee.Serialize();

	return data;
}

void CombatHybrid::Deserialize(nlohmann::json& data)
{
	AttackCombatBase::Deserialize(data);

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
