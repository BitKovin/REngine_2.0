#include "Arresting.h"
#include "../NpcBase.h"

// Stays close to the target. When he loses it he goes where he saw it last and gives up.
void Arresting::Update(float deltaTime)
{
	if (owner->SeesTarget())
	{
		if (owner->currentTarget.threat == TargetThreat::Arrest)
			UpdateWarning(deltaTime);
		else
			TellToLeave();
	}

	const bool arrived = owner->WalkTo(owner->currentTarget.lastSeenPosition, 1.0f);

	if (owner->KnowsTargetLocation())
	{
		unseenTime = 0.0f;
		return;
	}

	if (arrived == false) return;

	unseenTime += deltaTime;

	if (unseenTime >= 1.0f)
		owner->StopTargetFollow();
}

// The warning before he starts to attack. It only runs while he is close to the target.
void Arresting::UpdateWarning(float deltaTime)
{
	TargetInfo& target = owner->GetKnownTarget(owner->currentTarget.id);

	if (distance2(target.lastSeenPosition, owner->Position) < 15)
		target.warningTime -= 0.5f * deltaTime;

	if (target.warningTime < 0.0f)
	{
		target.threat = TargetThreat::Attack;
		owner->PlayPhrace("arrest_final");
	}
}

// A trespasser is only told to leave: he is not attacked for that alone.
void Arresting::TellToLeave()
{
	if (owner->currentInvestigation && owner->currentInvestigation->reason == InvestigationReason::Trespasser)
		owner->currentInvestigation = nullptr; // found him

	if (leavePhraseDelay.Wait()) return;

	owner->PlayPhrace(owner->vo_leave_area);
	leavePhraseDelay.AddDelay(10.0f);
}

std::string Arresting::GetDebugText() const
{
	const bool warns = owner->currentTarget.threat == TargetThreat::Arrest;

	return std::string(warns ? "Arresting: warns" : "Arresting: follows a trespasser") + ", unseen for " + std::to_string(unseenTime);
}
