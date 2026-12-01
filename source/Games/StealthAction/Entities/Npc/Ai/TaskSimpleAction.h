#pragma once
#include "TaskPoint.h"

class TaskSimpleAction : public TaskPoint
{
protected:
    std::string animName;
    bool animLoop = false;
    float duration = 0.0f;
    float acceptanceRadius = 0.3f;

public:
    virtual void FromData(EntityData data) override;

    void NpcUpdate(NpcBase* npc) override;

protected:
    void BeginTask(NpcBase* npc) override;
    void OnNpcTargetReached(NpcBase* npc) override;
};
