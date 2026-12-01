#include "SkillRoutine.h"

#include "../NpcBase.h"

#include <algorithm>

namespace
{
	// A takeover that does not wait for the task (GameData/ai/tasks.json): these skills, combat at close range, and anything while being shot at.
	bool Urgent(const NpcContext& context, const NpcSkill& next)
	{
		const NpcTaskTuning& tuning = NpcTaskTuning::Get();
		const std::string id = next.Id();

		if (std::find(tuning.urgentSkills.begin(), tuning.urgentSkills.end(), id) != tuning.urgentSkills.end())
			return true;

		if (context.mind.ShotAtWithin(context.now, tuning.underFireWindow))
			return true;

		if (std::find(tuning.closeSkills.begin(), tuning.closeSkills.end(), id) != tuning.closeSkills.end())
		{
			const NpcConcern* concern = context.mind.TopConcern();
			return concern != nullptr && glm::distance(context.npc.Position, context.mind.ConcernPosition(*concern)) <= tuning.closeDistance;
		}

		return false;
	}
}

void RoutineSkill::Start(NpcContext& context)
{
	context.npc.DoingTask = true;
	yielding = false;
}

void RoutineSkill::Stop(NpcContext& context)
{
	context.npc.DoingTask = false;
	context.npc.taskWrapUp = false;
	yielding = false;
}

// Urgent: the body is the new skill's now (Stop cuts the task). Otherwise the task is asked to finish (the main thread does it) and the new skill
// waits until the NPC is free.
bool RoutineSkill::Yields(NpcContext& context, const NpcSkill* next)
{
	yielding = next != nullptr;

	if (next == nullptr || Urgent(context, *next))
		return true;

	return context.npc.GetTaskStateRef().CanBeCanceled;
}

void RoutineSkill::Update(NpcContext& context)
{
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	npc.DoingTask = true;

	const TaskState& task = npc.taskState;

	// An armed NPC that is wary has its weapon in hand: a task that puts it away is not started, and one that is under way is finished.
	const bool weaponUp = context.profile.armed && context.mind.alert >= NpcAlert::Wary;

	if (weaponUp)
		intent.weapon = NpcWeaponState::Held;

	npc.taskWrapUp = yielding || (weaponUp && task.AllowWeapon == false);

	if (task.HasToMoveToTarget)
	{
		// It keeps away from where the trouble was for a while (14.2): it waits where it is until the way is open again.
		if (context.mind.Avoids(task.TargetLocation, context.now))
		{
			intent.hasGaze = true;
			intent.gazePoint = context.mind.AvoidPlace();
			return;
		}

		intent.move = true;
		intent.destination = task.TargetLocation;
		intent.acceptRadius = task.AcceptanceRadius;
		intent.gait = NpcGait::Walk;

		if (context.body.Arrived() && (weaponUp && task.HidesWeapon) == false)
			npc.Task_TargetReached();

		return;
	}

	if (task.HasToLookAtTarget)
	{
		intent.facing = BodyFacing::Point;
		intent.facingPoint = npc.Position + MathHelper::GetForwardVector(task.TargetOrientation) * 3.0f;
	}
}
