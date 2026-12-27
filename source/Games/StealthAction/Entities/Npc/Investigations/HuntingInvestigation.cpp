#include "HuntingInvestigation.h"
#include "../NpcBase.h"
#include "../Combat/NpcCombatCoordinator.h"

void HuntingInvestigation::OnStart()
{
	owner->PlayPhrace("target_lost");
}

void HuntingInvestigation::Update(float deltaTime)
{
	if (order.isOver)
	{
		Finish();
		return;
	}

	search = lookAround.Search(*owner, order.search, deltaTime);
}

void HuntingInvestigation::LateUpdate()
{
	if (IsFinished() || owner->IsDealingWithTarget()) return;

	const TargetInfo& hunted = owner->GetKnownTarget(causer);

	HuntReport report;
	report.npcId = owner->Id;
	report.fraction = owner->GetFractionTag();
	report.targetId = causer;

	report.lastSeenPosition = hunted.lastSeenPosition;
	report.lastSeenVelocity = hunted.lastSeenVelocity;
	report.lastSeenTime = hunted.lastSeenTime;

	report.search = search;

	order = NpcCombatCoordinator::Get()->Report(report);

	if (order.foundBy.empty() == false)
		JoinFight(order.foundBy);
}

// Somebody he hunts with has found the target and calls him.
void HuntingInvestigation::JoinFight(const std::string& finderId)
{
	const NpcBase* finder = dynamic_cast<const NpcBase*>(Level::Current->FindEntityWithId(finderId));

	if (finder && distance(finder->Position, owner->Position) < 25.0f)
		owner->LearnFrom(*finder);
}
