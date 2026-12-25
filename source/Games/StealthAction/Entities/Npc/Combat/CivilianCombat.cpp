#include "CivilianCombat.h"
#include "../NpcBase.h"

void CivilianCombat::Enter()
{
	CombatBase::Enter();
	guardTold = false;
}

void CivilianCombat::Update(float deltaTime)
{
	if (owner->IsInCombat() && owner->SeesTarget())
	{
		owner->currentInvestigation = nullptr; // this is more important, he does not come back to it
		owner->report_to_guard = false;
	}

	if (RunToGuard())
	{
		unseenTime = 0.0f;
		return;
	}

	owner->FindFleeTarget(owner->currentTarget.lastSeenPosition, 20.0f);
	owner->WalkTo(owner->flee_target, 1.0f);

	if (owner->KnowsTargetLocation())
	{
		unseenTime = 0.0f;
		return;
	}

	unseenTime += deltaTime;

	if (unseenTime >= 5.0f)
		owner->StopTargetFollow();
}

bool CivilianCombat::RunToGuard()
{
	if (guardTold) return false;

	NpcBase* guard = owner->GetClosestGuard();

	// The guard hears of the target as soon as he is near enough (NpcBase::ShareTargetKnowlage).
	if (guard && guard->IsDealingWith(owner->currentTarget.id))
	{
		guardTold = true;
		return false;
	}

	owner->FindClosestGuard();
	guard = owner->GetClosestGuard();

	if (guard == nullptr) return false;

	if (owner->WalkTo(guard->Position, 2.0f))
		guardTold = true;

	return true;
}

nlohmann::json CivilianCombat::Serialize()
{
	nlohmann::json data = CombatBase::Serialize();
	SERIALIZE_FIELD(data, guardTold);
	return data;
}

void CivilianCombat::Deserialize(nlohmann::json& data)
{
	CombatBase::Deserialize(data);
	DESERIALIZE_FIELD(data, guardTold);
}

std::string CivilianCombat::GetDebugText() const
{
	return std::string(guardTold ? "Combat: a guard knows" : "Combat: no guard knows yet") + ", unseen for " + std::to_string(unseenTime);
}
