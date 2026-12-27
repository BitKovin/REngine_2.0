#pragma once

#include "SearchOrders.h"

#include <glm.h>
#include <Helpers/JsonHelper.hpp>
#include <string>

// What the guards who fight and NpcCombatCoordinator tell each other. Every frame a guard sends his CombatReport and gets
// his CombatOrder back (AttackCombatBase::LateUpdate).

enum class CombatRole
{
	Attack,    // fights from his place
	KeepSight, // the target hid: he goes to where he can see the place it hid at
	Check,     // the target hid: he runs to that place and looks
	WalkUp,    // the shots don't reach the target: he goes up to it, around its cover
	Push,      // comes closer than the others
	Flank,     // goes around and comes in from another side
	Search     // the target is not where they saw it last: he runs through the places around
};

inline const char* GetCombatRoleName(CombatRole role)
{
	static const char* names[] = { "attack", "keep sight", "check", "walk up", "push", "flank", "search" };
	return names[(int)role];
}

// What a guard has to do.
struct CombatOrder
{
	CombatRole role = CombatRole::Attack;

	bool hasPlace = false;
	vec3 place = vec3(); // where he fights from or checks, on the floor
	bool isBehindCover = false; // the place has a low cover, he can duck there

	bool aimsToHit = false; // his shots can hit. The others shoot past the target, or many guards would kill the player at once
	bool maySwing = false; // it's his turn with the sword

	SearchOrder search; // Search
	bool isTargetLost = false; // they did not find it again: he stops fighting and starts to hunt it

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CombatOrder, role, hasPlace, place, isBehindCover, aimsToHit, maySwing, search, isTargetLost)
};

// What a guard tells about himself.
struct CombatReport
{
	std::string npcId;
	std::string fraction;
	std::string targetId;

	vec3 position = vec3();

	bool usesSword = false;
	bool isSwinging = false;

	bool seesTarget = false;
	vec3 targetPosition = vec3(); // where he thinks the target is
	vec3 targetVelocity = vec3(); // where it ran then
	double lastSeenTime = 0.0; // when he, or whoever told him, saw it

	bool isBusy = false; // ducks or reloads: he does not see the target, but he did not lose it
	bool needsNewPlace = false; // he was hit
	bool isShotBlocked = false; // sees the target, but something is in front of the gun
	bool foundNobody = false; // Check: he looked and the target is not there

	SearchReport search;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CombatReport, npcId, fraction, targetId, position, usesSword, isSwinging,
		seesTarget, targetPosition, targetVelocity, lastSeenTime, isBusy, needsNewPlace, isShotBlocked, foundNobody, search)
};
