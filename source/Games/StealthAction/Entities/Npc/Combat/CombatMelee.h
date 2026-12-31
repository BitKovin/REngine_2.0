#pragma once

#include "AttackCombatBase.h"

// Fights with a sword. One guard at a time has his turn (order.maySwing): he walks right up to the target and strikes again
// and again. The others stand around it where the coordinator wants them, and raise their swords now and then.
//
// A swing goes on for as long as its animation: he turns with the target until just before the hit, then he can't correct it
// any more, and after it he is open. The target can parry it, block it, or step out of its way.
class CombatMelee : public AttackCombatBase
{
public:
	CombatMelee(NpcBase* owner);

	void Fight(float deltaTime) override;
	void StopFight() override;
	void LateUpdate() override;

	bool FacesTarget() override;
	float GetSlowSpeed() override { return order.maySwing ? 3.2f : 1.8f; } // the target must not get away from him

	bool UsesSword() const override { return true; }
	bool AimsAtTarget() override { return FacesTarget(); }
	bool IsBlocking() const override { return isGuarding; }
	bool IsSwinging() override { return isSwinging; }

	bool BlocksHit(float damage, Entity* attacker) override;

	std::string GetFightText() const override;

private:
	// He has his turn
	void AttackTarget();
	bool CanReachTarget() const;

	void StartSwing(const std::string& animation, const std::string& hitEvent);
	void UpdateSwing(float deltaTime);
	void LandSwing(); // LateUpdate: the sword is where the target may be

	// Somebody else has his turn
	void WaitForTurn();

	void RaiseSword();
	void LowerSword();

	bool isSwinging = false;
	bool isKick = false; // a kick goes through a block
	float swingTime = 0.0f;
	float swingLength = 0.0f;
	float hitTime = 0.0f; // when in the swing it hits
	bool swingLands = false; // in this frame

	int blockedSwings = 0; // the target only blocks: he kicks

	bool isGuarding = false; // holds his sword up, blows from the front don't hurt him
	int blockedHits = 0; // since he raised it
	Delay guardTime;
	Delay guardPause;
};
