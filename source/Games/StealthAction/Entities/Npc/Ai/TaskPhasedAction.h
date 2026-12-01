#pragma once
#include "TaskPoint.h"

// Enter (sit down), loop (sitting), exit (stand up). The exit is also what an interruption that can wait goes through ("leaving"): the NPC
// stands up first and the brain takes the body after, then the NPC comes back to the point.
class TaskPhasedAction : public TaskPoint
{
protected:
    std::string enterAnim, loopAnim, exitAnim;
    float enterDur = 0.0f, exitDur = 0.0f;
    float blendDur = 1.0f;
    float loopDur = 0.0f;
    float acceptanceRadius = 0.4f;

    void UpdatePositionBlend(NpcBase* npc);

    void StartLoop(NpcBase* npc);
    void StartExit(NpcBase* npc, bool leaving);

    void BeginTask(NpcBase* npc) override;
    void OnNpcTargetReached(NpcBase* npc) override;

public:
    virtual void FromData(EntityData data) override;

    void NpcUpdate(NpcBase* npc) override;
    bool NpcTryInterrupt(NpcBase* npc) override;
};
