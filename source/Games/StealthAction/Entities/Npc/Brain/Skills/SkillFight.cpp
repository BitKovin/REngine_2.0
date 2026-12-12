#include "SkillFight.h"

#include "../../Npc.h"
#include "../../NpcBase.h"
#include "../../Director/NpcDirector.h"
#include "../../Spatial/PostQuery.h"
#include "../../../Player/Player.hpp"

#include <Level.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <RandomHelper.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	float Random(float min, float max)
	{
		return min + (max - min) * RandomHelper::RandomFloat();
	}

	// A bullet and a thrown stick leave along the look (9.2): the head is within this many degrees of the aim point when one leaves, as the body
	// is within the profile's `fireFacingAngle`.
	constexpr float FireGazeAngle = 15.0f;
}

// Whether `shooter` is outside what the player looks at: more than `halfAngle` degrees off the way the camera points.
bool FightSkill::OutsideView(const Entity& target, const vec3& shooter, float halfAngle)
{
	const Player* player = dynamic_cast<const Player*>(&target);
	if (player == nullptr) return false;

	const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(vec3(0.0f, player->cameraRotation.y, 0.0f)));
	const vec3 toShooter = MathHelper::XZ(shooter - player->Position);

	if (glm::length(forward) < 0.01f || glm::length(toShooter) < 0.01f) return false;

	const float cosine = glm::dot(glm::normalize(forward), glm::normalize(toShooter));
	return glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f))) > halfAngle;
}

float FightSkill::Want(const NpcContext& context) const
{
	if (context.profile.fight.shoots == false) return 0.0f;

	NpcOrder order;
	std::string subject;

	if (NpcDirector::FindOrder(context.npc.Id, SituationKind::Combat, order, subject))
	{
		// The bell is the job (RaiseAlarmSkill); one that has been let go of a fight with no target in sight goes with the chase
		// as soon as the search situation has orders for it (below the chase and search skills).
		if (order.role == NpcRole::AlarmRunner || order.role == NpcRole::MeleeAttacker) return 0.0f;
		if (order.role == NpcRole::Released) return 45.0f;
		return 70.0f;
	}

	// A frame or two between seeing the hostile and the situation existing.
	return context.mind.SeesHostile() ? 70.0f : 0.0f;
}

void FightSkill::Stop(NpcContext& context)
{
	stats.throwing = false;
	stats.ducked = false;
	stats.aimingUp = false;
	stats.reloading = false;
	stats.backingOff = false;
	stats.sprinting = false;
	checkArrivedAt = -1.0;
	duckUntil = 0.0;
	crouching = false;
	mode = "idle";
}

// A new sighting (after it was out of view for a while): the reaction, the aim-up tell and the miss of the first shot come again.
void FightSkill::NewAcquisition(const NpcContext& context)
{
	acquired = false;
	aimStartedAt = -1.0;
	shotsSinceAcquire = 0;
	firstShotTimed = false;
	burstLeft = 0;
	burstPauseUntil = context.now;
	reactUntil = context.now + context.profile.fight.reactTime;
	stats.acquiredAt = context.now;
}

// The hostile is on top of the gunman: it kicks when it is close enough and gives ground otherwise, slow to bring the gun
// up again (17.7). False when it can do neither (a wall at its back and the kick not ready): it fights where it stands.
bool FightSkill::GiveGround(NpcContext& context, const std::string& subject, const vec3& threat, float distance, bool continuing)
{
	const NpcFightTuning& fight = context.profile.fight;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	intent.weapon = NpcWeaponState::Ready;

	if (context.body.Melee().Busy())
	{
		mode = "shove";
		return true;
	}

	if (distance < fight.shoveDistance && context.body.Melee().Ready("kick", context.now))
	{
		intent.attack = "kick";
		intent.attackTarget = subject;
		intent.FaceEntity(subject);
		++stats.shoves;
		acquired = false;
		aimStartedAt = -1.0;
		burstLeft = 0;
		mode = "shove";
		return true;
	}

	vec3 ground;
	if (PostQuery::GroundAway(npc.Position, threat, fight.backOffStep, ground) == false)
		return false;

	if (continuing == false)
		++stats.backOffs;

	intent.move = true;
	intent.destination = ground;
	intent.acceptRadius = 0.6f;
	intent.gait = NpcGait::Walk;
	intent.speed = fight.backOffSpeed;
	intent.FaceEntity(subject);
	intent.facingHolds = true; // it backs off with its face on the hostile, not its back

	stats.backingOff = true;
	acquired = false;
	aimStartedAt = -1.0;
	burstLeft = 0;
	mode = "back off";
	return true;
}

// The chance a token holder shot is aimed to hit (17.5): what its training gives, by how the target moves and how well it
// can be seen, how far it is, and nothing at all from outside the view of a player target. `offscreen` says the shooter was outside
// the view.
float FightSkill::HitChance(const NpcContext& context, const std::string& subject, float distance, bool& offscreen) const
{
	const NpcFightTuning& fight = context.profile.fight;
	const NpcFactionTraits& traits = NpcFactionTable::TraitsOf(context.npc.GetFractionTag());

	offscreen = false;

	TargetMotion motion = TargetMotion::Walk;
	float visibility = 1.0f;
	if (context.mind.SeenState(subject, motion, visibility) == false) return 0.0f;

	float chance = NpcByTrait(fight.accuracy, traits.training) * NpcDifficulty::Get().lethality * visibility;

	switch (motion)
	{
	case TargetMotion::Run: chance *= fight.runningFactor; break;
	case TargetMotion::Walk:
	case TargetMotion::CrouchWalk: chance *= fight.walkingFactor; break;
	default: break;
	}

	if (context.mind.Morale() == NpcMorale::Shaken)
		chance *= fight.shakenAccuracy;

	const float falloff = std::clamp((distance - fight.falloffNear) / std::max(0.1f, fight.falloffFar - fight.falloffNear), 0.0f, 1.0f);
	chance *= glm::mix(1.0f, fight.falloffMin, falloff);

	// Only a player's view is a rule of fairness (17.5): another person that fights back is shot at from anywhere.
	if (const Player* target = dynamic_cast<const Player*>(Level::Current->FindEntityWithId(subject)))
		offscreen = OutsideView(*target, context.npc.Position, fight.offscreenAngle);

	return offscreen ? 0.0f : std::clamp(chance, 0.0f, 1.0f);
}

// Whether the world is between the gun and `aimPoint`: a bullet's width of it stops it more than `lineTolerance` short of the point
// (the target's own cover at its feet is no block, a wall top that the line only just clears is one: the shots scatter).
bool FightSkill::LineBlocked(const NpcFightTuning& fight, const vec3& muzzle, const vec3& aimPoint)
{
	const auto block = Physics::SphereTrace(muzzle, aimPoint, fight.lineRadius, BodyType::World);
	return block.hasHit && glm::distance(block.position, aimPoint) > fight.lineTolerance;
}

// One shot of a burst at a target in view. Returns whether it was fired.
bool FightSkill::Shoot(NpcContext& context, const NpcOrder& order, const std::string& subject, float distance)
{
	const NpcFightTuning& fight = context.profile.fight;
	const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
	const NpcFactionTraits& traits = NpcFactionTable::TraitsOf(context.npc.GetFractionTag());
	const NpcDifficultyLevel& difficulty = NpcDifficulty::Get();
	const double now = context.now;

	Entity* target = Level::Current->FindEntityWithId(subject);
	if (target == nullptr) return false;

	if (burstLeft <= 0)
	{
		if (now < burstPauseUntil) return false;

		burstLeft = NpcByTrait(fight.burstShots, traits.aggression);
		nextShotAt = now;
	}

	if (now < nextShotAt) return false;

	// A wall between the gun and the target is no line of fire, whatever the eyes see over it: no shot, and the situation hears of it when
	// it stays so (another post, then a check: the shooter walks up on the target, 17.7). The walk up is the check role's (Update).
	const vec3 aimPoint = context.npc.AimPointAt(*target, fight.gun.bulletSpeed);

	// The gun fires only with the body turned to the aim point (9.2): a shot that is held waits for the turn and is no shot.
	if (context.body.FacingError(aimPoint) > fight.fireFacingAngle)
	{
		++stats.shotsHeldForTurn;
		return false;
	}

	// The bullet leaves along the look, so the head is on the aim point as well: a shot waits for the head as it waits for the body.
	if (context.body.GazeError(aimPoint) > FireGazeAngle)
	{
		++stats.shotsHeldForTurn;
		return false;
	}

	if (LineBlocked(fight, context.npc.MuzzlePosition(), aimPoint))
	{
		if (order.role == NpcRole::Checker) return false;

		if (shotBlockedSince < 0.0) shotBlockedSince = now;
		if (now - shotBlockedSince > fight.blockedAfter)
		{
			shotBlockedSince = -1.0;
			++stats.blockedReports;
			context.mind.Request(NpcRequestType::Progress, SituationKind::Combat, subject, NpcProgress::Blocked);
		}
		return false;
	}

	shotBlockedSince = -1.0;

	// The fairness rules are the player's (17.5): only a token holder aims to hit him, the rest pressure with near misses, and all of them
	// together do only so much damage a second. Another person that fights back is shot at as well as it can be, with no ration.
	const bool fairness = dynamic_cast<const Player*>(target) != nullptr;
	const bool token = fairness == false || order.role == NpcRole::Shooter;

	bool offscreen = false;
	float chance = token ? HitChance(context, subject, distance, offscreen) : 0.0f;

	if (offscreen)
		++stats.offscreenShots;

	// The first shot of a sighting is the warning shot.
	if (shotsSinceAcquire == 0)
		chance = 0.0f;

	// The damage cap: what all the shooters together may do to a player in a second, shared between the token holders.
	if (now - damageWindowStart >= 1.0)
	{
		damageWindowStart = now;
		damageInWindow = 0.0f;
	}

	const float tokens = static_cast<float>(std::max(1, combat.accurateShooters + difficulty.extraShooters));
	const float share = combat.damagePerSecond * difficulty.lethality / tokens;

	if (fairness && damageInWindow + fight.gun.bulletDamage > share)
		chance = 0.0f;

	const bool hit = chance > 0.0f && RandomHelper::RandomFloat() < chance;

	if (chance > 0.0f)
	{
		++stats.hitRolls;
		stats.lastHitChance = chance;

		TargetMotion motion = TargetMotion::Walk;
		float visibility = 1.0f;
		context.mind.SeenState(subject, motion, visibility);
		stats.lastHitMotion = static_cast<int>(motion);

		if (token == false) ++stats.hitRollsWithoutToken;
		if (offscreen) ++stats.hitRollsOffscreen;
		if (shotsSinceAcquire == 0) ++stats.hitRollsFirstShot;
	}

	if (hit)
		damageInWindow += fight.gun.bulletDamage;

	// A perfect shot goes to the target itself (led by how it moves).
	Fire(context, aimPoint, hit);

	++stats.shots;
	++shotsSinceAcquire;
	stats.lastShotTime = now;

	if (gun.Reloading()) ++stats.shotsWhileReloading;

	if (firstShotTimed == false)
	{
		firstShotTimed = true;
		stats.firstShotAfterAcquire = now - stats.acquiredAt;
	}

	--burstLeft;
	nextShotAt = now + fight.shotInterval;

	if (burstLeft <= 0)
		burstPauseUntil = now + NpcByTrait(fight.burstPause, traits.aggression) / std::max(0.1f, difficulty.aggression);

	return true;
}

// A crouch behind cover begins: it is held for a random time of `fight.duckTime`, and the next burst waits for it (17.7).
void FightSkill::StartDuck(const NpcContext& context)
{
	const NpcFightTuning& fight = context.profile.fight;

	duckUntil = context.now + Random(fight.duckTime[0], fight.duckTime[1]);
	burstPauseUntil = std::max(burstPauseUntil, duckUntil);
	burstLeft = 0;
}

// One bullet: the gun fires it and the shot is heard (the sound is queued for the main thread, where sounds are emitted).
void FightSkill::Fire(NpcContext& context, const vec3& aimPoint, bool hit)
{
	stats.worstShotFacing = std::max(stats.worstShotFacing, context.body.FacingError(aimPoint));
	stats.worstShotGaze = std::max(stats.worstShotGaze, context.body.GazeError(aimPoint));
	gun.Fire(context.npc, context.profile.fight.gun, aimPoint, hit);
	static_cast<Npc&>(context.npc).QueueGunshot();
}

// The launch velocity of a lob at the throw speed that lands on `target` from `from`: the low arc when it clears the world, else
// the high one. False when it is out of reach or both arcs hit something.
bool FightSkill::SolveLob(const NpcThrowTuning& tuning, const vec3& from, const vec3& target, vec3& velocity)
{
	const float gravity = 9.81f;

	vec3 flat = MathHelper::XZ(target - from);
	const float distance = glm::length(flat);
	if (distance < 0.5f) return false;
	flat /= distance;

	const float height = target.y - from.y;
	const float speedSquared = tuning.speed * tuning.speed;
	const float discriminant = speedSquared * speedSquared - gravity * (gravity * distance * distance + 2.0f * height * speedSquared);
	if (discriminant < 0.0f) return false;

	for (const float sign : { -1.0f, 1.0f })
	{
		const float angle = std::atan((speedSquared + sign * std::sqrt(discriminant)) / (gravity * distance));
		velocity = flat * (tuning.speed * std::cos(angle)) + vec3(0.0f, tuning.speed * std::sin(angle), 0.0f);

		const float flight = distance / (tuning.speed * std::cos(angle));
		vec3 previous = from;
		bool clear = true;

		for (float time = 0.1f; time < flight * 0.9f && clear; time += 0.1f)
		{
			const vec3 point = from + velocity * time - vec3(0.0f, 0.5f * gravity * time * time, 0.0f);
			clear = Physics::SphereTrace(previous, point, tuning.lobRadius, BodyType::World).hasHit == false;
			previous = point;
		}

		if (clear) return true;
	}

	return false;
}

// The thrower (17.7): in range of the place the target is believed to be, with a lob that clears the world, it says so, stands
// for the wind-up and lets go. False while it is not in a place to throw from (the fight goes on and the situation moves it).
bool FightSkill::Throw(NpcContext& context, const std::string& subject, const vec3& believed)
{
	const NpcThrowTuning& tuning = context.profile.fight.throwing;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;
	const double now = context.now;

	if (stats.throwStock < 0)
		stats.throwStock = tuning.stock;

	const vec3 hand = npc.Position + vec3(0.0f, tuning.handHeight, 0.0f);
	vec3 velocity;

	if (stats.throwing == false)
	{
		const float distance = Flat(npc.Position, believed);
		const bool possible = stats.throwStock > 0 && distance >= tuning.minRange && distance <= tuning.maxRange && SolveLob(tuning, hand, believed, velocity);

		if (possible == false)
		{
			// No lob from here: a moment later the situation is asked for another place.
			if (distance >= tuning.minRange && distance <= tuning.maxRange)
			{
				if (throwBlockedSince < 0.0) throwBlockedSince = now;
				if (now - throwBlockedSince > 1.5)
				{
					throwBlockedSince = -1.0;
					context.mind.Request(NpcRequestType::Progress, SituationKind::Combat, subject, NpcProgress::Reposition);
				}
			}
			return false;
		}

		throwBlockedSince = -1.0;
		stats.throwing = true;
		throwEndsAt = now + tuning.windup;
		context.mind.Bark("grenade");
	}

	mode = "throw";
	intent.throwing = true;
	intent.weapon = NpcWeaponState::Ready;
	intent.FacePosition(believed); // a lob at a place
	intent.hasGaze = true;
	intent.gazePoint = believed;
	intent.glanceAllowed = false;

	if (now < throwEndsAt) return true;

	// The stick leaves only with the body turned to the place, and the head on it (9.2): a throw that is due waits for both.
	if (context.body.FacingError(believed) > context.profile.fight.fireFacingAngle || context.body.GazeError(believed) > FireGazeAngle)
	{
		++stats.shotsHeldForTurn;
		return true;
	}

	stats.throwing = false;

	// Let go: the same lob, worked out again from where the hand is now.
	if (SolveLob(tuning, hand, believed, velocity))
	{
		stats.worstShotFacing = std::max(stats.worstShotFacing, context.body.FacingError(believed));
		stats.worstShotGaze = std::max(stats.worstShotGaze, context.body.GazeError(believed));
		static_cast<Npc&>(npc).QueueThrow(hand, velocity, tuning.fuse);
		--stats.throwStock;
		++stats.throws;
		stats.lastThrowTime = now;
	}

	context.mind.Request(NpcRequestType::Progress, SituationKind::Combat, subject, NpcProgress::Threw);
	return true;
}

// A near miss at the place a target that hid was last seen: it keeps its head down (17.7). Held back when the world would
// swallow the bullet far short of the place.
void FightSkill::Suppress(NpcContext& context, const vec3& place)
{
	const NpcFightTuning& fight = context.profile.fight;

	if (context.now < nextSuppressAt) return;

	// Held for the turn as well, and for the head the bullet leaves along (9.2).
	if (context.body.FacingError(place) > fight.fireFacingAngle || context.body.GazeError(place) > FireGazeAngle)
	{
		++stats.shotsHeldForTurn;
		return;
	}

	const auto block = Physics::LineTrace(context.body.EyePosition(), place, BodyType::World);
	if (block.hasHit && glm::distance(block.position, place) > fight.suppressMaxBlock) return;

	nextSuppressAt = context.now + fight.suppressInterval;

	Fire(context, place, false);

	++stats.shots;
	++stats.suppressShots;
	stats.lastShotTime = context.now;
}

void FightSkill::Update(NpcContext& context)
{
	const NpcFightTuning& fight = context.profile.fight;
	const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
	NpcMind& mind = context.mind;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;
	const double now = context.now;

	NpcOrder order;
	std::string subject;
	const bool ordered = NpcDirector::FindOrder(npc.Id, SituationKind::Combat, order, subject);

	if (ordered == false)
	{
		const NpcConcern* top = mind.TopConcern();
		if (top == nullptr) return;
		subject = top->subject;
	}

	const NpcRecord* record = mind.memory.Find(subject, NpcRecordKind::Person);
	if (record == nullptr) return;

	const NpcFactionTraits& traits = NpcFactionTable::TraitsOf(context.npc.GetFractionTag());

	const bool sees = mind.Sees(subject);
	const vec3 believed = record->position;
	const float distance = Flat(npc.Position, believed);
	const float speed = glm::length(MathHelper::XZ(npc.GetControllerVelocity()));

	// The gun: a magazine that runs dry is reloaded in the open, said aloud, with the gun lowered for as long as it takes.
	if (gun.Tick(fight.gun, true, now))
	{
		mind.Bark("reloading");
		++stats.reloads;
		stats.reloadStartedAt = now;
	}

	if (stats.reloading && gun.Reloading() == false)
		stats.reloadEndedAt = now;
	stats.reloading = gun.Reloading();

	if (order.role != lastRole)
	{
		if (order.role == NpcRole::Flanker)
			mind.Bark("flank");

		look.Reset();
		checkArrivedAt = -1.0;
		checkReported = false;
		lastRole = order.role;
	}

	const bool checking = order.role == NpcRole::Checker;

	// A new sighting, or the same one going on.
	if (sees)
	{
		if (seenBefore == false || now - lastSeenAt > fight.reacquireAfter)
			NewAcquisition(context);

		seenBefore = true;
		lastSeenAt = now;
	}

	// What the last frame did: only a change from standing to crouched starts a hold, and anything that takes the body (below) ends it.
	const bool wasCrouching = crouching;
	crouching = false;

	// A hit is a reason to move (17.7): the situation picks another post.
	if (mind.LastHurtTime() > lastHurtHandled)
	{
		lastHurtHandled = mind.LastHurtTime();
		duckUntil = 0.0;
		++stats.repositions;

		if (ordered)
			mind.Request(NpcRequestType::Progress, SituationKind::Combat, subject, NpcProgress::Reposition);
	}

	// A dodge out of the player's aim, or the throw of a stick of dynamite, takes the body for a moment.
	if (dodge.Update(context, subject, sees))
	{
		stats.dodges = dodge.Count();
		duckUntil = 0.0;
		return;
	}

	if (order.role == NpcRole::Thrower && Throw(context, subject, believed))
		return;

	const bool wasBackingOff = stats.backingOff;
	stats.sprinting = false;
	stats.aimingUp = false;
	stats.backingOff = false;

	// The body faces the target while it sees it (and stands or walks: a run faces its way, below); the head is on where it is believed to be, the
	// fight has no glances.
	if (sees)
		intent.FaceEntity(subject);
	intent.hasGaze = true;
	intent.gazePoint = believed;
	intent.glanceAllowed = false;
	intent.weapon = NpcWeaponState::Ready;

	mode = "hold";

	// Caught up close: kick it, or give ground. The checker walking up on its target has come for the kick.
	if (sees && distance < (checking ? fight.shoveDistance : fight.backOffDistance))
	{
		if (GiveGround(context, subject, believed, distance, wasBackingOff))
		{
			stats.ducked = false;
			duckUntil = 0.0;
			return;
		}
	}

	// Where to stand: the post the situation gave, else toward the place the target is believed to be.
	vec3 destination = believed;
	float accept = sees ? fight.maxRange * 0.9f : fight.minRange;
	bool hasDestination = sees == false || distance > fight.maxRange;

	if (ordered && order.hasDestination)
	{
		destination = order.destination;
		accept = fight.arriveRadius;
		hasDestination = true;
	}

	// The check (17.7): to the post the situation chose (a clear line to the target's place, round its cover); with none, to the place itself,
	// and up on a target in view for as long as the gun has no line to it.
	if (checking && (ordered == false || order.hasDestination == false))
	{
		destination = believed;

		if (sees)
		{
			Entity* target = Level::Current->FindEntityWithId(subject);
			accept = fight.shoveDistance;
			hasDestination = target != nullptr && (order.closeIn ? distance > fight.shoveDistance : LineBlocked(fight, npc.MuzzlePosition(), npc.AimPointAt(*target, fight.gun.bulletSpeed)));
		}
		else
		{
			accept = fight.arriveRadius;
			hasDestination = true;
		}
	}

	const float toDestination = Flat(npc.Position, destination);
	const bool atPost = hasDestination == false || toDestination <= accept + 0.3f;

	// The duck (17.7): a crouch is held for `fight.duckTime` whatever the target does, so it reads as taking cover and not as a flicker. It starts at a
	// duck between bursts or at the post with the target out of view, and ends early only with a reason that moves the body (a hit, a dodge, a shove,
	// a post that is gone or must be walked to, a reload). No shot comes from it: the pause between bursts is held to its end.
	const bool holding = duckUntil > now;
	if (holding && (order.cover == false || atPost == false || gun.Reloading()))
		duckUntil = 0.0;

	if (duckUntil <= now && wasCrouching == false && order.cover && atPost && gun.Reloading() == false && burstLeft <= 0 && now < burstPauseUntil)
		StartDuck(context);

	// The hold is over: the aim-up tell of coming up from cover plays again.
	if (holding && duckUntil <= now)
		aimStartedAt = -1.0;

	stats.ducked = now < duckUntil;

	if (atPost == false)
	{
		const bool sprint = order.role == NpcRole::Flanker || checking || toDestination > fight.sprintDistance;

		intent.move = true;
		intent.destination = destination;
		intent.acceptRadius = std::max(0.4f, accept * 0.8f);
		intent.gait = sprint ? NpcGait::Run : NpcGait::Walk;
		intent.speed = sprint ? 0.0f : fight.postSpeed;

		stats.sprinting = sprint;

		mode = checking ? (sees ? "walk up" : "check") : (sprint ? "sprint to post" : "walk to post");
	}

	// Running, or still at a run's pace after the sprint ended: the legs go on forward, so the body faces its way (and the gun stays down).
	const bool running = stats.sprinting || speed >= context.profile.body.runPace;

	if (running)
		intent.facing = BodyFacing::Movement;
	else if (intent.move == false && sees == false)
		intent.FacePosition(believed); // standing with the target out of view (a post held, the look of a check): facing the place is the point

	if (gun.Reloading())
	{
		intent.weapon = NpcWeaponState::Held;
		mode = "reload";
	}
	else if (stats.ducked)
	{
		intent.crouch = true;
		mode = "duck";
	}
	else if (sees && running == false && now >= reactUntil && speed <= fight.maxFireSpeed && gun.CanFire())
	{
		intent.weapon = NpcWeaponState::Aimed;

		if (aimStartedAt < 0.0)
			aimStartedAt = now;

		const float aimUp = acquired ? fight.peekAimUp : NpcByTrait(fight.aimUp, traits.training);
		stats.aimingUp = now - aimStartedAt < aimUp;

		if (stats.aimingUp)
		{
			mode = "aim up";
		}
		else
		{
			acquired = true;
			mode = Shoot(context, order, subject, distance) ? "shoot" : "between shots";
		}
	}
	else if (sees == false)
	{
		aimStartedAt = -1.0;

		// Out of view: a near miss at where it was, for as long as the fight keeps the place (17.7).
		const bool recent = now - record->lastSeen <= combat.releaseAfter;
		if (ordered && order.role != NpcRole::Released && checking == false && recent && running == false && speed <= fight.maxFireSpeed && gun.CanFire())
		{
			intent.weapon = NpcWeaponState::Aimed;
			intent.FacePosition(believed); // a shot at a place
			Suppress(context, believed);
			mode = "suppress";
		}
		else if (atPost && order.cover)
		{
			intent.crouch = true;

			if (wasCrouching == false && duckUntil <= now)
			{
				StartDuck(context);
				stats.ducked = true;
			}
		}
	}

	crouching = intent.crouch;

	// The checker has its line to a target in view, or has looked at the place and found it empty: it tells the situation.
	if (checking && checkReported == false)
	{
		bool done = false;

		if (sees)
		{
			// With its line it stays and fights from where it stands until the situation lets it go (closeIn): the way back to a post is the situation's.
			Entity* target = Level::Current->FindEntityWithId(subject);
			done = order.closeIn == false && atPost && target != nullptr && LineBlocked(fight, npc.MuzzlePosition(), npc.AimPointAt(*target, fight.gun.bulletSpeed)) == false;
		}
		else if (atPost)
		{
			if (checkArrivedAt < 0.0)
			{
				checkArrivedAt = now;
				look.Begin(context, nullptr, combat.checkLook);
			}

			intent.gazePoint = look.Gaze(context);
			mode = "check";
			done = look.Done(now);
		}
		else
		{
			checkArrivedAt = -1.0;
		}

		if (done)
		{
			checkReported = true;
			mind.Request(NpcRequestType::Progress, SituationKind::Combat, subject, NpcProgress::Checked);
		}
	}

	// Two that cover each other's backs look behind the partner now and then (17.6): when nothing is in view to shoot at.
	if (ordered && order.partner.empty() == false && sees == false)
	{
		if (now >= nextGlanceAt)
		{
			const NpcDirector* director = NpcDirector::Get();
			if (const Npc* partner = director ? director->FindActing(order.partner) : nullptr)
			{
				const vec3 away = MathHelper::XZ(partner->Position - believed);
				const vec3 direction = glm::length(away) > 0.01f ? glm::normalize(away) : vec3(0.0f, 0.0f, 1.0f);

				glancePoint = partner->Position + direction * 4.0f + vec3(0.0f, 1.2f, 0.0f);
				glanceUntil = now + fight.glanceTime;
				++stats.glances;
			}

			nextGlanceAt = now + Random(fight.glanceInterval[0], fight.glanceInterval[1]);
		}

		if (now < glanceUntil)
			intent.gazePoint = glancePoint;
	}
}

json FightSkill::Serialize(double now) const
{
	json data;
	data["gun"] = gun.Serialize(now);
	return data;
}

void FightSkill::Deserialize(const json& data, double now)
{
	if (data.contains("gun"))
		gun.Deserialize(data["gun"], now);
}

std::string FightSkill::Describe(double now) const
{
	char text[96];
	snprintf(text, sizeof(text), "%s, %d rounds", mode.c_str(), gun.Magazine());
	return text;
}
