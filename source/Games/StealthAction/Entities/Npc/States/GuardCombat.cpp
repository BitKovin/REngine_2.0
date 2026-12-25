#include "GuardCombat.h"
#include "../NpcBase.h"

void GuardCombat::Update(float deltaTime)
{
	if (owner->target_attack)
		UpdateAttack(deltaTime);
	else
		UpdateFollow(deltaTime);
}

// When he loses the target he goes where he saw it last, waits there and then starts to search.
void GuardCombat::UpdateAttack(float deltaTime)
{
	if (owner->target_sees)
	{
		unseenTime = 0.0f;

		if (owner->target_attackInRange)
			owner->WalkTo(owner->attackPosition, 1.0f);
		else
			owner->WalkTo(owner->target_lastSeenPosition, 3.0f);

		return;
	}

	const bool arrived = owner->WalkTo(owner->target_lastSeenPosition, 1.0f);

	if (owner->KnowsTargetLocation())
	{
		unseenTime = 0.0f;
		return;
	}

	if (arrived == false) return;

	unseenTime += deltaTime;

	if (unseenTime >= 5.0f)
		owner->TargetLost();
}

// Stays close to the target. When he loses it he goes where he saw it last and gives up.
void GuardCombat::UpdateFollow(float deltaTime)
{
	const bool arrived = owner->WalkTo(owner->target_lastSeenPosition, 1.0f);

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

std::string GuardCombat::GetDebugText() const
{
	return std::string(owner->target_attack ? "Combat: attacks" : "Combat: follows") + ", unseen for " + std::to_string(unseenTime);
}
