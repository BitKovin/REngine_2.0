#include "TaskPhasedAction.h"
#include "../NpcBase.h"

void TaskPhasedAction::FromData(EntityData data)
{
    TaskPoint::FromData(data); // Loads "target" as nextTask
    acceptanceRadius = data.GetPropertyFloat("acceptanceRadius", acceptanceRadius);

    AllowMultipleNpcs = false;
    hidesWeapon = true;

}

void TaskPhasedAction::BeginTask(NpcBase* npc)
{
    MoveNpcTo(npc, Position, acceptanceRadius);
    auto& s = npc->GetTaskStateRef();
    s.TaskStage = "moving";
    s.AllowWeapon = true;
    s.HasToLookAtTarget = true;
    s.TargetOrientation = Rotation;
}

void TaskPhasedAction::OnNpcTargetReached(NpcBase* npc)
{
    auto& s = npc->GetTaskStateRef();
    s.AllowWeapon = false;

    s.StartPosition = npc->Position;

    if (!enterAnim.empty())
    {
        PlayTaskAnimation(npc, enterAnim, false);
        s.TaskStage = "entering";
        s.Timer1 = enterDur;
        s.CanBeCanceled = false;
        s.DoingJob = true;
    }
    else
    {
        StartLoop(npc);
    }
}

void TaskPhasedAction::NpcUpdate(NpcBase* npc)
{
    TaskPoint::NpcUpdate(npc);
    auto& s = npc->GetTaskStateRef();

    UpdatePositionBlend(npc);

    if (s.TaskStage == "entering")
    {
        s.Timer1 -= Time::DeltaTimeF;
        if (s.Timer1 <= 0.0f)
        {
            StopTaskAnimation(npc);
            StartLoop(npc);
        }
    }
    else if (s.TaskStage == "loop")
    {
        if (loopDur == 0.0f) return;
        s.Timer1 += Time::DeltaTimeF;
        if (s.Timer1 >= loopDur) StartExit(npc, false);
    }
    else if (s.TaskStage == "exiting" || s.TaskStage == "leaving")
    {
        s.Timer1 -= Time::DeltaTimeF;
        if (s.Timer1 <= 0.0f)
        {
            const bool leaving = s.TaskStage == "leaving";

            StopTaskAnimation(npc);
            s.CanBeCanceled = true;

            if (leaving)
                NpcInterrupted(npc);
            else
                FinishTask(npc);
        }
    }
}

// A seated NPC stands up first (the stand-up exit is the one of the end of the task); one that is still sitting down gets up when it is down. The
// NPC is free when it is up.
bool TaskPhasedAction::NpcTryInterrupt(NpcBase* npc)
{
    auto& s = npc->GetTaskStateRef();

    if (s.TaskStage == "loop")
        StartExit(npc, true);

    if (s.CanBeCanceled == false)
        return false;

    NpcInterrupted(npc);
    return true;
}

void TaskPhasedAction::UpdatePositionBlend(NpcBase* npc)
{

    float blend = 0;
    
    TaskState& s = npc->GetTaskStateRef();

    if (s.TaskStage == "exiting" || s.TaskStage == "leaving")
    {
        blend = npc->GetTaskStateRef().Timer1 / blendDur;
    }
    else if(s.TaskStage == "entering")
    {
        blend = (enterDur - npc->GetTaskStateRef().Timer1) / blendDur;
    }
    else if (s.TaskStage == "loop")
    {
        blend = 1;
    }
    else
    {
        return;
    }

    blend = glm::clamp(blend, 0.0f, 1.0f);

    s.HasToLockPosition = blend > 0.01f;


    s.LockPosition = glm::mix(s.StartPosition, Position + vec3(0, npc->Height/2.0f, 0), blend);


}

void TaskPhasedAction::StartLoop(NpcBase* npc)
{
    PlayTaskAnimation(npc, loopAnim, true);
    auto& s = npc->GetTaskStateRef();
    s.TaskStage = "loop";
    s.Timer1 = 0.0f;
    s.CanBeCanceled = false;
    s.DoingJob = true;
}

void TaskPhasedAction::StartExit(NpcBase* npc, bool leaving)
{
    StopTaskAnimation(npc);
    PlayTaskAnimation(npc, exitAnim, false);
    auto& s = npc->GetTaskStateRef();
    s.TaskStage = leaving ? "leaving" : "exiting";
    s.Timer1 = exitDur;
    s.CanBeCanceled = false;
    s.DoingJob = true;
}
