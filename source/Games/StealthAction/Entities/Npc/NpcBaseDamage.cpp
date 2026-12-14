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

// A blade that arrives from the front while the guard is up is stopped; the third one, or one heavy blow, breaks the guard and
// the NPC falters (17.8). Everything else goes to the body.
void NpcBase::OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{
	hitPain = NpcPainLevel::None;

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
					broken.pain = NpcPainLevel::Falter;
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

	hitPain = pain.Hit(profile.pain, Damage, Time::GameTime);

	PendingHit hit;
	hit.pain = hitPain;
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

		if (hit.pain != NpcPainLevel::None)
			StartPain(hit.pain, now);
	}
}

// The reaction to a hit (17.8): a flinch never cancels a committed swing; a falter or worse drops the action; a knockdown is the
// ragdoll, which the hit itself started on the main thread. Several reactions: the longest one stands.
void NpcBase::StartPain(NpcPainLevel level, double now)
{
	if (level == NpcPainLevel::Flinch && body.Melee().Committed()) return;

	if (level >= NpcPainLevel::Falter)
		body.Melee().Cancel(*this);

	painStats.last = level;
	painStats.lastTime = now;

	switch (level)
	{
	case NpcPainLevel::Flinch: ++painStats.flinches; break;
	case NpcPainLevel::Falter: ++painStats.falters; break;
	case NpcPainLevel::Stagger: ++painStats.staggers; break;
	default: ++painStats.knockdowns; break;
	}

	const double until = now + NpcPain::Duration(profile.pain, level);
	if (until > painUntil)
	{
		painUntil = until;
		painLevel = level;
	}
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
