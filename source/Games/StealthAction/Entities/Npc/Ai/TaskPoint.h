// TaskPoint.h
#pragma once

#include <Entity.h>
#include <EntityHandle.h>
#include "../../../Ai/NpcTasks/TaskState.h"

class NpcBase;

// A place an NPC does something at (NPC_AI_DESIGN.md 25.12). The NPC keeps the state of the task (TaskState); the point is the shared map state: who
// has it (an exclusive point has one NPC at a time) and what the task does. NpcBase (UpdateTask) is the bridge, the routine skill the brain's side.
class TaskPoint : public Entity
{
public:
    void FromData(EntityData data) override;

    virtual TaskState GetDefaultTaskState();

    // The NPC takes the point: it starts the task, or, when an exclusive point is taken, waits for its turn near it.
    void NpcEntered(NpcBase* npc);
    // The NPC lets the point go; the next one in line may have it.
    void NpcExited(NpcBase* npc);
    // A load put the NPC back at the point with the state it had saved.
    void NpcRestored(NpcBase* npc);

    virtual void NpcUpdate(NpcBase* npc);

    // The NPC's walk to the point's target is over.
    void TargetReached(NpcBase* npc);

    // The body is taken at once (an urgent skill, a hit, off duty): the animation and the lock are off and the task is not being done (stage ""),
    // but the point stays the NPC's: it comes back to it.
    virtual void NpcInterrupted(NpcBase* npc);

    // Another skill wants the body. The point finishes what it must (a seated NPC stands up) and says true once the NPC is free to go; false: the
    // NPC stays with the task and the brain asks again. The NPC is then interrupted.
    virtual bool NpcTryInterrupt(NpcBase* npc);

    virtual void FinishTask(NpcBase* npc);

protected:

    // The task as the point starts it, with the NPC at it and in its state.
    virtual void BeginTask(NpcBase* npc) = 0;
    virtual void OnNpcTargetReached(NpcBase* npc) = 0;

    void MoveNpcTo(NpcBase* npc, vec3 target, float acceptanceRadius);
    void PlayTaskAnimation(NpcBase* npc, std::string animationName, bool loop);
    void StopTaskAnimation(NpcBase* npc);

    // The NPC that has the point (an exclusive point only), null when it is free or its NPC is off duty.
    NpcBase* Occupant();

    bool AllowMultipleNpcs = true;
    bool hidesWeapon = false; // the task puts the NPC's weapon away while it is done (a Wary one does not start it)

    EntityHandle occupant;
    std::string nextTask;

private:

    bool IsFreeFor(NpcBase* npc);
    void WaitForTurn(NpcBase* npc);
    void FaceThePoint(NpcBase* npc);

    bool missingNextLogged = false;
};
