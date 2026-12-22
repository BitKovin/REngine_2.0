#include "PlayerKick.h"
#include "LaunchState.h"
#include "LaunchTuning.h"

#include "../Player.hpp"
#include "../../Enemy/Enemies/NpcHumanBase.h"

#include <Camera.h>
#include <DebugDraw.hpp>
#include <Input.h>
#include <MathHelper.hpp>
#include <Physics.h>
#include <SkeletalMesh.hpp>
#include <Time.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
	// Two models, like a weapon and its arms: the animation comes from kick.glb, the model that is drawn is the player body.
	const char* const KickModelPath = "GameData/models/player/weapons/kick/kick.glb";
	const char* const BodyModelPath = "GameData/models/player/body/player_body.glb";
	const char* const PauseTimeKey = "kick_pause";

	// NpcHumanBase::Start makes a 2 m controller: its Position is the center, the feet are 1 m below.
	constexpr float NpcHalfHeight = 1.0f;
	// Part of the body (from the center) the crosshair can point at: knees to head.
	constexpr float NpcAimHalfHeight = 0.8f;
	constexpr float LyingAimHalfHeight = 0.2f;
	// The stagger of the enemy cannot run out during a kick (s of game time, more than the longest one takes).
	constexpr float HoldFinishableTime = 1.0f;
	// The world's gravity for ragdolls, m/s^2 (WorldOrientationManager).
	constexpr float RagdollGravity = 9.81f;
	// The lowest the eye gets above the player's own feet while the kick places it.
	constexpr float MinCameraHeight = 0.3f;

	// 0..1 -> 0..1, fast start, soft arrival.
	float EaseOutQuad(float u)
	{
		u = std::clamp(u, 0.0f, 1.0f);
		const float v = 1.0f - u;
		return 1.0f - v * v;
	}

	float SmoothStep(float u)
	{
		u = std::clamp(u, 0.0f, 1.0f);
		return u * u * (3.0f - 2.0f * u);
	}

	vec3 FlatUnit(const vec3& v, const vec3& fallback)
	{
		const vec3 flat = MathHelper::XZ(v);
		const float length = glm::length(flat);
		return length > 0.001f ? flat / length : fallback;
	}
}

// ── Setup ───────────────────────────────────────────────────────────────────

void PlayerKick::CreateMesh()
{
	// The animation driver: kick.glb is only played and read, never drawn.
	kickMesh = new SkeletalMesh(owner);
	kickMesh->Visible = false;
	kickMesh->UpdatePoseOnlyWhenRendered = false;   // it is never rendered, its pose must still advance
	owner->Drawables.push_back(kickMesh);
	kickMesh->IncludeInEntityBounds = false;

	// The model that is drawn, as a viewmodel on the camera.
	kickModel = new SkeletalMesh(owner);
	kickModel->Visible = false;
	kickModel->IsViewmodel = true;   // drawn like a weapon viewmodel: its own projection, never inside walls
	kickModel->IncludeInEntityBounds = false;
	owner->Drawables.push_back(kickModel);
}

void PlayerKick::LoadAssets()
{
	if (kickMesh == nullptr || kickModel == nullptr) return;

	// kick.glb is authored around the camera (its origin is the eye point, the head is 0.48 m behind and 0.34 m above
	// it) on the same bones as the body model. Its pose is pasted into the body model by bone name each frame.
	kickMesh->LoadFromFile(KickModelPath);
	kickMesh->PlayAnimation("kick_in", false, 0.0f);   // a valid pose from the start

	// The same mesh and textures as the player body (Player::LoadAssets), at its natural size: the kick pose is authored
	// for a body of this size.
	kickModel->LoadFromFile(BodyModelPath);
	kickModel->GravityAlignedRotation = true;
	kickModel->DepthPrePath = false;
	kickModel->Masked = true;
	kickModel->CastDetailShadows = false;
	kickModel->PreloadAssets();   // so the first kick does not hitch
}

// ── Per frame ───────────────────────────────────────────────────────────────

bool PlayerKick::CanKick() const
{
	// The same list as Player::CanHoldWeapon, so every weapon suppression cancels the kick too, except the sprint
	// one: a kick out of a sprint is wanted.
	return owner->started && !owner->dead && !owner->IsMantling() && !owner->IsOnLadder() && !owner->on_bike;
}

float PlayerKick::WeaponLower() const
{
	return SmoothStep(weaponLower);
}

void PlayerKick::UpdateBeforeMovement()
{
	// The float needs no button and any of these ends it at once (an armed float that has not started yet too).
	if (!owner->launch.IsLaunched()) return;

	if (Input::GetAction("jump")->Pressed() || Input::GetAction("dash")->Pressed() || Input::GetAction("crouch")->Pressed())
		owner->launch.CancelFloat(owner->controller);
}

void PlayerKick::Update()
{
	if (kickMesh == nullptr) return;

	// Death, mantle, ladder, bike, weapon suppression: the kick ends at once, whatever phase it is in.
	if (phase != Phase::Idle && !CanKick())
	{
		Cancel();
		return;
	}

	// The weapons stay hidden while the kick is up and come back like a draw after it.
	if (HidesWeapons())
		weaponLower = 1.0f;
	else if (LaunchTuning::KickWeaponRaiseTime > 0.0f)
		weaponLower = std::max(0.0f, weaponLower - Time::DeltaTimeF / LaunchTuning::KickWeaponRaiseTime);
	else
		weaponLower = 0.0f;

	// The kick only finishes: without a finishable enemy in reach a press does nothing. It is remembered for a moment, so
	// one that came a little early (the enemy was not staggered yet, or not quite in reach) still counts.
	if (Input::GetAction("kick")->Pressed())
		pressBuffer.AddDelay(LaunchTuning::KickPressBuffer);

	const bool canStart = phase == Phase::Idle || phase == Phase::Recover;
	if (pressBuffer.Wait() && canStart && !cooldown.Wait() && CanKick())
	{
		if (NpcHumanBase* npc = FindTarget(LaunchTuning::KickRange))
			Start(npc);
	}

	// The pause runs on real time (the game is slowed) and must react to its buttons even then.
	if (phase == Phase::Pause)
	{
		UpdatePause();
		return;
	}

	const float dt = Time::DeltaTimeF;
	if (dt <= 0.0f) return;   // paused

	if (phase == Phase::WindUp)
		UpdateWindUp(dt);
	else if (phase == Phase::Strike)
		UpdateStrike(dt);
	else if (phase == Phase::Recover)
		UpdateRecover(dt);
}

void PlayerKick::UpdateCamera()
{
	if (kickMesh == nullptr || kickModel == nullptr) return;

	if (phase == Phase::Pause)
	{
		// Orbit speed. The mouse has already turned cameraRotation this frame (Update and the late turn); that turn is
		// scaled here (the look is not limited), and the camera rotation is moved by the same correction. The
		// camera itself stays the player's first person one: the player moves (PlaceOnTarget), not the camera.
		vec3 rotation = lastOrbitRotation + (owner->cameraRotation - lastOrbitRotation) * LaunchTuning::KickOrbitSensitivity;
		rotation.z = owner->cameraRotation.z;

		Camera::rotation += rotation - owner->cameraRotation;
		owner->cameraRotation = rotation;
		lastOrbitRotation = rotation;

		// The player is placed with this frame's final look and the enemy where it is now, and the camera is rebuilt
		// from that placement, all in this frame.
		if (NpcHumanBase* npc = ResolveTarget())
			PlaceOnTarget(npc);
	}

	// The kick viewmodel: on the camera like a weapon's (the armsMesh pattern in Player::LateUpdate). Not in third person
	// (no viewmodels there). The pose comes from the kick.glb driver, the model is the player body.
	const bool showViewmodel = phase != Phase::Idle && !owner->InThirdPerson();
	kickModel->Visible = showViewmodel;

	if (showViewmodel)
	{
		kickModel->PasteAnimationPose(kickMesh->GetAnimationPoseRef());

		const vec3 offset(LaunchTuning::KickViewmodelOffsetX, LaunchTuning::KickViewmodelOffsetY, LaunchTuning::KickViewmodelOffsetZ);
		kickModel->Position = Camera::position + MathHelper::TransformVector(offset, Camera::GetRotationMatrix());
		kickModel->Rotation = Camera::rotation;
	}
}

// ── Targeting ───────────────────────────────────────────────────────────────

glm::vec3 PlayerKick::NearestBodyPoint(const NpcHumanBase* npc, const glm::vec3& eye, const glm::vec3& forward)
{
	// The point of the body nearest the aim (knees to head), so pointing at the legs or the head counts the same as the
	// chest. One that lies on the ground is only as high as its middle.
	const vec3 center = npc->GetBodyCenter();
	const float halfHeight = npc->IsInRagdoll() ? LyingAimHalfHeight : NpcAimHalfHeight;
	const float flatForward = glm::length(MathHelper::XZ(forward));

	float rayHeight = center.y;
	if (flatForward > 0.05f)
		rayHeight = eye.y + forward.y * (glm::length(MathHelper::XZ(center - eye)) / flatForward);

	return vec3(center.x, std::clamp(rayHeight, center.y - halfHeight, center.y + halfHeight), center.z);
}

NpcHumanBase* PlayerKick::FindTarget(float range) const
{
	const vec3 eye = Camera::position;
	const vec3 forward = MathHelper::GetForwardVector(owner->cameraRotation);   // not Camera::rotation: no shake in the aim
	const float cosCone = std::cos(glm::radians(LaunchTuning::KickConeDegrees));

	const std::vector<Physics::HitResult> hits = Physics::MultiSphereOverlap(eye, range + NpcHalfHeight,
		BodyType::CharacterCapsule | BodyType::HitBox, {}, { owner });

	NpcHumanBase* best = nullptr;
	float bestScore = std::numeric_limits<float>::max();
	std::vector<const NpcHumanBase*> seen;

	for (const Physics::HitResult& hit : hits)
	{
		NpcHumanBase* npc = dynamic_cast<NpcHumanBase*>(hit.entity);
		if (npc == nullptr || npc->Destroyed || !npc->IsFinishable()) continue;
		if (std::find(seen.begin(), seen.end(), npc) != seen.end()) continue;
		seen.push_back(npc);

		const vec3 aim = NearestBodyPoint(npc, eye, forward);

		const vec3 toAim = aim - eye;
		const float distance = glm::length(toAim);
		if (distance > range || distance < 0.01f) continue;

		const float cosAngle = glm::dot(toAim / distance, forward);
		if (cosAngle < cosCone) continue;

		// Walls block the kick, other characters do not.
		if (Physics::LineTrace(eye, aim, BodyType::World, {}, { static_cast<Entity*>(owner), static_cast<Entity*>(npc) }).hasHit)
			continue;

		// Nearest the crosshair wins; distance breaks near ties.
		const float score = (1.0f - cosAngle) / std::max(1.0f - cosCone, 0.0001f)
			+ LaunchTuning::KickDistanceWeight * distance / range;

		if (score < bestScore)
		{
			bestScore = score;
			best = npc;
		}
	}

	return best;
}

NpcHumanBase* PlayerKick::ResolveTarget()
{
	NpcHumanBase* npc = dynamic_cast<NpcHumanBase*>(target.Resolve());
	if (npc == nullptr || npc->Destroyed || !npc->IsFinishable())
		return nullptr;

	return npc;
}

NpcHumanBase* PlayerKick::FindThrowTarget(const NpcHumanBase* npc, const glm::vec3& direction, float degrees)
{
	// The enemy nearest the throw as the player sees it: the angle counts from the eye, the walls from the thrown body.
	const vec3 eye = owner->Position + EyeOffset();
	const vec3 from = Chest(npc);
	const float cosCone = std::cos(glm::radians(degrees));

	const std::vector<Physics::HitResult> hits = Physics::MultiSphereOverlap(from, LaunchTuning::ThrowAssistRange,
		BodyType::CharacterCapsule, {}, { static_cast<Entity*>(owner), static_cast<Entity*>(const_cast<NpcHumanBase*>(npc)) });

	NpcHumanBase* best = nullptr;
	float bestCos = cosCone;

	for (const Physics::HitResult& hit : hits)
	{
		NpcHumanBase* other = dynamic_cast<NpcHumanBase*>(hit.entity);
		if (other == nullptr || other == npc || other->Destroyed || !other->CanBeKicked()) continue;

		// On the other side of the thrown enemy, not beside or behind the player.
		if (glm::dot(other->Position - from, direction) <= 0.0f) continue;

		const vec3 toOther = NearestBodyPoint(other, eye, direction) - eye;
		const float distance = glm::length(toOther);
		if (distance < 0.01f) continue;

		const float cosAngle = glm::dot(toOther / distance, direction);
		if (cosAngle < bestCos) continue;

		if (Physics::LineTrace(from, other->Position, BodyType::World, {}, { static_cast<Entity*>(owner),
			static_cast<Entity*>(const_cast<NpcHumanBase*>(npc)), static_cast<Entity*>(other) }).hasHit)
			continue;

		bestCos = cosAngle;
		best = other;
	}

	return best;
}

glm::vec3 PlayerKick::ChestOf(const NpcHumanBase* npc)
{
	return npc->Position + vec3(0.0f, LaunchTuning::KickOrbitPivotHeight, 0.0f);
}

glm::vec3 PlayerKick::Chest(const NpcHumanBase* npc)
{
	return npc->GetBodyCenter() + vec3(0.0f, LaunchTuning::KickOrbitPivotHeight, 0.0f);
}

glm::vec3 PlayerKick::ThrowDirection(const NpcHumanBase* npc, const glm::vec3& look, bool aimed) const
{
	// Along the look. A tap is never thrown into the floor, a held kick only when it is clearly aimed down there (an enemy
	// that lies on the ground is always looked down at).
	const vec3 direction = glm::normalize(look);
	if (direction.y < 0.0f && (!aimed || direction.y > -LaunchTuning::KickSlamMinDown))
		return FlatUnit(direction, FlatUnit(npc->GetBodyCenter() - owner->Position, vec3(0.0f, 0.0f, 1.0f)));

	return direction;
}

bool PlayerKick::IsWayBlocked(const NpcHumanBase* npc, const glm::vec3& direction) const
{
	const vec3 chest = Chest(npc);
	return Physics::SphereTrace(chest, chest + direction * LaunchTuning::KickBlockedDistance, LaunchTuning::KickBlockedTraceRadius,
		BodyType::World | BodyType::WorldSkybox, {}, { static_cast<Entity*>(owner), static_cast<Entity*>(const_cast<NpcHumanBase*>(npc)) }).hasHit;
}

bool PlayerKick::IsPushBlocked(const NpcHumanBase* npc, const glm::vec3& direction, const Entity* pusher)
{
	// A heavy that resists the launch cannot be moved: the player pushes off it instead.
	if (!npc->CanBeLaunched())
		return true;

	// World geometry close behind the enemy along the push (a wall, or the floor for a push downward) holds it in
	// place, so the push throws the player back instead. Characters do not count.
	const vec3 chest = ChestOf(npc);
	return Physics::SphereTrace(chest, chest + direction * LaunchTuning::KickBlockedDistance, LaunchTuning::KickBlockedTraceRadius,
		BodyType::World | BodyType::WorldSkybox, {}, { const_cast<Entity*>(pusher), static_cast<Entity*>(const_cast<NpcHumanBase*>(npc)) }).hasHit;
}

// ── The press ───────────────────────────────────────────────────────────────

void PlayerKick::Start(NpcHumanBase* npc)
{
	pressBuffer.AddDelay(-1.0);   // used up

	target = EntityHandle::FromEntity(npc);
	npc->HoldFinishable(HoldFinishableTime);

	phase = Phase::WindUp;
	phaseTime = 0.0f;
	pulled = false;

	kickMesh->PlayAnimation("kick_in", false, 0.0f);
	SetWindUp(0.0f);
}

void PlayerKick::UpdateWindUp(float dt)
{
	phaseTime += dt;

	NpcHumanBase* npc = ResolveTarget();
	if (npc == nullptr)
	{
		Miss();
		return;
	}

	SetWindUp(LaunchTuning::KickTapWindUp * std::min(1.0f, phaseTime / LaunchTuning::KickMinWindUp));
	PullToTarget(npc, dt);

	const bool held = Input::GetAction("kick")->Holding();
	if (held && phaseTime >= LaunchTuning::KickHoldTime)
	{
		EnterPause(npc);
	}
	else if (!held && phaseTime >= LaunchTuning::KickMinWindUp)
	{
		phase = Phase::Strike;
		phaseTime = 0.0f;
		kickMesh->PlayAnimation("kick_out", false, LaunchTuning::KickOutBlend);
	}
}

void PlayerKick::PullToTarget(NpcHumanBase* npc, float dt)
{
	// The only movement of a tap, and only when the foot would not reach: the player's own velocity stays, at least the
	// speed that closes the gap in time is added toward the enemy.
	CharacterController& controller = owner->controller;
	const vec3 toEnemy = MathHelper::XZ(npc->GetBodyCenter() - controller.GetPosition());
	const float distance = glm::length(toEnemy);
	const float gap = distance - LaunchTuning::KickMagnetDistance;
	if (gap <= 0.0f || distance < 0.01f) return;

	const float strikeLead = LaunchTuning::KickStrikeTime / std::max(LaunchTuning::KickOutSpeed, 0.01f);
	const float timeLeft = std::max(phase == Phase::WindUp ? LaunchTuning::KickMinWindUp + strikeLead - phaseTime : strikeLead - phaseTime, dt);

	const vec3 direction = toEnemy / distance;
	const vec3 velocity = controller.GetVelocity();
	const float along = glm::dot(velocity, direction);
	const float wanted = std::min(gap / timeLeft, LaunchTuning::KickMagnetMaxSpeed);
	if (along >= wanted) return;

	if (!pulled)
	{
		pulled = true;
		speedBeforePull = std::max(along, 0.0f);
	}
	pullDirection = direction;

	owner->velocity = velocity + direction * (wanted - along);
	controller.SetVelocity(owner->velocity);
}

void PlayerKick::EndPull()
{
	if (!pulled) return;
	pulled = false;

	// What the magnet added is taken away again: the player goes on as before the kick.
	const vec3 velocity = owner->controller.GetVelocity();
	const float along = glm::dot(velocity, pullDirection);
	if (along <= speedBeforePull) return;

	owner->velocity = velocity - pullDirection * (along - speedBeforePull);
	owner->controller.SetVelocity(owner->velocity);
}

// ── Tap: the strike ─────────────────────────────────────────────────────────

void PlayerKick::UpdateStrike(float dt)
{
	phaseTime += dt;
	kickMesh->Update(LaunchTuning::KickOutSpeed);

	NpcHumanBase* npc = ResolveTarget();
	if (npc == nullptr)
	{
		Miss();
		return;
	}

	PullToTarget(npc, dt);

	// The throw fires on the strike frame (the time limit only guards a clip that never gets there).
	const float strikeLead = LaunchTuning::KickStrikeTime / std::max(LaunchTuning::KickOutSpeed, 0.01f);
	if (kickMesh->GetAnimationTime() >= LaunchTuning::KickStrikeTime || phaseTime > strikeLead + 0.2f)
		Fire(npc, MathHelper::GetForwardVector(owner->cameraRotation), false);
}

// ── Hold: aiming ────────────────────────────────────────────────────────────

void PlayerKick::EnterPause(NpcHumanBase* npc)
{
	EndPull();

	phase = Phase::Pause;
	phaseTime = 0.0f;
	pauseElapsed = 0.0f;
	npc->HoldFinishable(HoldFinishableTime);

	CharacterController& controller = owner->controller;
	speedBeforePause = glm::length(MathHelper::XZ(controller.GetVelocity()));

	// The kick owns the player's motion from here: no dash, no slide, no launch arc running under it.
	owner->dashProgress.AddDelay(-1);
	owner->wasDashing = false;
	owner->StopSlide();
	owner->launch.Clear(controller);

	// PlaceOnTarget puts the player where it belongs every frame (in Player::LateUpdate), so nothing else may move it: no
	// gravity, no ground snap, no collision with the enemies (EndMagnet gives them back).
	controller.SetIgnoreCharacters(true);
	controller.disableGroundSnap = true;
	SuppressGravity();
	HoldPlayer();

	// The approach starts where the player's eye is, kept relative to the enemy's chest (so it moves with the enemy), and
	// ends on the live orbit point.
	approachOffset = owner->Position + EyeOffset() - Chest(npc);
	approach = 0.0f;
	lastOrbitRotation = owner->cameraRotation;

	ForceCrouch();

	Time::AddTimeScaleEffect(LaunchTuning::KickPauseMaxTime, LaunchTuning::KickPauseTimeScale, true, PauseTimeKey,
		LaunchTuning::KickPauseBlendIn, LaunchTuning::KickPauseBlendOut);
	pauseTimeActive = true;
}

void PlayerKick::UpdatePause()
{
	// Jump, Dash or Crouch back out without a throw; the button does its own thing (this frame's movement already ran).
	if (Input::GetAction("jump")->Pressed() || Input::GetAction("dash")->Pressed() || Input::GetAction("crouch")->Pressed())
	{
		cooldown.AddDelay(LaunchTuning::KickCooldown);
		Finish();
		return;
	}

	NpcHumanBase* npc = ResolveTarget();
	if (npc == nullptr)
	{
		Finish();
		return;
	}

	KeepCrouched();

	if (Time::DeltaTimeF > 0.0f)   // not while the game is paused
		pauseElapsed += Time::DeltaTimeFNoTimeScale;

	// Drawn back fully at once: a hold aims, it does not charge.
	const float drawn = std::min(1.0f, pauseElapsed / LaunchTuning::KickAimWindUpTime);
	SetWindUp(LaunchTuning::KickTapWindUp + (1.0f - LaunchTuning::KickTapWindUp) * drawn);

	const vec3 look = MathHelper::GetForwardVector(owner->cameraRotation);

	HoldPlayer();
	ShowAim(npc, look);

	if (!Input::GetAction("kick")->Holding() || pauseElapsed >= LaunchTuning::KickPauseMaxTime)
	{
		// The foot is out at once: the throw happens on the release, there is no wind-up left to wait for.
		kickMesh->PlayAnimation("kick_out", false, 0.0f);
		kickMesh->SetAnimationTime(LaunchTuning::KickStrikeTime);
		kickMesh->Update(0.0f);

		Fire(npc, look, true);
	}
}

void PlayerKick::SetWindUp(float progress)
{
	// Held just short of the end so the clip never reports itself finished and drops its pose.
	const float u = std::clamp(progress, 0.0f, 0.999f);
	kickMesh->SetAnimationTime(kickMesh->GetAnimationDuration() * u);
	kickMesh->Update(0.0f);
}

void PlayerKick::PlaceOnTarget(NpcHumanBase* npc)
{
	// The one place the player's position is decided while a held kick is aimed, once per frame after everything else has
	// moved: the enemy is where it is in this frame and the look is this frame's final one.
	// Nothing is remembered from earlier frames except where the player's eye started, and that relative to the enemy's
	// chest.
	//
	// It is the EYE that is placed, and the body follows it. The goal is the orbit point. The approach goes from the start
	// to it (eased, in real time: the game is slowed) and then stays on it. The crouch does not move the view.
	approach = std::min(1.0f, approach + std::max(Time::DeltaTimeFNoTimeScale, 0.0f) / LaunchTuning::KickApproachTime);

	const vec3 goal = OrbitEye(npc, MathHelper::GetForwardVector(owner->cameraRotation));
	const vec3 start = Chest(npc) + approachOffset;
	const vec3 eye = glm::mix(start, goal, EaseOutQuad(approach));
	const vec3 wanted = CenterForEye(npc, eye);

	// The camera height that puts the eye there. Left to itself it is still easing down from standing while the player
	// crouches, and the view came in too high and then sank.
	CharacterController& controller = owner->controller;
	controller.SetCameraHeight(std::max(eye.y - (wanted.y - controller.height * 0.5f), MinCameraHeight));

	// MoveTo stops it at walls (sphere sweep from where it is) and drops the controller's step smoothing offset.
	owner->MoveTo(wanted);
	HoldPlayer();

	// The camera from where the player is now, in this frame: the first person eye of Player::UpdateBody. (The third
	// person camera is built in Player::AsyncUpdate and is left alone.)
	if (!owner->InThirdPerson())
		Camera::position = owner->Position + EyeOffset();
}

glm::vec3 PlayerKick::OrbitEye(const NpcHumanBase* npc, const glm::vec3& direction) const
{
	// The eye is KickOrbitDistance from the chest on the camera's side of the push line, so the crosshair stays on the
	// chest and the one who pushes is behind the one pushed.
	vec3 eye = Chest(npc) - direction * LaunchTuning::KickOrbitDistance;

	// Never under the enemy: the eye stays at or above its center (the look is free, looking up past that only turns the
	// view).
	eye.y = std::max(eye.y, npc->GetBodyCenter().y + LaunchTuning::KickOrbitMinEyeHeight);
	return eye;
}

glm::vec3 PlayerKick::CenterForEye(const NpcHumanBase* npc, const glm::vec3& eye)
{
	// The body hangs under the eye at the camera height of its stance, not at the easing one: the eye is what is placed.
	CharacterController& controller = owner->controller;
	const float halfHeight = controller.height * 0.5f;
	const float stanceHeight = controller.isCrouched ? controller.cameraHeightCrouching : controller.cameraHeightStanding;

	const vec3 offset = EyeOffset();
	vec3 center = eye - vec3(offset.x, stanceHeight - halfHeight, offset.z);

	// The feet never below the enemy's feet (a lying one has its middle there), nor in the floor. The eye stays where it is then: the body only comes closer
	// to it (PlaceOnTarget lowers the camera height by as much).
	center.y = std::max(center.y, npc->GetBodyCenter().y - NpcHalfHeight + halfHeight);
	return KeepAboveFloor(center, eye.y);
}

glm::vec3 PlayerKick::KeepAboveFloor(glm::vec3 center, float eyeHeight) const
{
	// The feet never go into the floor under the center: a line straight down from the eye height (open air, where the
	// camera is) to below the feet. Only floors count (a wall the line grazes does not).
	const float halfHeight = owner->controller.height * 0.5f;
	const vec3 top(center.x, std::max(eyeHeight, center.y + 0.1f), center.z);
	const vec3 bottom = center - vec3(0.0f, halfHeight + 0.5f, 0.0f);

	const Physics::HitResult floorHit = Physics::LineTrace(top, bottom, BodyType::World | BodyType::WorldSkybox, {}, { static_cast<Entity*>(owner) });
	if (floorHit.hasHit && floorHit.normal.y > 0.5f)
		center.y = std::max(center.y, floorHit.position.y + halfHeight);

	return center;
}

void PlayerKick::ShowAim(NpcHumanBase* npc, const glm::vec3& look)
{
	const vec3 direction = ThrowDirection(npc, look, true);
	const vec3 chest = Chest(npc);

	// Orange lines: the way is blocked, the enemy is slammed there and the player flies the other way. (Debug builds only.)
	if (IsWayBlocked(npc, direction))
	{
		const vec3 playerCenter = owner->controller.GetPosition();
		DebugDraw::Line(chest, chest + direction * LaunchTuning::KickBlockedDistance, 0.0f, 0.03f, DebugColor::Orange);
		DebugDraw::Line(playerCenter, playerCenter - direction * LaunchTuning::KickPreviewLength * 0.5f, 0.0f, 0.03f, DebugColor::Orange);
		return;
	}

	DebugDraw::Line(chest, chest + direction * LaunchTuning::KickPreviewLength, 0.0f, 0.03f, DebugColor::Green);

	// The enemy it will hit glows (NpcHumanBase::UpdateGlow), in another color when that kills it.
	if (NpcHumanBase* victim = FindThrowTarget(npc, direction, LaunchTuning::ThrowAimedAssistDegrees))
		victim->MarkAsThrowTarget(npc->GetThrowDamage());
}

// ── The throw ───────────────────────────────────────────────────────────────

void PlayerKick::Fire(NpcHumanBase* npc, const glm::vec3& look, bool aimed)
{
	// Everything that depends on where both stand first: the player is let go of below.
	const vec3 direction = ThrowDirection(npc, look, aimed);
	const bool blocked = aimed && IsWayBlocked(npc, direction);

	const vec3 from = npc->GetBodyCenter();
	NpcHumanBase* victim = blocked ? nullptr
		: FindThrowTarget(npc, direction, aimed ? LaunchTuning::ThrowAimedAssistDegrees : LaunchTuning::ThrowAssistDegrees);

	vec3 velocity = direction * LaunchTuning::ThrowSpeed;
	if (victim != nullptr)
	{
		// Exactly onto it: straight there, plus what gravity takes on the way.
		const vec3 path = victim->Position - from;
		const float time = std::max(glm::length(path) / LaunchTuning::ThrowSpeed, 0.05f);
		velocity = path / time + vec3(0.0f, 0.5f * RagdollGravity * LaunchTuning::ThrowGravityScale * time, 0.0f);
	}
	else if (!blocked)
	{
		velocity.y += npc->IsInRagdoll() ? LaunchTuning::ThrowLyingUpSpeed : LaunchTuning::ThrowUpSpeed;
	}

	EndPull();
	EndMagnet();
	RestoreCrouch();
	ReleaseGravity();
	EndPauseTime(true);

	phase = Phase::Recover;
	phaseTime = 0.0f;
	target.Clear();

	npc->ThrowAsRagdoll(velocity);
	owner->OnFinisherThrow();

	if (blocked)
	{
		// One pushes the other: the player flies the opposite way. On the ground a push downward goes level.
		vec3 self = -direction;
		if (owner->OnGround() && self.y < 0.0f)
			self = FlatUnit(self, -FlatUnit(look, vec3(0.0f, 0.0f, 1.0f)));
		owner->Launch(self * LaunchTuning::KickSelfSpeed);
	}
	else if (aimed)
	{
		// The pause stopped the player: it goes on as fast as it came, after the thrown enemy.
		owner->velocity = FlatUnit(look, vec3(0.0f)) * speedBeforePause;
		owner->controller.SetVelocity(owner->velocity);
	}

	cooldown.AddDelay(LaunchTuning::KickCooldown);
	ImpactFeedback();
}

void PlayerKick::ImpactFeedback()
{
	Time::AddTimeScaleEffect(LaunchTuning::KickHitStopTime, LaunchTuning::KickHitStopScale, true, "kick", 0.0f, LaunchTuning::KickHitStopBlendOut);

	// A short pitch thump; slow waves (about 4 Hz) so it hits without buzzing.
	Camera::AddCameraShake(CameraShake(
		0.02f,                                         // interp in
		LaunchTuning::KickShakeTime,                   // duration
		vec3(0.0f, 0.0f, -0.06f),                      // position amplitude (a small push back)
		vec3(0.0f, 0.0f, 20.0f),                       // position frequency
		vec3(LaunchTuning::KickShakeDegrees, 0.6f, 0.0f), // rotation amplitude (degrees)
		vec3(24.0f, 28.0f, 0.0f),                      // rotation frequency
		1.0f,                                          // falloff
		CameraShake::SingleWave));
}

void PlayerKick::Miss()
{
	// The enemy is gone (somebody else killed it): the foot still goes out.
	EndPull();
	if (phase != Phase::Strike)
		kickMesh->PlayAnimation("kick_out", false, LaunchTuning::KickOutBlend);

	phase = Phase::Recover;
	phaseTime = 0.0f;
	target.Clear();
}

void PlayerKick::UpdateRecover(float dt)
{
	phaseTime += dt;
	kickMesh->Update(LaunchTuning::KickOutSpeed);

	// The weapons come back when kick_out ends; the time limit only guards a clip that never reports its end.
	const float limit = kickMesh->GetAnimationDuration() / std::max(LaunchTuning::KickOutSpeed, 0.01f) + 0.5f;
	if (!kickMesh->IsAnimationPlaying() || phaseTime > limit)
		Finish();
}

void PlayerKick::Finish()
{
	EndMagnet();
	RestoreCrouch();
	ReleaseGravity();
	EndPauseTime(false);

	phase = Phase::Idle;
	phaseTime = 0.0f;
	pulled = false;
	target.Clear();

	if (kickModel)
		kickModel->Visible = false;
}

void PlayerKick::Cancel()
{
	// Death, load, level end and the rest: everything back to normal at once.
	Finish();
}

// ── Helpers ─────────────────────────────────────────────────────────────────

void PlayerKick::EndMagnet()
{
	owner->controller.disableGroundSnap = false;
	owner->controller.SetIgnoreCharacters(false);
}

void PlayerKick::ForceCrouch()
{
	CharacterController& controller = owner->controller;

	// Once per kick: a second call must not record the forced crouch as the player's own.
	if (crouchForced)
	{
		KeepCrouched();
		return;
	}

	wasCrouchedBefore = controller.isCrouched;
	crouchForced = true;

	owner->StopSlide();
	CrouchKeepingMagnet();
}

glm::vec3 PlayerKick::EyeOffset()
{
	// The eye of Player::UpdateBody (the one the first person camera really uses; the Position + 0.7 of Player::Update is
	// overwritten by it): the feet (center - height / 2) plus the controller's smoothed camera height, 0.1 m forward
	// (body 0.2 back, camera 0.3 forward).
	CharacterController& controller = owner->controller;
	return vec3(0.0f, controller.GetCameraHeight() - controller.height * 0.5f, 0.0f)
		+ MathHelper::GetForwardVector(vec3(0.0f, owner->cameraRotation.y, 0.0f)) * 0.1f;
}

void PlayerKick::CrouchKeepingMagnet()
{
	CharacterController& controller = owner->controller;
	const bool ignoring = controller.IsIgnoringCharacters();

	controller.Crouch();   // rebuilds the body when it was standing; does nothing when already crouched

	if (ignoring && !controller.IsIgnoringCharacters())
		controller.SetIgnoreCharacters(true);
}

void PlayerKick::KeepCrouched()
{
	if (!crouchForced) return;

	owner->StopSlide();   // a slope or a speed left over must not start a slide under the hold
	CrouchKeepingMagnet();   // does nothing when already crouched
}

void PlayerKick::RestoreCrouch()
{
	if (!crouchForced) return;
	crouchForced = false;

	// Stands up unless the player was crouched before (or pressed Crouch, which already toggled it). Under a low ceiling
	// UnCrouch does nothing and the player stays crouched, as after any crouch.
	if (!wasCrouchedBefore)
		owner->controller.UnCrouch();
}

void PlayerKick::HoldPlayer()
{
	// Planted for the pause: no drift, and in the air no fall (gravity is off then).
	CharacterController& controller = owner->controller;
	const float vertical = gravitySuppressed ? 0.0f : controller.GetVelocity().y;
	controller.SetVelocity(vec3(0.0f, vertical, 0.0f));
	owner->velocity = vec3(0.0f, vertical, 0.0f);
}

void PlayerKick::SuppressGravity()
{
	if (gravitySuppressed) return;

	owner->controller.suppressGravity = true;
	gravitySuppressed = true;
}

void PlayerKick::ReleaseGravity()
{
	if (!gravitySuppressed) return;

	// The ladder turns gravity off too; it keeps it off.
	if (!owner->IsOnLadder())
		owner->controller.suppressGravity = false;

	gravitySuppressed = false;
}

void PlayerKick::EndPauseTime(bool blendOut)
{
	if (!pauseTimeActive) return;

	// The same key replaces the running effect: either a short glide from the pause speed back to full, or full speed
	// at once. Either way it ends by itself, so the game can never stay slowed.
	if (blendOut)
		Time::AddTimeScaleEffect(0.0f, LaunchTuning::KickPauseTimeScale, true, PauseTimeKey, 0.0f, LaunchTuning::KickPauseBlendOut);
	else
		Time::AddTimeScaleEffect(0.0f, 1.0f, true, PauseTimeKey, 0.0f, 0.0f);

	pauseTimeActive = false;
}
