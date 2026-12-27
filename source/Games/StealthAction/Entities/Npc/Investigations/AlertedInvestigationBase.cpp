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

void AlertedInvestigationBase::Enter()
{
	waitedAtTarget = 0.0f; // he was interrupted: he starts from the beginning
	guardListens = false;

	if (owner->panic->IsActive())
		orientTimer = 0.0f; // he goes to a guard now, he does not look there first

	InvestigationBase::Enter();
}

void AlertedInvestigationBase::Walk(float deltaTime)
{
	if (owner->report_to_guard)
		WalkToGuard(deltaTime);
	else
		InvestigationBase::Walk(deltaTime);
}

void AlertedInvestigationBase::WalkToGuard(float deltaTime)
{
	owner->FindClosestGuard();

	const NpcBase* guard = owner->GetClosestGuard();

	if (guard == nullptr)
	{
		OnNoGuardFound();

		if (IsFinished() == false)
			Finish();

		return;
	}

	if (owner->CantGetCloser() && distance(owner->Position, guard->Position) > 4.0f)
	{
		Finish(); // there is no way to him
		return;
	}

	if (waitedAtTarget > 0.0f)
		owner->LookTowards(guard->Position - owner->Position);

	DelayAfterReach = 2.0f; // telling him takes that long
	WalkAndWait(guard->Position, 2.0f, deltaTime);
}

void AlertedInvestigationBase::ReachedTarget()
{
	if (owner->report_to_guard)
		hasFinishedTelling = true;
	else
		InvestigationBase::ReachedTarget();
}

void AlertedInvestigationBase::LateUpdate()
{
	if (IsFinished()) return;

	const bool isTelling = owner->report_to_guard && waitedAtTarget > 0.0f;

	if (isTelling == false && hasFinishedTelling == false) return;

	NpcBase* guard = owner->GetClosestGuard();

	if (guard == nullptr) return;

	if (guardListens == false)
	{
		guard->TryStartInvestigation(InvestigationReason::LookAt, owner->Position, owner->Id, true); // not when he does something more important
		guardListens = true;
	}

	if (hasFinishedTelling)
	{
		TellGuard(*guard);
		Finish();
	}
}

void AlertedInvestigationBase::TellGuard(NpcBase& guard)
{
	guard.TryStartInvestigation(reason, target, owner->Id, true);
}
