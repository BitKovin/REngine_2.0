#include "Arresting.h"
#include "../NpcBase.h"

// Stays close to the target. When he loses it he goes where he saw it last, and hunts it when it is not there.
void Arresting::Update(float deltaTime)
{
	if (owner->SeesTarget())
	{
		if (owner->currentTarget.threat == TargetThreat::Arrest)
			UpdateWarning(deltaTime);
		else
			TellToLeave();
	}

	if (owner->KnowsTargetLocation())
	{
		owner->WalkTo(owner->currentTarget.lastSeenPosition, 1.0f);
		lookAround.Stop();
		unseenTime = 0.0f;
		return;
	}

	SearchTarget(deltaTime);
}

void Arresting::SearchTarget(float deltaTime)
{
	const TargetInfo& target = owner->currentTarget;

	const bool hasLookedAround = lookAround.GoAndLook(*owner, target.lastSeenPosition, deltaTime);

	unseenTime += deltaTime;

	if (hasLookedAround == false) return;

	// A trespasser may be on his way out, so he waits a little.
	if (target.threat == TargetThreat::None && Time::GameTime - target.lastSeenTime < 12.0)
	{
		lookAround.Stop(); // and looks around again
		return;
	}

	TargetInfo& known = owner->GetKnownTarget(target.id);
	known.threat = std::max(known.threat, TargetThreat::Arrest);

	owner->TargetLost();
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
	// Found him.
	owner->StopInvestigation(InvestigationReason::Trespasser);
	owner->StopInvestigation(InvestigationReason::Suspicious);

	if (leavePhraseDelay.Wait()) return;

	owner->PlayPhrace(owner->vo_leave_area);
	leavePhraseDelay.AddDelay(10.0f);
}

std::string Arresting::GetDebugText() const
{
	const bool warns = owner->currentTarget.threat == TargetThreat::Arrest;

	return std::string(warns ? "Arresting: warns" : "Arresting: follows a trespasser") + ", unseen for " + std::to_string(unseenTime);
}
