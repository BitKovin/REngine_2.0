#include "SuspiciousInvestigation.h"
#include "../NpcBase.h"

void SuspiciousInvestigation::OnStart()
{
	owner->PlayPhrace(owner->vo_suspicious);
}

void SuspiciousInvestigation::Update(float deltaTime)
{
	const TargetInfo& suspect = owner->GetKnownTarget(causer);

	const bool isHarmless = suspect.isFocused == false && suspect.lastMinCrime == Crime::None && suspect.threat == TargetThreat::None;

	if (suspect.sees && isHarmless)
	{
		Finish(); // there he is, and he does nothing wrong
		return;
	}

	if (suspect.sees)
		target = suspect.lastSeenPosition;

	InvestigationBase::Update(deltaTime);
}

void SuspiciousInvestigation::Walk(float deltaTime)
{
	if (owner->GetKnownTarget(causer).sees)
	{
		// He walks up to him and watches him.
		owner->WalkTo(target, 2.0f);
		owner->desiredLookVector = MathHelper::XZ(target - owner->Position);
		lookAround.Stop();
		return;
	}

	if (lookAround.GoAndLook(*owner, target, deltaTime))
		Finish();
}
