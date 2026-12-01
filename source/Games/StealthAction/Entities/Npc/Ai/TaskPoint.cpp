// TaskPoint.cpp
#include "TaskPoint.h"
#include "../NpcBase.h"
#include "../Brain/NpcData.h"

#include <Logger.hpp>

void TaskPoint::FromData(EntityData data)
{
    Entity::FromData(data);
    Rotation.y = data.GetPropertyFloat("angle") + 90;
    nextTask = data.GetPropertyString("target");
}

TaskState TaskPoint::GetDefaultTaskState()
{
    TaskState state;
    state.TaskName = Name;
    state.HidesWeapon = hidesWeapon;
    return state;
}

NpcBase* TaskPoint::Occupant()
{
    NpcBase* holder = dynamic_cast<NpcBase*>(occupant.Resolve());
    return holder != nullptr && holder->CanAct() ? holder : nullptr;
}

bool TaskPoint::IsFreeFor(NpcBase* npc)
{
    if (AllowMultipleNpcs) return true;

    NpcBase* holder = Occupant();
    return holder == nullptr || holder == npc;
}

void TaskPoint::NpcEntered(NpcBase* npc)
{
    if (IsFreeFor(npc) == false)
    {
        WaitForTurn(npc);
        return;
    }

    npc->taskState = GetDefaultTaskState();

    if (AllowMultipleNpcs == false)
        occupant = EntityHandle::FromEntity(npc);

    BeginTask(npc);
}

void TaskPoint::NpcExited(NpcBase* npc)
{
    if (occupant == EntityHandle::FromEntity(npc))
        occupant.Clear();
}

void TaskPoint::NpcRestored(NpcBase* npc)
{
    const std::string& stage = npc->GetTaskStateRef().TaskStage;

    // Waiting for its turn, or done: it holds nothing.
    if (stage == TaskState::WaitingForTurn || stage == "done") return;

    if (IsFreeFor(npc) == false)
    {
        WaitForTurn(npc);
        return;
    }

    if (AllowMultipleNpcs == false)
        occupant = EntityHandle::FromEntity(npc);
}

// An exclusive point that is taken: the NPC walks to a place near it and waits there, facing it. When the point is free it is the NPC's; after the
// queue time it gives the point up and goes on to the point's target.
void TaskPoint::WaitForTurn(NpcBase* npc)
{
    const NpcTaskTuning& tuning = NpcTaskTuning::Get();

    npc->taskState = GetDefaultTaskState();
    npc->GetTaskStateRef().TaskStage = TaskState::WaitingForTurn;

    const vec3 away = MathHelper::XZ(npc->Position - Position);
    const float distance = glm::length(away);

    if (distance > tuning.queueDistance + tuning.queueRadius)
        MoveNpcTo(npc, Position + glm::normalize(away) * tuning.queueDistance, tuning.queueRadius);
    else
        FaceThePoint(npc);
}

void TaskPoint::FaceThePoint(NpcBase* npc)
{
    const vec3 toPoint = MathHelper::XZ(Position - npc->Position);

    if (glm::length(toPoint) < 0.05f) return;

    TaskState& s = npc->GetTaskStateRef();
    s.HasToLookAtTarget = true;
    s.TargetOrientation = MathHelper::FindLookAtRotation(vec3(0.0f), toPoint);
}

void TaskPoint::NpcUpdate(NpcBase* npc)
{
    TaskState& s = npc->GetTaskStateRef();

    if (s.TaskStage != TaskState::WaitingForTurn) return;

    if (IsFreeFor(npc))
    {
        NpcEntered(npc);
        return;
    }

    s.Timer1 += Time::DeltaTimeF;

    if (s.Timer1 >= NpcTaskTuning::Get().queueTimeout)
        FinishTask(npc);
}

void TaskPoint::TargetReached(NpcBase* npc)
{
    if (npc->GetTaskStateRef().TaskStage == TaskState::WaitingForTurn)
        FaceThePoint(npc);
    else
        OnNpcTargetReached(npc);
}

void TaskPoint::NpcInterrupted(NpcBase* npc)
{
    npc->animator->StopTaskAnimation();

    TaskState& s = npc->GetTaskStateRef();
    s.HasToLockPosition = false;
    s.HasToMoveToTarget = false;
    s.DoingJob = false;
    s.CanBeCanceled = true;
    s.AllowWeapon = true;
    s.TaskStage = "";
}

bool TaskPoint::NpcTryInterrupt(NpcBase* npc)
{
    NpcInterrupted(npc);
    return true;
}

void TaskPoint::MoveNpcTo(NpcBase* npc, vec3 target, float radius)
{
    auto& s = npc->GetTaskStateRef();

    if (s.HasToMoveToTarget == false)
    {
        npc->PrepareToStartMovement();
    }

    s.TargetLocation = target;
    s.HasToMoveToTarget = true;
    s.AcceptanceRadius = radius;
}

void TaskPoint::PlayTaskAnimation(NpcBase* npc, std::string anim, bool loop)
{
    npc->animator->PlayTaskAnimation(anim, loop);
}

void TaskPoint::StopTaskAnimation(NpcBase* npc)
{
    npc->animator->StopTaskAnimation();
}

// The task is over: on to the point's target, or, with none (or one that is this very point or does not exist), done.
void TaskPoint::FinishTask(NpcBase* npc)
{
    if (nextTask.empty() == false)
    {
        if (nextTask != Name && Level::Current->FindEntityWithName(nextTask) != nullptr)
        {
            npc->StartTask(nextTask);
            return;
        }

        if (missingNextLogged == false)
        {
            missingNextLogged = true;
            Logger::Warning("task point '%s': its target '%s' is itself or does not exist, the chain ends here", Name.c_str(), nextTask.c_str());
        }
    }

    auto& s = npc->GetTaskStateRef();
    s.DoingJob = false;
    s.CanBeCanceled = true;
    s.TaskStage = "done";
    NpcExited(npc);
}
