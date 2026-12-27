#include "CombatMelee.h"
#include "../NpcBase.h"
#include "../Animators/NpcMeleeAnimator.h"

#include "../../Player/Player.hpp"
#include "../../Enemy/Enemies/NpcHelper.h"

#include <RandomHelper.h>

static const float swingRange = 1.6f; // he walks up to this distance
static const float commitTime = 0.18f; // this long before the hit he can't turn any more

static float GetRandom(float min, float max)
{
	return mix(min, max, RandomHelper::RandomFloat());
}

// The animation has an event where the sword hits.
static float GetHitTime(const AnimationData& animation)
{
	for (const AnimationEvent& event : animation.animationEvents)
	{
		if (event.eventName.starts_with("attack_"))
			return event.time;
	}

	return 0.6f;
}

CombatMelee::CombatMelee(NpcBase* owner) : AttackCombatBase(owner)
{
	attackRange = 6.0f;
}

void CombatMelee::Fight(float deltaTime)
{
	if (isSwinging == false && owner->IsPlayingActionAnimation())
		owner->animator->StopActionAnimation(); // animations stand still when nobody sees him

	if (isSwinging)
		UpdateSwing(deltaTime);
	else if (owner->SeesTarget() == false)
		owner->WalkTo(owner->currentTarget.lastSeenPosition, swingRange);
	else if (order.maySwing)
		AttackTarget();
	else
		WaitForTurn();
}

void CombatMelee::StopFight()
{
	isSwinging = false;
	swingLands = false;
	LowerSword();
}

void CombatMelee::LateUpdate()
{
	if (swingLands)
	{
		swingLands = false;
		LandSwing();
	}

	AttackCombatBase::LateUpdate();
}

// Farther away he runs, and looks where he goes.
bool CombatMelee::FacesTarget()
{
	return owner->IsInCombat() && owner->SeesTarget() && IsTargetInAttackRange();
}

// ── His turn ─────────────────────────────────────────────────────────────────

void CombatMelee::AttackTarget()
{
	LowerSword();

	if (CanReachTarget())
		StartSwing(blockedSwings >= 3 ? "sword_kick" : "sword_attack_main");
	else if (GetTargetDistance() > swingRange)
		owner->WalkTo(owner->currentTarget.lastSeenPosition, 1.0f);
	else
		owner->StopMovement(); // he only has to turn
}

bool CombatMelee::CanReachTarget() const
{
	return GetTargetDistance() < swingRange + 0.3f && IsTargetInFront(25.0f) && owner->IsStaggering() == false;
}

void CombatMelee::StartSwing(const std::string& animation)
{
	owner->PlayActionAnimation(animation, false, 0.1f, 0.25f);

	isSwinging = true;
	isKick = animation == "sword_kick";

	swingTime = 0.0f;
	swingLength = owner->GetActionAnimationRemainingTime();
	hitTime = GetHitTime(*owner->animator->actionAnimation->currentAnimationData);
}

void CombatMelee::UpdateSwing(float deltaTime)
{
	const bool hadHit = swingTime >= hitTime;

	swingTime += deltaTime;

	owner->StopMovement();

	if (swingTime > hitTime - commitTime)
		owner->movementLockDelay.AddDelay(0.1f); // and does not turn any more

	if (hadHit == false && swingTime >= hitTime)
		swingLands = true;

	isSwinging = swingTime < swingLength;
}

void CombatMelee::LandSwing()
{
	Entity* target = owner->GetTarget();
	Physics::HitResult hit;

	if (HitsTarget(1.7f, 55.0f, hit) == false) return;

	const vec3 forward = MathHelper::GetForwardVector(owner->mesh->Rotation);

	if (isKick)
	{
		blockedSwings = 0;
		DamageTarget(10.0f, hit);
	}
	else if (NpcHelper::CheckParry(forward, target))
	{
		owner->Stun();
	}
	else if (NpcHelper::CheckBlock(forward, target))
	{
		blockedSwings++;
	}
	else
	{
		blockedSwings = 0;
		DamageTarget(15.0f, hit);
	}
}

// ── Somebody else has his turn ───────────────────────────────────────────────

void CombatMelee::WaitForTurn()
{
	if (order.hasPlace)
		owner->WalkTo(order.place, 0.4f);
	else
		owner->StopMovement();

	if (isGuarding && guardTime.Wait() == false)
	{
		LowerSword();
		guardPause.AddDelay(GetRandom(2.0f, 4.0f));
	}
	else if (isGuarding == false && guardPause.Wait() == false && GetTargetDistance() < 5.0f)
	{
		RaiseSword();
		guardTime.AddDelay(GetRandom(0.8f, 1.6f));
	}
}

void CombatMelee::RaiseSword()
{
	isGuarding = true;
	blockedHits = 0;
	static_cast<NpcMeleeAnimator*>(owner->animator.get())->blocking = true;
}

void CombatMelee::LowerSword()
{
	isGuarding = false;
	static_cast<NpcMeleeAnimator*>(owner->animator.get())->blocking = false;
}

// The third blow, or a heavy one, breaks his guard.
bool CombatMelee::BlocksHit(float damage, Entity* attacker)
{
	if (isGuarding == false) return false;

	const vec3 forward = MathHelper::GetForwardVector(owner->mesh->Rotation);
	const vec3 toAttacker = MathHelper::Normalized(MathHelper::XZ(attacker->Position - owner->Position));

	if (dot(forward, toAttacker) < cos(glm::radians(60.0f))) return false;

	blockedHits++;

	if (blockedHits >= 3 || damage >= 25.0f)
	{
		LowerSword();
		owner->Stun();
	}

	return true;
}

// ─────────────────────────────────────────────────────────────────────────────

std::string CombatMelee::GetFightText() const
{
	if (isSwinging) return isKick ? "kicks" : "swings";
	if (isGuarding) return "holds his sword up";

	return order.maySwing ? "attacks with his sword" : "waits for his turn";
}
