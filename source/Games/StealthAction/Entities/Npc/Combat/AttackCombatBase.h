#pragma once

#include "CombatBase.h"
#include <glm.h>
#include <Delay.hpp>

// A guard attacks his target. How he does it is up to the subclass (Fight). Losing the target is the same for all.
class AttackCombatBase : public CombatBase
{
public:
	AttackCombatBase(NpcBase* owner) : CombatBase(owner) {}

	void Enter() override;
	void Update(float deltaTime) override;

	virtual void Fight(float deltaTime) = 0; // every frame while he sees the target

	bool AimsAtTarget() override;

	std::string GetDebugText() const override;
	virtual std::string GetFightText() const = 0; // what he does right now, for debugging

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

protected:
	void LookForTarget(float deltaTime);

	bool IsTargetInAttackRange() const;
	void WalkToAttackPosition(); // comes closer first when the target is too far away

	float attackRange = 20.0f; // he attacks in this range

	vec3 attackPosition = vec3(); // where he wants to stand
	Delay attackPositionUpdateDelay;

	Delay attackDelay; // until his next attack
};
