#pragma once

#include <string>
#include <glm.h>
#include <Helpers/JsonHelper.hpp>

struct TaskState
{
    std::string TaskName = "";

    bool AllowWeapon = true; //hide weapon when executing task
    bool HidesWeapon = false; //the task puts the weapon away while it is done (AllowWeapon turns false then): an armed NPC that is Wary does not start it

    bool HasToMoveToTarget = false;
    vec3 TargetLocation = vec3(); //target location for npc to move
    float AcceptanceRadius = 0.05f;

    bool CanBeCanceled = true; //false while the task must finish something first (a seated NPC standing up): the brain waits for it before it takes the body (NPC_AI_DESIGN.md 25.12).

    bool DoingJob = false; //the NPC is busy with the task itself (smoking, sitting, chatting, waiting at a waypoint): a changed schedule does not replace the task until it is over.

    bool HasToLookAtTarget = false;
    vec3 TargetOrientation = vec3(); //target rotation that npc should take when reaching target

    // The stage of the task: "moving", "waiting", "acting", "entering", "loop", "exiting", "leaving", "reacting", "done", WaitingForTurn.
    // "" is a task that is not being done now (interrupted, or the NPC is not on duty): the point has the NPC re-enter it.
    std::string TaskStage = "";
    static constexpr const char* WaitingForTurn = "_waitingForTurn_";

    float Timer1 = 0; // user data
    float Timer2 = 0; // user data
    float Timer3 = 0; // user data

    std::string UserData = ""; // user data

    vec3 LockPosition = vec3();
    bool HasToLockPosition = false;
    vec3 StartPosition = vec3();

    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(
        TaskState,
        AllowWeapon,
        HidesWeapon,
        TaskName,
        HasToMoveToTarget,
        TargetLocation,
        AcceptanceRadius,
        CanBeCanceled,
        DoingJob,
        HasToLookAtTarget,
        TargetOrientation,
        TaskStage,
        Timer1,
        Timer2,
        Timer3,
        UserData,
        HasToLockPosition,
        LockPosition,
        StartPosition
    )
};
