#include "AttackCombatBase.h"
#include "../NpcBase.h"

void AttackCombatBase::Enter()
{
	CombatBase::Enter();
	StopFight();
}

void AttackCombatBase::Update(float deltaTime)
{
	if (owner->SeesTarget())
	{
		unseenTime = 0.0f;
		owner->currentInvestigation = nullptr; // the fight is more important, he does not come back to it

		Fight(deltaTime);
	}
	else
	{
		StopFight();
		LookForTarget(deltaTime);
	}
}

// He goes where he saw the target last, waits there and then starts to search.
void AttackCombatBase::LookForTarget(float deltaTime)
{
	const bool arrived = owner->WalkTo(owner->currentTarget.lastSeenPosition, 1.0f);

	if (owner->KnowsTargetLocation())
	{
		unseenTime = 0.0f;
		return;
	}

	if (arrived == false) return;

	unseenTime += deltaTime;

	if (unseenTime >= 5.0f)
		owner->TargetLost();
}

bool AttackCombatBase::AimsAtTarget()
{
	return owner->IsInCombat() && owner->SeesTarget() && IsTargetInAttackRange();
}

bool AttackCombatBase::IsTargetInAttackRange() const
{
	return distance(owner->currentTarget.lastSeenPosition, owner->Position) < attackRange;
}

void AttackCombatBase::WalkToAttackPosition()
{
	if (IsTargetInAttackRange())
		owner->WalkTo(attackPosition, 1.0f);
	else
		owner->WalkTo(owner->currentTarget.lastSeenPosition, 3.0f);
}

std::string AttackCombatBase::GetDebugText() const
{
	return "Combat: " + GetFightText() + ", unseen for " + std::to_string(unseenTime);
}

nlohmann::json AttackCombatBase::Serialize()
{
	nlohmann::json data = CombatBase::Serialize();
	SERIALIZE_FIELD(data, attackPosition);
	SERIALIZE_FIELD(data, attackPositionUpdateDelay);
	SERIALIZE_FIELD(data, attackDelay);
	return data;
}

void AttackCombatBase::Deserialize(nlohmann::json& data)
{
	CombatBase::Deserialize(data);
	DESERIALIZE_FIELD(data, attackPosition);
	DESERIALIZE_FIELD(data, attackPositionUpdateDelay);
	DESERIALIZE_FIELD(data, attackDelay);
}
