#include "AlertedInvestigationBase.h"
#include "../NpcBase.h"

void AlertedInvestigationBase::OnStart()
{
	if (owner->npcType != NpcType::Guard)
	{
		owner->report_to_guard = true;
		owner->FindClosestGuard();

		if (owner->found_guard == false)
		{
			OnNoGuardFound();
		}
	}
}

// This is too dangerous for a civilian: he runs to a guard, who does the investigation instead. Without a guard he runs away.
void AlertedInvestigationBase::Walk(float deltaTime)
{
	if (owner->report_to_guard == false)
	{
		InvestigationBase::Walk(deltaTime);
		return;
	}

	owner->FindClosestGuard();

	if (NpcBase* guard = owner->GetClosestGuard())
	{
		reachedGuard = owner->WalkTo(guard->Position, 2.0f);
		return;
	}

	OnNoGuardFound();

	if (IsFinished()) return;

	owner->FindFleeTarget(target, 60.0f);
	WalkAndWait(owner->flee_target, 1.0f, deltaTime);
}

// The guard takes over the investigation, for the civilian it is over.
void AlertedInvestigationBase::LateUpdate()
{
	if (reachedGuard == false || IsFinished()) return;

	reachedGuard = false;

	if (NpcBase* guard = owner->GetClosestGuard())
	{
		guard->TryStartInvestigation(reason, target, owner->Id, true);
		Finish();
	}
}
