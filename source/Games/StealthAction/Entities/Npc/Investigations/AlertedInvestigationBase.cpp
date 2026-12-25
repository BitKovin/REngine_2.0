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
		if (owner->WalkTo(guard->Position, 2.0f))
			ReachedTarget();

		return;
	}

	OnNoGuardFound();

	if (IsFinished()) return;

	owner->FindFleeTarget(target, 60.0f);
	WalkAndWait(owner->flee_target, 1.0f, deltaTime);
}

void AlertedInvestigationBase::Finish()
{
	if (owner->npcType != NpcType::Guard && owner->found_guard)
	{
		auto guardRef = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(owner->closestGuard));

		if (owner->currentInvestigation != nullptr)
		{
			if (guardRef)
			{
				guardRef->TryStartInvestigation(
					owner->currentInvestigation->reason,
					owner->currentInvestigation->target,
					owner->Id, true);

				owner->report_to_guard = false;
			}
		}
		else
		{
			owner->ShareTargetKnowlageWith(guardRef);
		}
	}

	InvestigationBase::Finish();
}
