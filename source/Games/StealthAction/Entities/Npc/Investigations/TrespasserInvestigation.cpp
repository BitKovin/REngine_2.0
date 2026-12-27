#include "TrespasserInvestigation.h"
#include "../NpcBase.h"

void TrespasserInvestigation::OnStart()
{
	// Not the OnStart of the base class: a civilian does not go to a guard at once.
	if (owner->npcType != NpcType::Guard)
		owner->PlayPhrace(owner->vo_leave_area);
}

void TrespasserInvestigation::Update(float deltaTime)
{
	if (owner->npcType == NpcType::Guard)
	{
		AlertedInvestigationBase::Update(deltaTime);
		return;
	}

	owner->FindClosestGuard();

	const TargetInfo& trespasser = owner->GetKnownTarget(causer);
	const NpcBase* guard = owner->GetClosestGuard();

	const bool heLeft = trespasser.isActivelyTrespassing == false;
	const bool guardFollowsHim = guard && guard->IsDealingWith(causer);

	if (heLeft || guardFollowsHim)
	{
		Finish();
		return;
	}

	if (owner->report_to_guard)
		AlertedInvestigationBase::Update(deltaTime);
	else
		WaitForHimToLeave(trespasser.lastSeenPosition, deltaTime);
}

void TrespasserInvestigation::WaitForHimToLeave(vec3 trespasserPosition, float deltaTime)
{
	target = trespasserPosition; // the guard will go there

	if (orientTimer > 0.0f)
		Orient(deltaTime);
	else
		owner->desiredLookVector = MathHelper::XZ(target - owner->Position);

	timeToLeave -= deltaTime;

	if (timeToLeave <= 0.0f)
		owner->report_to_guard = true;
}

void TrespasserInvestigation::OnNoGuardFound()
{
	Finish(); // nobody to tell, he goes back to his job
}

nlohmann::json TrespasserInvestigation::Serialize()
{
	nlohmann::json data = AlertedInvestigationBase::Serialize();
	SERIALIZE_FIELD(data, timeToLeave);
	return data;
}

void TrespasserInvestigation::Deserialize(nlohmann::json& data)
{
	AlertedInvestigationBase::Deserialize(data);
	DESERIALIZE_FIELD(data, timeToLeave);
}
