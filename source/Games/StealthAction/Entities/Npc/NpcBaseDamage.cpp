#include "NpcBase.h"

#include "../Player/Player.hpp"
#include "Combat/CombatCoordinator.h"
#include "Detection/NpcSounds.h"

#include <algorithm>

namespace
{
	// What a hit of this kind of weapon leaves a body dead of (the weapon entity is what the hit says it was).
	NpcBodyCause CauseOf(const Entity* weapon)
	{
		if (weapon == nullptr) return NpcBodyCause::Unknown;

		const std::string& name = weapon->ClassName;
		if (name == "explosion") return NpcBodyCause::Explosion;
		if (name.rfind("molotov", 0) == 0) return NpcBodyCause::Fire;
		if (name == "bullet") return NpcBodyCause::Gun;
		if (name.rfind("weapon_", 0) == 0) return NpcBodyCause::Blade;
		return NpcBodyCause::Unknown;
	}
}

namespace
{
	// A scratch is no reaction.
	constexpr float PainDamage = 3.0f;

	// The stun when the clip cannot be measured (none by that name on the model).
	constexpr float StunFallbackTime = 1.0f;

	// What a bullet or a blast does to the standing body, and how hard a blast throws the whole NPC.
	constexpr float ReactionImpulseBase = 4.0f;        // N*s of any such hit...
	constexpr float ReactionFullDamage = 10.0f;        // ...of at least this damage, a pellet has less
	constexpr float ReactionImpulsePerDamage = 0.35f;  // N*s more per point of damage
	constexpr float ExplosionPushPerDamage = 0.06f;    // m/s per point of damage
	constexpr float ExplosionPushMax = 6.0f;           // m/s
}

void NpcBase::OnReactionHit(const std::string& bone, vec3 point, vec3 direction, float damage, Entity* weapon)
{
	if (!reaction || dead) return;

	// Blades, fire and the rest keep their animations.
	const NpcBodyCause cause = CauseOf(weapon);
	if (cause != NpcBodyCause::Gun && cause != NpcBodyCause::Explosion) return;
	if (glm::length(direction) < 0.001f) return;

	const vec3 along = glm::normalize(direction);
	reaction->Hit({ bone, point, along * (ReactionImpulseBase * std::min(1.0f, damage / ReactionFullDamage) + damage * ReactionImpulsePerDamage) });

	if (cause == NpcBodyCause::Explosion && glm::length(MathHelper::XZ(along)) > 0.001f)
		reaction->Push(glm::normalize(MathHelper::XZ(along)) * std::min(ExplosionPushMax, damage * ExplosionPushPerDamage));
}

// The AI takes a lost balance as a knockdown.
void NpcBase::OnBalanceLost(const FallRequest& fall)
{
	PendingHit down;
	down.knockdown = true;
	std::lock_guard<std::mutex> lock(hitMutex);
	pendingHits.push_back(std::move(down));
}

// A blade that arrives from the front while the guard is up is stopped; the third one, or one heavy blow, breaks the guard and
// the NPC is stunned (17.8). Everything else goes to the body.
void NpcBase::OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{
	if (dead == false && DamageCauser != nullptr && CauseOf(Weapon) == NpcBodyCause::Blade && body.Melee().Guarding())
	{
		const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(mesh->Rotation));
		const vec3 toCauser = MathHelper::XZ(DamageCauser->Position - Position);

		if (glm::length(toCauser) > 0.01f
			&& glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(forward), glm::normalize(toCauser)), -1.0f, 1.0f))) <= profile.melee.blockAngle)
		{
			const NpcMelee::Block block = body.Melee().TryBlock(Damage);

			if (block != NpcMelee::Block::None)
			{
				if (block == NpcMelee::Block::Broken)
				{
					PendingHit broken;
					broken.stun = true;
					broken.attackerId = DamageCauser->Id;
					broken.origin = DamageCauser->Position;

					std::lock_guard<std::mutex> lock(hitMutex);
					pendingHits.push_back(std::move(broken));
				}
				return;
			}
		}
	}

	BodyOnPointDamage(Damage, Point, Direction, bone, DamageCauser, Weapon);
}
void NpcBase::OnDamage(float Damage, Entity* DamageCauser, Entity* Weapon)
{
	lastDamageCause = CauseOf(Weapon);

	// A kill by the player is a crime of his (15.4).
	if (const Player* player = dynamic_cast<const Player*>(DamageCauser))
		killerId = player->Id;

	BodyOnDamage(Damage, DamageCauser, Weapon);

	if (dead)
	{
		AnnounceDeath();
		return;
	}

	// What a bullet does is up to the body reaction, or the ragdoll of a heavy one (KnocksDown); a blade, a blast or a blow stuns.
	PendingHit hit;
	hit.stun = lastDamageCause != NpcBodyCause::Gun && Damage >= PainDamage;
	hit.amount = Damage;
	hit.attackerId = DamageCauser ? DamageCauser->Id : std::string();
	hit.origin = DamageCauser ? DamageCauser->Position : Position;

	std::lock_guard<std::mutex> lock(hitMutex);
	pendingHits.push_back(std::move(hit));
}

// A bullet passed close: the same as a hit that did no damage (its shooter is the one to look for).
void NpcBase::OnNearMiss(Entity* shooter)
{
	if (dead || shooter == nullptr) return;

	PendingHit hit;
	hit.attackerId = shooter->Id;
	hit.origin = shooter->Position;

	std::lock_guard<std::mutex> lock(hitMutex);
	pendingHits.push_back(std::move(hit));
}
void NpcBase::TakeHits(double now)
{
	std::vector<PendingHit> hits;
	{
		std::lock_guard<std::mutex> lock(hitMutex);
		hits.swap(pendingHits);
	}

	for (const PendingHit& hit : hits)
	{
		if (hit.attackerId.empty() == false || hit.amount > 0.0f)
			mind.OnDamaged(hit.amount, hit.attackerId, hit.origin, now);

		if (hit.knockdown)
		{
			++painStats.knockdowns;
			painStats.lastTime = now;
		}
		else if (hit.stun)
		{
			StartPain(now);
		}
	}
}

// The one reaction to a hit (17.8): the action is dropped and the stun clip plays whole. A hit while it plays does not start it
// again. A knockdown is the ragdoll instead, which the hit itself started on the main thread.
void NpcBase::StartPain(double now)
{
	if (IsKnockedDown()) return;

	body.Melee().Cancel(*this);

	++painStats.stuns;
	painStats.lastTime = now;

	if (now >= painUntil)
	{
		painUntil = now + StunFallbackTime;
		painClipPending = true;
	}
}

// Right after the body started the stun clip: the pain lasts as long as the clip does.
void NpcBase::MeasurePainClip(double now)
{
	painClipPending = false;

	const float remaining = GetActionAnimationRemainingTime();
	if (remaining > 0.0f)
	{
		painUntil = now + remaining;
		return;
	}

#ifndef DISTRIBUTION
	static bool warned = false;
	if (warned == false)
	{
		warned = true;
		Logger::Log("NPC " + Name + " has no stun clip: the pain lasts " + std::to_string(StunFallbackTime) + " s");
	}
#endif
}

// ── Bodies (13.1) ───────────────────────────────────────────────────────────────────────────────────────────────
NpcBodyInfo NpcBase::GetBodyInfo() const
{
	NpcBodyInfo info;
	info.hidden = bodyHidden;

	if (dead)
	{
		info.state = NpcBodyState::Dead;
		info.cause = deathCause;
		info.since = deathTime;
	}
	else if (unconscious)
	{
		info.state = NpcBodyState::Unconscious;
		info.since = unconsciousSince;
	}
	else
	{
		info.state = NpcBodyState::Alive;
	}

	return info;
}

// The first time the NPC is seen dead, from whatever killed it: the time, the cause, and the thud (6 m, it may be heard).
void NpcBase::AnnounceDeath()
{
	if (deathTime >= 0.0) return;

	deathTime = Time::GameTime;
	deathCause = lastDamageCause;
	unconscious = false;

	NpcSounds::Emit(NpcSoundType::BodyFall, Position, "fall:" + Id);

	// Killed by a player: a crime, seen by whoever was looking at him (15.4).
	if (killerId.empty() == false)
		CombatCoordinator::Ensure().CommitCrime("murder", killerId, Id, Position);
}
void NpcBase::KnockOut()
{
	if (dead || unconscious) return;

	unconscious = true;
	unconsciousSince = Time::GameTime;
	wakeAt = unconsciousSince + NpcPerceptionTuning::Get().bodies.wakeTime;

	StartStunnedRagdoll();
	NpcSounds::Emit(NpcSoundType::BodyFall, Position, "fall:" + Id);
}
void NpcBase::WakeUp()
{
	if (dead || unconscious == false) return;

	unconscious = false;
	wokenPending = true;

	// The ragdoll holds as long as the delay of the stun runs: let it go, and the NPC stands up.
	stunnedRagdollDelay.AddDelay(0.0);
}
void NpcBase::Kill(NpcBodyCause cause, const Entity* culprit)
{
	if (dead) return;

	lastDamageCause = cause;
	if (dynamic_cast<const Player*>(culprit) != nullptr)
		killerId = culprit->Id;
	BodyOnDamage(Health + 1.0f, nullptr, nullptr);
	AnnounceDeath();
}

// While the NPC is out cold the ragdoll is kept down, and the timer wakes it (a woken NPC is told on its own thread).
void NpcBase::UpdateUnconscious(double now)
{
	if (unconscious == false) return;

	if (now >= wakeAt)
	{
		unconscious = false;
		wokenPending = true;
		stunnedRagdollDelay.AddDelay(0.0);
		return;
	}

	stunnedRagdollDelay.AddDelay(1.0);
}
