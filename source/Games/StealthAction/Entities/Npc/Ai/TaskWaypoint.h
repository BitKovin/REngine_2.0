#pragma once
#include "TaskPoint.h"

class TaskWaypoint : public TaskPoint
{
public:
    float waitTime = 0.0f;
    float acceptanceRadius = 0.3f;

    virtual void FromData(EntityData data) override;

    void NpcUpdate(NpcBase* npc) override;

protected:
    void BeginTask(NpcBase* npc) override;
    void OnNpcTargetReached(NpcBase* npc) override;
};
