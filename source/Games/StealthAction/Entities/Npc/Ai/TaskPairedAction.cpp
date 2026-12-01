#include "TaskPairedAction.h"
#include "../NpcBase.h"
#include "../Brain/NpcData.h"

#include <Logger.hpp>

void TaskPairedAction::FromData(EntityData data)
{
    TaskPoint::FromData(data); // Loads "target" as nextTask
    partnerName = data.GetPropertyString("partner");
    acceptanceRadius = data.GetPropertyFloat("acceptanceRadius", acceptanceRadius);
    waitTimeout = data.GetPropertyFloat("waitTimeout", waitTimeout);

	AllowMultipleNpcs = false;
	hidesWeapon = true;

}

// The partner's point is looked up once, when it is first needed (the map has it by then, whatever the order of the entities).
TaskPairedAction* TaskPairedAction::Partner()
{
    if (partnerChecked == false)
    {
        partnerChecked = true;

        TaskPairedAction* found = partnerName.empty() ? nullptr : dynamic_cast<TaskPairedAction*>(Level::Current->FindEntityWithName(partnerName));

        if (found != nullptr && found != this)
            partnerHandle = EntityHandle::FromEntity(found);
        else
            Logger::Warning("task point '%s': its partner '%s' does not exist", Name.c_str(), partnerName.c_str());
    }

    return dynamic_cast<TaskPairedAction*>(partnerHandle.Resolve());
}

// Where the partner is, as its point says: at its point and ready (waiting or acting), the point is held by one that is not (on its way, away
// interrupted, reacting), or nobody has it.
TaskPairedAction::PartnerState TaskPairedAction::PartnerNow()
{
    TaskPairedAction* partner = Partner();
    NpcBase* holder = partner != nullptr ? partner->Occupant() : nullptr;

    if (holder == nullptr) return PartnerState::None;

    const std::string& stage = holder->GetTaskStateRef().TaskStage;
    return stage == "waiting" || stage == "acting" ? PartnerState::Present : PartnerState::Away;
}

// A partner that is dead or gone from the level: the chat can never happen.
bool TaskPairedAction::PartnerLost()
{
    TaskPairedAction* partner = Partner();
    if (partner == nullptr) return true;

    NpcBase* last = dynamic_cast<NpcBase*>(partner->lastOccupant.Resolve());
    return partner->lastOccupant.IsValid() && (last == nullptr || last->IsDead());
}

void TaskPairedAction::BeginTask(NpcBase* npc)
{
    lastOccupant = EntityHandle::FromEntity(npc);
    endedByTime = false;

    MoveNpcTo(npc, Position, acceptanceRadius);
    npc->GetTaskStateRef().TaskStage = "moving";
}

void TaskPairedAction::OnNpcTargetReached(NpcBase* npc)
{
    auto& s = npc->GetTaskStateRef();
    s.TaskStage = "waiting";
    s.HasToLookAtTarget = true;
    s.TargetOrientation = Rotation;
    s.AllowWeapon = false;
    s.Timer2 = 0.0f;
}

void TaskPairedAction::NpcUpdate(NpcBase* npc)
{
    TaskPoint::NpcUpdate(npc);
    auto& s = npc->GetTaskStateRef();

    const NpcTaskTuning& tuning = NpcTaskTuning::Get();

    if (s.TaskStage == "waiting")
    {
        if (PartnerLost())
        {
            FinishTask(npc);
            return;
        }

        if (PartnerNow() == PartnerState::Present)
        {
            // The chat goes on from where it was (the time spent is kept when the partner came back).
            PlayTaskAnimation(npc, anim, true);
            s.TaskStage = "acting";
            s.DoingJob = true;
            return;
        }

        s.Timer2 += Time::DeltaTimeF;
        if (s.Timer2 >= waitTimeout)
            FinishTask(npc);
    }
    else if (s.TaskStage == "acting")
    {
        const PartnerState partner = PartnerNow();

        if (partner == PartnerState::Present)
        {
            s.Timer1 += Time::DeltaTimeF;
            if (s.Timer1 >= duration)
            {
                StopTaskAnimation(npc);
                endedByTime = true;
                FinishTask(npc);
            }
            return;
        }

        // The partner is gone from its point: the chat stops. It is over when the partner ended it by its time; a partner that is only away
        // (interrupted) is waited for as at the start; one that is off duty or gone is looked after for a moment, and the NPC moves on.
        StopTaskAnimation(npc);
        s.Timer2 = 0.0f;

        TaskPairedAction* other = Partner();
        const bool partnerEndedIt = other != nullptr && other->endedByTime;

        if (partner == PartnerState::Away)
        {
            s.TaskStage = "waiting";
            s.DoingJob = false;
        }
        else if (partnerEndedIt)
        {
            FinishTask(npc);
            return;
        }
        else
        {
            s.TaskStage = "reacting";
        }

        if (other != nullptr)
        {
            const vec3 toPartner = MathHelper::XZ(other->Position - npc->Position);
            if (glm::length(toPartner) > 0.05f)
                s.TargetOrientation = MathHelper::FindLookAtRotation(vec3(0.0f), toPartner);
        }
    }
    else if (s.TaskStage == "reacting")
    {
        s.Timer2 += Time::DeltaTimeF;
        if (s.Timer2 >= tuning.partnerLookTime)
            FinishTask(npc);
    }
}
