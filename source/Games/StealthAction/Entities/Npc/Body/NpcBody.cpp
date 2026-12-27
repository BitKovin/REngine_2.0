#include "NpcBody.h"

#include "../NpcBase.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <Time.hpp>

namespace
{
	// The signed angle in degrees from yaw `from` to yaw `to`, in -180..180.
	float AngleDifference(float from, float to)
	{
		float difference = std::fmod(to - from, 360.0f);
		if (difference > 180.0f) difference -= 360.0f;
		if (difference < -180.0f) difference += 360.0f;
		return difference;
	}

	float Approach(float value, float target, float maxStep)
	{
		return value + std::clamp(target - value, -maxStep, maxStep);
	}

	float YawOf(const vec3& flat)
	{
		return glm::degrees(std::atan2(flat.x, flat.z));
	}

	vec3 FlatDirection(float yawDegrees)
	{
		const float radians = glm::radians(yawDegrees);
		return vec3(std::sin(radians), 0.0f, std::cos(radians));
	}
}

void NpcBody::Glance(const vec3& point, double now, float speedScale)
{
	glancePoint = point;
	glanceSpeedScale = speedScale;
	glanceUntil = now + profile->glanceTime;
}

vec3 NpcBody::EyePosition() const
{
	return npc.Position + vec3(0.0f, profile->eyeHeight, 0.0f);
}

vec3 NpcBody::GazeDirection() const
{
	return MathHelper::GetForwardVector(vec3(gazePitch, npc.mesh->Rotation.y + gazeYaw, 0.0f));
}

void NpcBody::UpdateObserver(Observer& observer, float visionRangeScale) const
{
	observer.position = EyePosition();
	observer.forward = GazeDirection();
	observer.vision.rangeScale = visionRangeScale;
}

float NpcBody::FacingError(const vec3& point) const
{
	const vec3 facing = MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation));
	const vec3 wanted = MathHelper::XZ(point - npc.Position);

	if (glm::length(facing) < 0.01f || glm::length(wanted) < 0.05f) return 0.0f;

	return std::abs(AngleDifference(YawOf(facing), YawOf(wanted)));
}

float NpcBody::GazeError(const vec3& point) const
{
	const vec3 gaze = MathHelper::XZ(GazeDirection());
	const vec3 wanted = MathHelper::XZ(point - EyePosition());

	if (glm::length(gaze) < 0.01f || glm::length(wanted) < 0.05f) return 0.0f;

	return std::abs(AngleDifference(YawOf(gaze), YawOf(wanted)));
}

// What the intent asks for: its own speed, else the gait's pace from the profile.
float NpcBody::PaceFor(const BodyIntent& intent) const
{
	if (intent.speed > 0.0f) return intent.speed;
	if (intent.gait == NpcGait::Stand) return 0.0f;
	return intent.gait == NpcGait::Run ? profile->runSpeed : profile->walkSpeed;
}



void NpcBody::Apply(const BodyIntent& requested, float dt, double now)
{
	BodyIntent intent = requested;

	// While it catches its balance, or limps, it neither runs nor crouches. The skill's own wish stays, so it goes on after.
	if (npc.reaction && (npc.reaction->IsBalancing() || npc.reaction->Limps()))
	{
		if (intent.gait == NpcGait::Run)
			intent.gait = NpcGait::Walk;
		intent.speed = std::min(intent.speed, profile->walkSpeed);
		intent.crouch = false;
	}

	melee.Update(npc, intent, now);

	if (intent.action.empty() == false || melee.Busy())
		committedUntil = now + profile->body.slideOutTime;
	committed = now < committedUntil;

	// The clip of the intent (a stun) plays over everything until the intent stops asking for it.
	if (intent.action != action)
	{
		if (intent.action.empty())
			npc.StopActionAnimation();
		else
			npc.PlayActionAnimation(intent.action, false, 0.1f, 0.2f);

		action = intent.action;
	}

	weapon = profile->armed ? intent.weapon : NpcWeaponState::Holstered;

	// The controller changes its shape on the main thread (NpcBase::ApplyStance), from this order.
	npc.crouchRequested = intent.crouch;

	ApplyMovement(intent);
	ApplyGaze(intent, dt, now);
	ApplyFacing(intent);
}

void NpcBody::ApplyMovement(const BodyIntent& intent)
{
	steering = intent.steer;

	if (intent.steer)
	{
		if (moving)
			npc.StopMovement();

		moving = false;
		reachedNow = false;
		settleFrames = 0;

		npc.steerDirection = MathHelper::XZ(intent.steerDirection);
		npc.speed = PaceFor(intent);
		return;
	}

	npc.steerDirection = vec3();

	if (intent.move == false)
	{
		if (moving)
			npc.StopMovement();

		moving = false;
		reachedNow = false;
		settleFrames = 0;
		return;
	}

	const bool newDestination = moving == false || glm::distance(intent.destination, destination) > 0.4f;

	destination = intent.destination;
	npc.MoveTo(destination, intent.acceptRadius);
	npc.speed = PaceFor(intent);

	// The path of the frame a destination is set is stale: start over for two frames, as the behaviour tree did.
	if (newDestination)
		settleFrames = 2;

	if (settleFrames > 0)
	{
		npc.PrepareToStartMovement();
		--settleFrames;
		reachedNow = false;
	}
	else
	{
		// The path follower must have been given this very destination: it may still hold the arrival at the last one.
		reachedNow = npc.pathFollow.reachedTarget && npc.pathFollow.CalculatedPath && glm::distance(npc.pathFollow.desiredTarget, destination) < 0.05f;
	}

	moving = true;
}

// The facing (§9.2) is the skill's choice: Movement turns the body to its way, a point (an entity resolved by NpcBase, or a position) turns it to
// the point. Nothing here decides it from the gait.
//
// One thing the body decides on its own: with the gun down it goes where it goes. A skill that walks while it looks at something else (a post to
// reach, a place to search) turns the head to it and leaves the body to its way. The facing the skill chose holds while the body is squared up
// to something: the gun up, a blow under way, or a facing that is the point of the action (`facingHolds`: a civilian giving ground to a
// gunman it watches, a gunman backing off from a hostile on top of it).
void NpcBody::ApplyFacing(const BodyIntent& intent)
{
	const bool travelling = moving || steering;
	const bool running = travelling && PaceFor(intent) >= profile->body.runPace;
	const bool squaredUp = weapon == NpcWeaponState::Aimed || committed || intent.facingHolds;

	facingRate = profile->body.turnRateStand;
	if (travelling)
		facingRate = running ? profile->body.turnRateRun : profile->body.turnRateWalk;
	if (intent.turnRate >= 0.0f)
		facingRate = intent.turnRate;

	facingHeld = intent.facing == BodyFacing::Position && squaredUp;

	if (intent.facing == BodyFacing::Position && (squaredUp || travelling == false))
	{
		facingMode = FacingMode::Point;
		facingPoint = intent.facingPoint;
	}
	else
	{
		facingMode = travelling ? FacingMode::Move : FacingMode::Keep;
	}
}

vec3 NpcBody::Facing(const vec3& moveDirection, float dt) const
{
	const vec3 current = MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation));
	const vec3 keep = glm::length(current) > 0.01f ? glm::normalize(current) : vec3(0.0f, 0.0f, 1.0f);

	vec3 wanted = vec3();

	if (facingMode == FacingMode::Move)
		wanted = MathHelper::XZ(moveDirection);
	else if (facingMode == FacingMode::Point)
		wanted = MathHelper::XZ(facingPoint - npc.Position);

	if (facingMode == FacingMode::Keep || glm::length(wanted) < 0.05f)
		return keep;

	const float yaw = YawOf(keep);
	return FlatDirection(yaw + std::clamp(AngleDifference(yaw, YawOf(wanted)), -facingRate * dt, facingRate * dt));
}

void NpcBody::ApplyGaze(const BodyIntent& intent, float dt, double now)
{
	hasGazeTarget = false;
	float speedScale = 1.0f;

	// The gun is up: the head stays on what it aims at, and nothing else takes the gaze (§9.2).
	const bool aiming = intent.facing == BodyFacing::Position && weapon == NpcWeaponState::Aimed;

	if (aiming)
	{
		hasGazeTarget = true;
		gazeTarget = intent.facingPoint;
	}
	else if (intent.glanceAllowed && now < glanceUntil)
	{
		hasGazeTarget = true;
		gazeTarget = glancePoint;
		speedScale = glanceSpeedScale;
	}
	else if (intent.hasGaze)
	{
		hasGazeTarget = true;
		gazeTarget = intent.gazePoint;
	}

	float wantedYaw = 0.0f;
	float wantedPitch = 0.0f;

	const vec3 toTarget = gazeTarget - EyePosition();

	if (hasGazeTarget && glm::length(toTarget) > 0.05f)
	{
		const vec3 local = MathHelper::RotateVector(glm::normalize(toTarget), npc.mesh->Rotation * -1.0f);
		const vec3 euler = MathHelper::FindLookAtRotation(vec3(0.0f), local);

		wantedYaw = AngleDifference(0.0f, euler.y);
		wantedPitch = euler.x;

		if (std::isnan(wantedYaw) || std::isnan(wantedPitch))
		{
			wantedYaw = 0.0f;
			wantedPitch = 0.0f;
		}
	}

	const NpcBodyTuning& tuning = profile->body;

	wantedYaw = std::clamp(wantedYaw, -tuning.headYawLimit, tuning.headYawLimit);
	wantedPitch = std::clamp(wantedPitch, -tuning.headPitchLimit, tuning.headPitchLimit);

	const float headSpeed = (intent.headSpeed >= 0.0f ? intent.headSpeed : tuning.headSpeed) * speedScale;

	gazeYaw = Approach(gazeYaw, wantedYaw, headSpeed * dt);
	gazePitch = Approach(gazePitch, wantedPitch, headSpeed * dt);
}
