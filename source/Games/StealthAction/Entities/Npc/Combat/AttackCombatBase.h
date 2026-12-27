#pragma once

#include "CombatBase.h"
#include "CombatOrder.h"
#include "../Investigations/LookAround.h"
#include <Delay.hpp>
#include <Physics.h>

// A guard attacks his target together with everybody else who fights with it.
//
// NpcCombatCoordinator tells him what to do: every LateUpdate he reports how it goes and gets his order. How he does it is
// up to the subclass (Fight). Looking for a target that hid, and giving up, is the same for all.
class AttackCombatBase : public CombatBase
{
public:
	AttackCombatBase(NpcBase* owner) : CombatBase(owner) {}

	void Enter() override;
	void Update(float deltaTime) override;
	void LateUpdate() override;

	virtual void Fight(float deltaTime) = 0;

	void OnHurt() override { report.needsNewPlace = true; }

	std::string GetDebugText() const override;
	virtual std::string GetFightText() const = 0; // what he does right now, for debugging

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

protected:
	virtual bool UsesSword() const = 0;
	virtual bool IsBusy() { return false; } // ducks or reloads
	virtual void OnTargetFound() {} // he sees the target for the first time or after a while

	void CheckLastSeenPlace(float deltaTime);

	bool IsTargetInAttackRange() const;
	float GetTargetDistance() const; // to where he saw it last

	// A blow at the target
	bool IsTargetInFront(float angle) const; // to each side, in degrees
	bool HitsTarget(float reach, float angle, Physics::HitResult& hit) const;
	void DamageTarget(float damage, const Physics::HitResult& hit);

	CombatOrder order; // what he has to do
	CombatReport report; // what he'll tell at the end of this frame

	float attackRange = 20.0f; // he does not have to come closer to attack

	float checkTime = 0.0f; // how long he has been looking around where he saw the target last
	LookAround lookAround = LookAround(1, 0.5f); // a short look, he is in a hurry

	Delay attackDelay; // until his next attack
};
