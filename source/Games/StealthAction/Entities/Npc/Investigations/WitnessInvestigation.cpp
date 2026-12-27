#include "WitnessInvestigation.h"
#include "../NpcBase.h"

void WitnessInvestigation::Update(float deltaTime)
{
	if (owner->KnowsMoreThanGuard(causer) == false)
	{
		Finish(); // the guard has seen him since, or somebody else was faster
		return;
	}

	AlertedInvestigationBase::Update(deltaTime);
}

void WitnessInvestigation::TellGuard(NpcBase& guard)
{
	TargetInfo& known = guard.GetKnownTarget(causer);

	known.LearnFrom(owner->GetKnownTarget(causer), true);

	if (guard.IsDealingWith(known) == false && guard.IsHunting(causer) == false) // it was too long ago to fight him at once
		guard.TryStartInvestigation(InvestigationReason::Hunting, known.lastSeenPosition, causer);
}
