#include "CombatMelee.h"
#include "../NpcBase.h"
#include "../Animators/NpcMeleeAnimator.h"

#include "../../Player/Player.hpp"
#include "../../Enemy/Enemies/NpcHelper.h"

#include <Physics.h>
#include <RandomHelper.h>

CombatMelee::CombatMelee(NpcBase* owner) : AttackCombatBase(owner)
{
	attackRange = 8.0f;
}

void CombatMelee::Fight(float deltaTime)
{
	if (IsSwinging() == false)
		UpdateMeleeStateMachine();

	WalkToAttackPosition();
}

void CombatMelee::StopFight()
{
	if (isCurrentlyBlocking) StopBlock();

	pendingCounterAttack = false;
	nextAttackIsBreak = false;
	playerWasBlockingPrev = false;
	EnterState(MeleeState::IDLE);
}

// ── State machine ─────────────────────────────────────────────────────────

void CombatMelee::CommitAttack()
{
	if (!CanAttackOrBlock()) return;

	if (isCurrentlyBlocking) return;

	// Priority 1: punish passive blocking
	if (nextAttackIsBreak || (RandomHelper::RandomFloat() < (timesParriedThisFight * 0.2f)))
	{
		timesParriedThisFight -= 4;
		timesParriedThisFight = std::max(timesParriedThisFight, 0);
		nextAttackIsBreak = false;
		if (RandomHelper::RandomFloat() < 0.3f)
			PerformBaitingMeleeAttack();
		else
			PerformBreakingAttack();
		return;
	}

	// Priority 2: escalate on repeated active blocks
	if (!blockCountDecayTimer.Wait())
	{
		playerBlockCount = std::max(0, playerBlockCount - 1);
		blockCountDecayTimer.AddDelay(4.0f);
	}

	const bool targetIsBlocking = IsTargetBlocking();

	if (playerBlockCount >= 3)
	{
		PerformBreakingAttack();
		playerBlockCount = 0;
	}
	else if (playerBlockCount == 2 && targetIsBlocking)
	{
		PerformBaitingMeleeAttack();
	}
	else
	{
		PerformMeleeAttack();
	}

	if (targetIsBlocking) playerBlockCount++;
}

void CombatMelee::UpdateMeleeStateMachine()
{
	Entity* targetRef = owner->GetTarget();
	if (!targetRef) return;

	const bool inRange = InMeleeAttackRange();
	const bool blocking = IsTargetBlocking();

	// ── Passive-block detection ───────────────────────────────────────────────
	{
		if (blocking && !playerWasBlockingPrev)
		{
			float patience = 0.75f + RandomHelper::RandomFloat() * 0.55f;
			patience -= std::min(timesParriedThisFight * 0.08f, 0.35f);
			patience = std::max(patience, 0.28f);
			continuousBlockTimer.AddDelay(patience);
		}

		if (!blocking) nextAttackIsBreak = false;

		if (blocking && !continuousBlockTimer.Wait() &&
			(meleeState == MeleeState::PRESSURE || meleeState == MeleeState::APPROACHING))
		{
			nextAttackIsBreak = true;
			continuousBlockTimer.AddDelay(1.8f + RandomHelper::RandomFloat() * 0.8f);
			EnterState(MeleeState::WIND_UP, 0.14f + RandomHelper::RandomFloat() * 0.20f);
		}

		playerWasBlockingPrev = blocking;
	}

	switch (meleeState)
	{
	case MeleeState::IDLE:
		if (IsTargetInAttackRange()) EnterState(MeleeState::APPROACHING);
		break;

	case MeleeState::APPROACHING:
		if (!IsTargetInAttackRange()) { EnterState(MeleeState::IDLE); break; }
		if (!attackPositionUpdateDelay.Wait())
		{
			attackPosition = FindAttackLocation();
			attackPositionUpdateDelay.AddDelay(0.28f);
		}
		if (inRange) EnterState(MeleeState::PRESSURE, RandomPressureDuration());
		break;

	case MeleeState::PRESSURE:
		if (!IsTargetInAttackRange()) { EnterState(MeleeState::APPROACHING); break; }
		if (!attackPositionUpdateDelay.Wait())
		{
			attackPosition = FindAttackLocation();
			attackPositionUpdateDelay.AddDelay(0.30f + RandomHelper::RandomFloat() * 0.25f);
		}
		if (pendingCounterAttack) { pendingCounterAttack = false; EnterState(MeleeState::PUNISHING, 0.12f); break; }
		if (!stateTimer.Wait())
		{
			if (RandomHelper::RandomFloat() < 0.25f)
				EnterState(MeleeState::BAITING, 0.38f + RandomHelper::RandomFloat() * 0.55f);
			else
				EnterState(MeleeState::WIND_UP, 0.18f + RandomHelper::RandomFloat() * 0.32f);
			break;
		}
		if (inRange && !blocking && RandomHelper::RandomFloat() < 0.011f)
			EnterState(MeleeState::WIND_UP, 0.12f + RandomHelper::RandomFloat() * 0.18f);
		break;

	case MeleeState::WIND_UP:
		attackPosition = owner->Position;
		if (!stateTimer.Wait())
		{
			if (inRange) CommitAttack();
			EnterState(MeleeState::RECOVERING, 0.55f + RandomHelper::RandomFloat() * 0.75f);
		}
		break;

	case MeleeState::RECOVERING:
		attackPosition = owner->Position;
		if (!stateTimer.Wait())
		{
			float retreatChance = std::min(
				0.38f + playerBlockCount * 0.12f + timesParriedThisFight * 0.08f, 0.78f);
			if (RandomHelper::RandomFloat() < retreatChance)
				EnterState(MeleeState::RETREATING, 0.70f + RandomHelper::RandomFloat() * 0.55f);
			else
				EnterState(MeleeState::PRESSURE, RandomPressureDuration());
		}
		break;

	case MeleeState::RETREATING:
		if (!retreatPosTimer.Wait()) { attackPosition = FindAttackLocation(); retreatPosTimer.AddDelay(0.35f); }
		if (!stateTimer.Wait())
		{
			if (IsTargetInAttackRange()) EnterState(MeleeState::PRESSURE, RandomPressureDuration());
			else                      EnterState(MeleeState::APPROACHING);
		}
		break;

	case MeleeState::BLOCKING:
		attackPosition = owner->Position;
		if (!stateTimer.Wait())
		{
			StopBlock();
			if (pendingCounterAttack) { pendingCounterAttack = false; EnterState(MeleeState::PUNISHING, 0.10f); }
			else                      EnterState(MeleeState::PRESSURE, RandomPressureDuration() * 0.55f);
		}
		break;

	case MeleeState::PUNISHING:
		attackPosition = owner->Position;
		if (!stateTimer.Wait())
		{
			if (inRange && CanAttackOrBlock()) PerformMeleeAttack();
			EnterState(MeleeState::RECOVERING, 0.42f + RandomHelper::RandomFloat() * 0.32f);
		}
		break;

	case MeleeState::BAITING:
		attackPosition = owner->Position;
		if (pendingCounterAttack) { pendingCounterAttack = false; EnterState(MeleeState::PUNISHING, 0.07f); break; }
		if (!stateTimer.Wait())
			EnterState(MeleeState::WIND_UP, 0.10f + RandomHelper::RandomFloat() * 0.14f);
		break;
	}
}

void CombatMelee::EnterState(MeleeState next, float duration)
{
	meleeState = next;
	if (duration > 0.0f) stateTimer.AddDelay(duration);
}

float CombatMelee::RandomPressureDuration() const
{
	float base = 0.9f + RandomHelper::RandomFloat() * 1.6f;
	base -= std::min(timesParriedThisFight * 0.12f, 0.55f);
	return std::max(base, 0.35f);
}

// ── Actions ──────────────────────────────────────────────────────────────────

void CombatMelee::PerformMeleeAttack()
{
	Logger::Log("PerformMeleeAttack");
	owner->PlayActionAnimation("sword_attack_main", false);
	attackDelay.AddDelay(owner->GetActionAnimationRemainingTime());
}

void CombatMelee::PerformBaitingMeleeAttack()
{
	Logger::Log("PerformBaitingMeleeAttack");
	owner->PlayActionAnimation("sword_attack_break", false);
	attackDelay.AddDelay(owner->GetActionAnimationRemainingTime());
}

void CombatMelee::PerformBreakingAttack()
{
	Logger::Log("PerformBreakingAttack");
	owner->PlayActionAnimation("sword_kick", false);
	attackDelay.AddDelay(owner->GetActionAnimationRemainingTime());
}

void CombatMelee::StartBlock()
{
	SetBlocking(true);
	pendingCounterAttack = true;
	EnterState(MeleeState::BLOCKING, 0.50f + RandomHelper::RandomFloat() * 0.18f);
}

void CombatMelee::StopBlock()
{
	SetBlocking(false);
}

void CombatMelee::SetBlocking(bool blocking)
{
	isCurrentlyBlocking = blocking;
	static_cast<NpcMeleeAnimator*>(owner->animator.get())->blocking = blocking;
}

void CombatMelee::OnParried()
{
	timesParriedThisFight++;
	pendingCounterAttack = false;
	nextAttackIsBreak = false;

	float stagger = std::min(0.85f + RandomHelper::RandomFloat() * 0.45f
		+ timesParriedThisFight * 0.10f, 1.90f);
	EnterState(MeleeState::RECOVERING, stagger);
	attackPosition = owner->Position;
}

// ── Damage: the swing reaches the target ─────────────────────────────────────

void CombatMelee::OnAnimationEvent(const AnimationEvent& event)
{
	if (event.eventName == "attack_sword_normal") DoNormalAttackDamage();
	else if (event.eventName == "attack_sword_break")  DoBreakAttackDamage();
	else if (event.eventName == "attack_kick")         DoBreakAttackDamage();
}

void CombatMelee::DoNormalAttackDamage()
{
	vec3 start = owner->Position + vec3(0, 0.5f, 0);
	auto hit = Physics::SphereTrace(start, start + MathHelper::GetForwardVector(owner->mesh->Rotation),
		0.3f, BodyType::GroupHitTest, {}, { owner });

	if (hit.hasHit && hit.entity->HasTag("player"))
	{
		if (NpcHelper::CheckParry(MathHelper::GetForwardVector(owner->mesh->Rotation), hit.entity))
		{
			OnParried();
			owner->Stun();
		}
		else if(NpcHelper::CheckBlock(MathHelper::GetForwardVector(owner->mesh->Rotation), hit.entity))
		{
			playerBlockCount++;
		}
		else
		{
			hit.entity->OnPointDamage(15, hit.shapePosition,
				MathHelper::FastNormalize(hit.shapePosition - owner->Position),
				hit.hitboxName, owner, owner);
		}
	}
}

void CombatMelee::DoBreakAttackDamage()
{
	vec3 start = owner->Position + vec3(0, 0.5f, 0);
	auto hit = Physics::SphereTrace(start, start + MathHelper::GetForwardVector(owner->mesh->Rotation),
		0.3f, BodyType::GroupHitTest, {}, { owner });

	if (hit.hasHit && hit.entity->HasTag("player"))
	{
		hit.entity->OnPointDamage(10, hit.shapePosition,
			MathHelper::FastNormalize(hit.shapePosition - owner->Position),
			hit.hitboxName, owner, owner);
	}
}

// ── The target swings at him ─────────────────────────────────────────────────

void CombatMelee::WarnAboutAttack(Entity* from)
{
	if (from->Id != owner->currentTarget.id) return;

	vec3 forward = MathHelper::GetForwardVector(owner->mesh->Rotation);
	vec3 attackerForward = MathHelper::GetForwardVector(from->Rotation);

	if (glm::dot(forward, attackerForward) > -0.6f) return;

	if (meleeState == MeleeState::BLOCKING)
	{
		stateTimer.AddDelay(0.5f);
	}

	float blockChance = 1.0f;
	switch (meleeState)
	{
	case MeleeState::BAITING:    blockChance = 0.92f; break;
	case MeleeState::PRESSURE:   blockChance = 0.55f; break;
	case MeleeState::IDLE:
	case MeleeState::APPROACHING:blockChance = 0.40f; break;
	case MeleeState::RECOVERING: blockChance = 0.18f; break;
	case MeleeState::WIND_UP:    blockChance = 0.08f; break;
	default:                     blockChance = 0.30f; break;
	}

	blockChance += std::min(timesParriedThisFight * 0.06f, 0.22f);
	if (RandomHelper::RandomFloat() > blockChance) return;

	StartBlock();
}

// ── Where he goes ────────────────────────────────────────────────────────────

vec3 CombatMelee::FindAttackLocation()
{
	Entity* targetEntity = owner->GetTarget();
	if (!targetEntity) return owner->Position;

	const vec3& targetPos = targetEntity->Position;

	// ── Retreating ────────────────────────────────────────────────────────────
	if (meleeState == MeleeState::RETREATING)
	{
		vec3  awayDir = MathHelper::Normalized(MathHelper::XZ(owner->Position - targetPos));
		float currentDist = glm::length(MathHelper::XZ(owner->Position - targetPos));
		float retreatDist = std::min(currentDist + 1.8f + RandomHelper::RandomFloat() * 1.4f,
			attackRange * 0.80f);
		vec3  candidate = targetPos + awayDir * retreatDist;

		auto hit = Physics::CylinderTrace(owner->Position, candidate, 0.5f, 0.8f,
			BodyType::World | BodyType::MainBody);
		if (!hit.hasHit) return candidate;

		vec3 perpRight = MathHelper::Normalized(glm::cross(awayDir, vec3(0, 1, 0)));
		for (float side : { 1.0f, -1.0f })
		{
			vec3 c = owner->Position + perpRight * side * 2.4f;
			if (!Physics::CylinderTrace(owner->Position, c, 0.5f, 0.8f,
				BodyType::World | BodyType::MainBody).hasHit) return c;
		}
		return owner->Position;
	}

	// ── IDLE: back away slightly ──────────────────────────────────────────────
	if (meleeState == MeleeState::IDLE)
	{
		vec3 awayDir = MathHelper::Normalized(MathHelper::XZ(owner->Position - targetPos));
		vec3 candidate = owner->Position + awayDir * 4.0f;
		auto hit = Physics::CylinderTrace(owner->Position, candidate, 0.5f, 0.8f,
			BodyType::World | BodyType::MainBody);
		if (!hit.hasHit) return candidate;

		vec3 perpRight = MathHelper::Normalized(glm::cross(awayDir, vec3(0, 1, 0)));
		for (float side : { 1.0f, -1.0f })
		{
			vec3 c = owner->Position + perpRight * side * 2.4f;
			if (!Physics::CylinderTrace(owner->Position, c, 0.5f, 0.8f,
				BodyType::World | BodyType::MainBody).hasHit) return c;
		}
		return owner->Position;
	}

	// ── Frozen states: hold position ──────────────────────────────────────────
	if (meleeState == MeleeState::WIND_UP || meleeState == MeleeState::RECOVERING ||
		meleeState == MeleeState::BLOCKING || meleeState == MeleeState::PUNISHING ||
		meleeState == MeleeState::BAITING)
		return owner->Position;

	// ── PRESSURE / APPROACHING: flanking positions ────────────────────────────
	const float meleeRadius = 1.70f;
	vec3 targetFwd = MathHelper::Normalized(MathHelper::GetForwardVector(targetEntity->Rotation));
	targetFwd.y = 0.0f;
	vec3 targetRight = MathHelper::Normalized(glm::cross(targetFwd, vec3(0, 1, 0)));

	std::vector<vec3> allyPositions;
	for (auto ob : AiPerceptionSystem::GetObserversInRadius(owner->Position, 12.0f))
		allyPositions.push_back(ob->position - vec3(0, 1.3f, 0));

	std::vector<vec3> candidates;
	for (int i = 0; i < 36 && (int)candidates.size() < 10; ++i)
	{
		float r = RandomHelper::RandomFloat();
		float angleDeg;
		if (r < 0.40f) angleDeg = -82.0f + (RandomHelper::RandomFloat() - 0.5f) * 68.0f;
		else if (r < 0.80f) angleDeg = 82.0f + (RandomHelper::RandomFloat() - 0.5f) * 68.0f;
		else if (r < 0.90f) angleDeg = 180.0f + (RandomHelper::RandomFloat() - 0.5f) * 48.0f;
		else                angleDeg = 0.0f + (RandomHelper::RandomFloat() - 0.5f) * 24.0f;

		float rad = MathHelper::ToRadians(angleDeg);
		vec3  dir = MathHelper::Normalized(std::cos(rad) * targetFwd + std::sin(rad) * targetRight);
		float dist = meleeRadius * (0.85f + RandomHelper::RandomFloat() * 0.30f);
		vec3  c = targetPos + dir * dist;

		if (glm::distance(c, owner->Position) > 5.0f) continue;
		if (Physics::CylinderTrace(owner->Position, c, 0.5f, 0.8f,
			BodyType::World | BodyType::MainBody).hasHit) continue;
		candidates.push_back(c);
	}

	if (candidates.empty())
		return owner->Position + MathHelper::Normalized(MathHelper::XZ(targetPos - owner->Position)) * 0.8f;

	vec3  bestPos = candidates[0];
	float bestScore = -std::numeric_limits<float>::max();
	vec3  currRadial = MathHelper::Normalized(MathHelper::XZ(owner->Position - targetPos));

	for (const vec3& c : candidates)
	{
		vec3  toTargetDir = MathHelper::Normalized(MathHelper::XZ(c - targetPos));
		vec3  moveDir = MathHelper::Normalized(MathHelper::XZ(c - owner->Position));
		float flankScore = -std::abs(glm::dot(toTargetDir, targetFwd));
		float circleScore = 1.0f - std::abs(glm::dot(moveDir, currRadial));
		float clusterPen = 0.0f;

		for (const vec3& ally : allyPositions)
		{
			float d = glm::distance(c, ally);
			if (d > 0.001f) clusterPen += std::exp(-(d * d) / (2.0f * 1.4f * 1.4f));
		}

		float score = flankScore * 2.5f + circleScore * 1.6f
			+ RandomHelper::RandomFloat() * 0.28f - clusterPen * 2.0f;

		if (score > bestScore) { bestScore = score; bestPos = c; }
	}

	return bestPos;
}

// ── Helpers ───────────────────────────────────────────────────────────────────

std::string CombatMelee::GetFightText() const
{
	static const char* names[] = { "idle", "approaching", "pressure", "wind up", "recovering", "retreating", "blocking", "punishing", "baiting" };

	return std::string("melee, ") + names[(int)meleeState];
}

bool CombatMelee::InMeleeAttackRange() const
{
	Entity* target = owner->GetTarget();
	return target && glm::distance(owner->Position, target->Position) < 2.0f;
}

bool CombatMelee::CanAttackOrBlock() const
{
	return owner->isStunned() == false;
}

bool CombatMelee::IsTargetBlocking() const
{
	Entity* t = owner->GetTarget();
	if (!t) return false;

	if (t == Player::Instance)
	{
		if (Player::Instance->currentWeapon && Player::Instance->currentWeapon->Blocking)      return true;
		if (Player::Instance->currentOffhandWeapon && Player::Instance->currentOffhandWeapon->Blocking) return true;
	}

	return false;
}
