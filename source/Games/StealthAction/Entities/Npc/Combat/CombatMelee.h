#pragma once

#include "AttackCombatBase.h"

// Fights with a sword.
//
//   IDLE        - waits until the target is in attackRange
//   APPROACHING - closing the distance to enter melee range
//   PRESSURE    - tight-circling the target, probing for an opening
//   WIND_UP     - committed telegraph before a swing (can't cancel)
//   RECOVERING  - post-attack vulnerability window
//   RETREATING  - resetting spacing after an exchange
//   BLOCKING    - active parry raised in response to WarnAboutAttack
//   PUNISHING   - rapid counter immediately after a successful block
//   BAITING     - deliberately inviting an attack in order to punish it
//
// The NPC needs an NpcMeleeAnimator (NpcGuardMelee).
class CombatMelee : public AttackCombatBase
{
public:
	CombatMelee(NpcBase* owner);

	void Fight(float deltaTime) override;
	void StopFight() override;

	bool IsSwinging() override { return attackDelay.Wait(); }

	void OnAnimationEvent(const AnimationEvent& event) override;
	void WarnAboutAttack(Entity* from) override;

	std::string GetFightText() const override;

private:
	enum class MeleeState
	{
		IDLE, APPROACHING, PRESSURE,
		WIND_UP, RECOVERING, RETREATING,
		BLOCKING, PUNISHING, BAITING
	};

	void UpdateMeleeStateMachine();
	void EnterState(MeleeState next, float duration = 0.0f);
	float RandomPressureDuration() const;

	void CommitAttack();
	void PerformMeleeAttack();
	void PerformBaitingMeleeAttack();
	void PerformBreakingAttack();

	void DoNormalAttackDamage();
	void DoBreakAttackDamage();
	void OnParried();

	void StartBlock();
	void StopBlock();
	void SetBlocking(bool blocking);

	vec3 FindAttackLocation();

	bool InMeleeAttackRange() const;
	bool CanAttackOrBlock() const;
	bool IsTargetBlocking() const;

	MeleeState meleeState = MeleeState::IDLE;
	Delay stateTimer;
	Delay retreatPosTimer;

	bool pendingCounterAttack = false;
	bool isCurrentlyBlocking = false;
	int playerBlockCount = 0;
	Delay blockCountDecayTimer;

	bool playerWasBlockingPrev = false;
	Delay continuousBlockTimer;
	bool nextAttackIsBreak = false;

	int timesParriedThisFight = 0;
};
