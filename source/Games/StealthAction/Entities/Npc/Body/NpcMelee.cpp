#include "NpcMelee.h"

#include "NpcBody.h"

#include "../NpcBase.h"
#include "../../Enemy/Enemies/NpcHelper.h"
#include "../../Player/Player.hpp"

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

	// The blow is committed (no more turning) this long before it lands.
	constexpr float CommitLead = 0.18f;

	// Half the window the blade can land in round the clip's hit event, and what is left after it when the clip cannot be measured.
	constexpr float ActiveHalf = 0.1f;
	constexpr float FallbackRecovery = 0.75f;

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
	TimeTheBlow(npc);

	++stats.attacks;
	stats.lastStart = now;
	stats.yawDriftAfterCommit = 0.0f;
}

// The blow keeps to its clip, played at its own speed: the blade lands on the clip's hit frame (the first event named attack_...),
// or between attack_start and attack_end when the clip marks both (the dog's bite); it commits a moment before and is over when
// the clip is. A clip with no such event lands at the attack's `hit`.
void NpcMelee::TimeTheBlow(NpcBase& npc)
{
	float hitAt = attack->hit;
	activeFrom = hitAt - ActiveHalf;
	activeTo = hitAt + ActiveHalf;

	const AnimationData* clip = npc.ActionClipData();
	const AnimationEvent* first = nullptr;
	const AnimationEvent* start = nullptr;
	const AnimationEvent* end = nullptr;
	if (clip != nullptr)
	{
		for (const AnimationEvent& event : clip->animationEvents)
		{
			if (event.eventName == "attack_start") start = &event;
			else if (event.eventName == "attack_end") end = &event;
			else if (event.eventName.rfind("attack_", 0) == 0 && (first == nullptr || event.time < first->time)) first = &event;
		}
	}

	if (start != nullptr && end != nullptr && end->time > start->time)
	{
		hitAt = start->time;
		activeFrom = start->time;
		activeTo = end->time;
	}
	else if (first != nullptr)
	{
		hitAt = first->time;
		activeFrom = hitAt - ActiveHalf;
		activeTo = hitAt + ActiveHalf;
	}
#ifndef DISTRIBUTION
	else
	{
		static bool warned = false;
		if (warned == false)
		{
			warned = true;
			Logger::Log("NPC " + npc.Name + ": the clip " + attack->clip + " has no attack event, the blow lands at its `hit` time");
		}
	}
#endif

	commitAt = std::max(0.0f, hitAt - CommitLead);
	activeFrom = std::max(commitAt, activeFrom);

	const float clipLength = npc.GetActionAnimationRemainingTime();
	endAt = clipLength > activeTo ? clipLength : activeTo + FallbackRecovery;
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

	const float elapsed = static_cast<float>(now - startedAt);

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

// The blade reaches the target: a parry stuns the attacker, a block stops the blow unless it is one that goes through, and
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

	if (damage >= profile->melee.guardBreakDamage || ++blockedInGuard >= profile->melee.blocksToBreak)
	{
		guarding = false;
		blockedInGuard = 0;
		++stats.guardBreaks;
		return Block::Broken;
	}

	return Block::Blocked;
}
