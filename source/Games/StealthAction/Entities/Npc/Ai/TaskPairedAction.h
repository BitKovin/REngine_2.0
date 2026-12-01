#pragma once
#include "TaskPoint.h"

// Two NPCs, each at its own point, talk to each other: each waits at its point until the other is there, then both act for `duration`. What one does
// to the other goes through the points (who has the other point and in which stage), nothing is written to the other NPC: a partner that leaves
// (interrupted, off duty) is seen to be gone, the other stops, looks to where it stood and, when the partner is back in time, goes on.
class TaskPairedAction : public TaskPoint
{
protected:
    std::string partnerName;
    EntityHandle partnerHandle;
    bool partnerChecked = false;
    std::string anim;
    float duration = 0.0f;
    float waitTimeout = 10.0f;
    float acceptanceRadius = 0.3f;

    // The chat of the NPC that had this point ended by its time: the partner that sees it is gone ends its chat too, nothing is the matter.
    bool endedByTime = false;

    // Who had this point last (a partner that is dead or gone from the level never comes).
    EntityHandle lastOccupant;

    enum class PartnerState { None, Away, Present };

    TaskPairedAction* Partner();
    PartnerState PartnerNow();
    bool PartnerLost();

    void BeginTask(NpcBase* npc) override;
    void OnNpcTargetReached(NpcBase* npc) override;

public:
    virtual void FromData(EntityData data) override;

    void NpcUpdate(NpcBase* npc) override;
};
