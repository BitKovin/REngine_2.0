#pragma once

#include "CombatOrder.h"
#include "ApproachMap.h"

#include <Delay.hpp>
#include <functional>
#include <vector>

// A guard of a squad: what he told last, what he has to do, and what the squad remembers about him.
struct CombatMember
{
	CombatReport report;
	CombatOrder order;

	int missedReports = 0; // frames since his last report

	float roleTime = 0.0f; // how long he has had his role
	float placeTime = 0.0f; // how long he has had his place
	vec3 placeTarget = vec3(); // where the target was when he got the place
	bool needsNewPlace = true;

	float openTime = 0.0f; // how long he has been standing there without cover, in the target's sight
	float blindTime = 0.0f; // how long he has been standing there without seeing the target
	Delay blockedDelay; // his shots were blocked a moment ago
	float lostTime = 0.0f; // how long he has not known where the target is
	Searcher searcher; // Search

	vec3 flankEntry = vec3(); // Flank: where he comes into the target's sight
	bool hasPassedCorner = false; // Flank: he was at the last hidden spot before it

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CombatMember, report, order, roleTime, placeTime, placeTarget, needsNewPlace,
		openTime, blindTime, blockedDelay, lostTime, searcher, flankEntry, hasPassedCorner)
};

// The guards of one fraction who fight with the same target. Update decides who of them does what (CombatRole):
//
//   everybody   a place that suits his role: sees the target, has cover when possible, is not in the way of the others
//   guns        two aim to hit, the others shoot past the target
//   swords      one attacks, the others stand around the target and wait for their turn
//
//   Flank       from 3 guards on, one goes around
//   Push        from 4 guards on, one comes closer
//   WalkUp      when the shots don't reach the target, one goes up to it
//   Check       when the target hid, one goes and looks. When it stays away for longer all of them run there
//   KeepSight   from 4 guards on: when the target hid, one watches the place
//   Search      when it is not there any more, everybody looks for it (SearchOrders). After a while they give up the fight and hunt it (Hunt)
//
// It only works with what they reported and does not touch any NPC, so it is safe in AsyncUpdate.
class CombatSquad
{
public:
	CombatSquad() = default;
	CombatSquad(const std::string& targetId, const std::string& fraction) : targetId(targetId), fraction(fraction) {}

	CombatOrder Report(const CombatReport& report);

	void Update(float deltaTime);

	bool IsEmpty() const { return members.empty(); }

	float GetTimeLeft() const; // until they give up the fight, 1 = they know where the target is
	const SearchMap& GetSearchMap() const { return searchMap; } // what they have looked at already

	std::string targetId;
	std::string fraction;

	std::vector<CombatMember> members;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CombatSquad, targetId, fraction, members, fightTime, hiddenTime, standoffTime,
		nobodyThereTime, unreachableTime, flankDelay, swingDelay, searchMap)

private:
	void RemoveMissingMembers();
	void UpdateMembers(float deltaTime);

	// ── The target ──
	void UpdateTarget(float deltaTime);
	void UpdateReach(float deltaTime);
	bool KnowsWhereTargetIs(const CombatMember& member) const;

	bool IsTargetHidden() const { return hiddenTime > 1.5f; }
	bool HasTargetRunAway() const { return hiddenTime > 2.5f; }
	bool IsTargetReachable() const { return unreachableTime < 2.0f; } // it stands on a roof when it takes longer
	bool IsWatchedByTarget(const CombatMember& member, float angle) const; // the player can see him

	// ── Roles ──
	void UpdateCheck();
	void UpdateKeepSight();
	void UpdateWalkUp();
	void UpdateFlank();
	void StartFlank();
	void UpdatePush();
	void UpdateSearch(float deltaTime);

	void ChooseWhoAimsToHit();
	void ChooseWhoSwings();

	void SetRole(CombatMember& member, CombatRole role);
	void EndRole(CombatRole role);
	bool HasRole(CombatRole role) const;

	using Condition = std::function<bool(const CombatMember&)>;
	CombatMember* FindNearestToTarget(const Condition& condition);

	// ── Places ──
	void UpdatePlaces();
	bool IsPlaceGood(const CombatMember& member) const;
	void FindPlace(CombatMember& member);
	bool FindPlaceAround(const CombatMember& member, vec3& place) const;

	vec3 targetPosition = vec3(); // from the newest report
	double lastSeenTime = 0.0;

	float fightTime = 0.0f;
	float hiddenTime = 0.0f; // how long nobody has seen the target
	float standoffTime = 0.0f; // how long they have been shooting at it and nobody came close
	double nobodyThereTime = -1.0; // when somebody looked and did not find it

	float unreachableTime = 0.0f;
	Delay reachDelay;

	Delay flankDelay; // until the next one goes around
	Delay swingDelay; // between the swings of two guards

	ApproachMap approachMap;
	SearchMap searchMap;

	static constexpr float searchDuration = 15.0f; // then they give up the fight
};
