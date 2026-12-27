#include "NpcJob.h"
#include "../NpcBase.h"

void NpcJob::Update(float deltaTime)
{
	const TaskState& task = owner->taskState;

	if (task.HasToMoveToTarget == false) return;

	if (owner->WalkTo(task.TargetLocation, task.AcceptanceRadius) == false) return;

	if (task.HasToLookAtTarget)
		owner->desiredLookVector = MathHelper::GetForwardVector(task.TargetOrientation);

	owner->Task_TargetReached();
}

std::string NpcJob::GetDebugText() const
{
	return "Job: " + owner->taskState.TaskName + " " + owner->taskState.TaskStage;
}
