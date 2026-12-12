#include "NpcMelee.h"

#include "NpcBody.h"

#include "../../NpcBase.h"
#include "../../../Enemy/Enemies/NpcHelper.h"
#include "../../../Player/Player.hpp"

#include <Level.hpp>
#include <Physics.h>

#include <algorithm>
#include <cmath>

namespace
{
	float YawOf(const vec3& direction)
	{
		return glm::degrees(std::atan2(direction.x, direction.z));
	}

	float AngleDifference(float from, float to)
	{
		float difference = std::fmod(to - from, 360.0f);
		if (difference > 180.0f) difference -= 360.0f;
		if (difference < -180.0f) difference += 360.0f;
		return difference;
	}
}

bool NpcMelee::Ready(const std::string& attack, double now) const
{
	if (profile->melee.attacks.count(attack) == 0) return false;

	const auto next = nextUse.find(attack);
	return next == nextUse.end() || now >= next->second;
}

void NpcMelee::Start(NpcBase& npc, const BodyIntent& intent, double now)
{
	const auto found = profile->melee.attacks.find(intent.attack);
	if (found == profile->melee.attacks.end() || Ready(intent.attack, now) == false) return;

	attackKey = intent.attack;
	attack = &found->second;
	startedAt = now;
	targetId = intent.attackTarget;
	hitDone = false;
	hasPreviousTip = false;
	phase = MeleePhase::Windup;
	commitYaw = 0.0f;

	nextUse[attackKey] = now + attack->cooldown;

	npc.PlayActionAnimation(attack->clip, false, 0.1f, 0.25f);

	++stats.attacks;
	stats.lastStart = now;
	stats.yawDriftAfterCommit = 0.0f;
}

void NpcMelee::Cancel(NpcBase& npc)
{
	if (phase == MeleePhase::Idle) return;

	phase = MeleePhase::Idle;
	attack = nullptr;
	npc.StopActionAnimation();
}

void NpcMelee::Update(NpcBase& npc, BodyIntent& intent, double now)
{
	if (phase == MeleePhase::Idle && intent.attack.empty() == false)
		Start(npc, intent, now);

	intent.attack.clear();

	// The guard is a stance of an NPC that is not swinging; a second without one starts the count of blocked hits again.
	const bool wasGuarding = guarding;
	guarding = phase == MeleePhase::Idle && intent.guard;
	if (guarding && wasGuarding == false) ++stats.guards;
	if (guarding == false) blockedInGuard = 0;

	if (phase == MeleePhase::Idle) return;

	const NpcMeleeAttack& blow = *attack;

	const float elapsed = static_cast<float>(now - startedAt);
	const float commitAt = blow.commit / std::max(0.05f, blow.windupScale);
	const float hitAt = commitAt + std::max(0.0f, blow.hit - blow.commit);
	const float activeFrom = std::max(commitAt, hitAt - blow.activeHalf);
	const float activeTo = hitAt + blow.activeHalf;
	const float endAt = activeTo + blow.recovery;

	if (elapsed >= endAt)
	{
		phase = MeleePhase::Idle;
		attack = nullptr;
		return;
	}

	const MeleePhase before = phase;
	phase = elapsed < commitAt ? MeleePhase::Windup : (elapsed < activeFrom ? MeleePhase::Commit : (elapsed < activeTo ? MeleePhase::Active : MeleePhase::Recovery));

	const float yaw = YawOf(MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation)));
	if (before == MeleePhase::Windup && phase != MeleePhase::Windup)
		commitYaw = yaw;
	if (phase != MeleePhase::Windup)
		stats.yawDriftAfterCommit = std::max(stats.yawDriftAfterCommit, std::abs(AngleDifference(commitYaw, yaw)));

	// No walking while a blow is on; it keeps the facing its skill chose, turning at the wind-up rate until the commit and not at all after.
	intent.move = false;
	intent.guard = false;

	if (phase == MeleePhase::Windup)
	{
		intent.turnRate = profile->melee.windupTurnRate;
		intent.animationSpeed = blow.windupScale;
	}
	else
	{
		intent.turnRate = 0.0f;
	}

	if (phase == MeleePhase::Active)
		Sweep(npc, (elapsed - activeFrom) / std::max(0.01f, activeTo - activeFrom));
	else
		hasPreviousTip = false;
}

// The blade is a sphere that moves along an arc in front of the NPC (locked at the commit), swept from where it was last frame
// to where it is now, so a fast blow does not skip over the target.
void NpcMelee::Sweep(NpcBase& npc, double activeFraction)
{
	const NpcMeleeAttack& blow = *attack;

	const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation));
	const float angle = static_cast<float>(activeFraction - 0.5) * blow.arc;
	const vec3 tip = npc.Position + vec3(0.0f, 0.3f, 0.0f) + MathHelper::RotateVector(forward, vec3(0.0f, angle, 0.0f)) * blow.reach;

	const vec3 from = hasPreviousTip ? previousTip : tip;
	previousTip = tip;
	hasPreviousTip = true;

	if (hitDone) return;

	const auto hit = Physics::SphereTrace(from, tip, blow.radius, BodyType::GroupHitTest, {}, { &npc });
	if (hit.hasHit == false || hit.entity == nullptr || hit.entity->Id != targetId) return;

	hitDone = true;
	Land(npc, hit.shapePosition, hit.hitboxName);
}

// The blade reaches the target: a parry staggers the attacker, a block stops the blow unless it is one that goes through, and
// the rest is damage (queued: it is applied on the main thread).
void NpcMelee::Land(NpcBase& npc, const vec3& point, const std::string& bone)
{
	const NpcMeleeAttack& blow = *attack;

	Entity* target = Level::Current->FindEntityWithId(targetId);
	if (target == nullptr) return;

	const vec3 forward = MathHelper::GetForwardVector(npc.mesh->Rotation);

	if (blow.parryable && NpcHelper::CheckParry(forward, target))
	{
		++stats.parried;
		parried = true;
		return;
	}

	if (blow.breaksBlock == false && NpcHelper::CheckBlock(forward, target))
	{
		++stats.blockedByTarget;
		return;
	}

	++stats.hits;

	const vec3 away = MathHelper::Normalized(MathHelper::XZ(target->Position - npc.Position));
	const vec3 knockback = blow.knockback > 0.0f ? away * blow.knockback + vec3(0.0f, blow.lift, 0.0f) : vec3(0.0f);

	npc.QueueMeleeHit(targetId, blow.damage, point, MathHelper::FastNormalize(point - npc.Position), bone, knockback);
}

NpcMelee::Block NpcMelee::TryBlock(float damage)
{
	if (guarding == false) return Block::None;

	++stats.blockedHits;

	if (damage >= profile->melee.heavyDamage || ++blockedInGuard >= profile->melee.blocksToBreak)
	{
		guarding = false;
		blockedInGuard = 0;
		++stats.guardBreaks;
		return Block::Broken;
	}

	return Block::Blocked;
}
