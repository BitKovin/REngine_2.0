#include "LaunchState.h"
#include "LaunchTuning.h"

#include <Character/CharacterController.h>
#include <DebugDraw.hpp>
#include <MathHelper.hpp>
#include <Time.hpp>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace
{
	// 0 at the very top of an arc (no vertical speed), 1 from `band` m/s up or down, smooth in between.
	float AwayFromApex(float verticalSpeed, float band)
	{
		if (band <= 0.0f) return 1.0f;
		return glm::smoothstep(0.0f, 1.0f, std::abs(verticalSpeed) / band);
	}
}

glm::vec3 LaunchState::MakeVelocity(const glm::vec3& direction, float speed)
{
	glm::vec3 flat(direction.x, 0.0f, direction.z);
	const float length = glm::length(flat);
	flat = length > 0.001f ? flat / length : glm::vec3(0.0f);

	return flat * (speed * (1.0f - LaunchTuning::UpShare)) + glm::vec3(0.0f, speed * LaunchTuning::UpShare, 0.0f);
}

glm::vec3 LaunchState::MakePushVelocity(const glm::vec3& direction, float speed, float upShare)
{
	const float length = glm::length(direction);
	const glm::vec3 unit = length > 0.001f ? direction / length : glm::vec3(0.0f);

	return unit * (speed * (1.0f - upShare)) + glm::vec3(0.0f, speed * upShare, 0.0f);
}

void LaunchState::StoreControllerState(CharacterController& controller)
{
	if (controllerStateStored) return;

	baseGravity = controller.gravity;
	baseSuppressGravity = controller.suppressGravity;
	controllerStateStored = true;
}

// ── Enemy: flight ───────────────────────────────────────────────────────────

void LaunchState::BeginFlight(CharacterController& controller, float gravity, float drag, float apexGravityScale, float hitPopSpeed)
{
	// A relaunch in the air keeps the first floor height, so juggling cannot carry it into the sky.
	if (mode != Mode::Flight)
		launchFloorY = controller.GetPosition().y;

	StoreControllerState(controller);
	controller.suppressGravity = true;   // the flight owns the vertical speed, like the ladder does
	ownsSuppressGravity = true;

	mode = Mode::Flight;
	timeLaunched = 0.0f;
	flightFresh = true;
	floating = false;
	floatArmed = false;
	floatElapsed = 0.0f;
	skidding = false;
	skidTime = 0.0f;

	flightGravity = std::max(gravity, 0.0f);
	flightDrag = std::max(drag, 0.0f);
	flightApexGravityScale = std::clamp(apexGravityScale, 0.05f, 1.0f);
	flightHitPopSpeed = std::max(hitPopSpeed, 0.0f);
	flightAirborne = false;
	flightLanded = false;
	hitHangLeft = 0.0f;
	pendingImpact = glm::vec3(0.0f);
}

void LaunchState::StartRamp(CharacterController& controller, const glm::vec3& launchVelocity)
{
	// The vertical speed comes at once, like a jump: wound in from zero it would not get the body off the ground (the
	// controller holds a standing body down until it rises). Only the horizontal push is wound in.
	const glm::vec3 current = controller.GetVelocity();
	motion = launchVelocity;
	rampTime = 0.0f;

	if (LaunchTuning::EnemyLaunchRampTime <= 0.0f)
	{
		rampImpulse = glm::vec3(0.0f);
		rampDelivered = 1.0f;
		controller.SetVelocity(launchVelocity);
		return;
	}

	rampImpulse = MathHelper::XZ(launchVelocity - current);
	rampDelivered = 0.0f;
	controller.SetVelocity(glm::vec3(current.x, launchVelocity.y, current.z));
}

glm::vec3 LaunchState::AdvanceRamp(float dt)
{
	if (rampDelivered >= 1.0f) return glm::vec3(0.0f);

	rampTime += dt;
	const float before = rampDelivered;
	rampDelivered = glm::smoothstep(0.0f, 1.0f, rampTime / LaunchTuning::EnemyLaunchRampTime);
	return rampImpulse * (rampDelivered - before);
}

float LaunchState::TravelPerSpeed(float verticalSpeed, float height) const
{
	// The arc only depends on the vertical speed, so its air time can be played through ahead (not on whether walls or
	// ledges will be in the way).
	constexpr float step = 1.0f / 120.0f;
	float time = 0.0f;
	float speed = verticalSpeed;
	float y = height;

	while (time < LaunchTuning::EnemyMaxAirTime)
	{
		speed -= flightGravity * FlightGravityFactor(speed) * step;
		y += speed * step;
		time += step;
		if (y <= 0.0f && speed <= 0.0f) break;
	}

	// The wind-up covers half its time's worth, the air tapers with the drag, the skid takes the rest.
	const float left = std::exp(-flightDrag * time);
	const float air = flightDrag > 0.0f ? (1.0f - left) / flightDrag : time;
	return LaunchTuning::EnemyLaunchRampTime * 0.5f + air + left / LaunchTuning::EnemyLandingFriction;
}

void LaunchState::ApplyFlight(CharacterController& controller, const glm::vec3& velocity, float hangScale, float liftScale, float ceiling)
{
	const float gravity = LaunchTuning::EnemyFlightGravity;
	const float apexScale = LaunchTuning::EnemyApexGravityScale / std::max(hangScale, 0.05f);
	// A pop of EnemyHitPopHeight under the gravity a hit floats with.
	const float hitGravityScale = std::min(std::clamp(apexScale, 0.05f, 1.0f), LaunchTuning::EnemyHitHangGravityScale);
	const float hitPop = std::sqrt(2.0f * gravity * hitGravityScale * LaunchTuning::EnemyHitPopHeight);

	BeginFlight(controller, gravity, LaunchTuning::EnemyFlightDrag, apexScale, hitPop);

	const glm::vec3 flat = MathHelper::XZ(velocity);
	const float flatSpeed = glm::length(flat);
	const glm::vec3 direction = flatSpeed > 0.001f ? flat / flatSpeed : glm::vec3(0.0f);
	const float travel = flatSpeed * LaunchTuning::EnemyTravelPerSpeed;
	glm::vec3 start(0.0f);

	if (velocity.y >= 0.0f)
	{
		// Up: the speed that rises `rise` under the flight gravity (the softer apex adds a little on top).
		const float room = std::max(0.0f, launchFloorY + ceiling - controller.GetPosition().y);
		const float rise = std::min(std::max(LaunchTuning::EnemyMinRise * std::max(liftScale, 0.0f), velocity.y * LaunchTuning::EnemyRisePerSpeed), room);
		start.y = std::sqrt(2.0f * gravity * rise);

		// Horizontal: the speed that covers `travel`, all of it included (never more than the launch speed itself).
		if (travel > 0.01f)
		{
			const bool slides = controller.onGround && rise <= 0.0f;
			const float settle = LaunchTuning::EnemySettleSpeed;
			const float speed = slides
				? std::sqrt(2.0f * LaunchTuning::EnemySlideDecel * travel + settle * settle)
				: travel / TravelPerSpeed(start.y, std::max(0.0f, controller.GetPosition().y - launchFloorY));
			start += direction * std::min(speed, flatSpeed);
		}
	}
	else
	{
		// Pushed downward (with room below, or it would not fly): driven along the push at once, capped by the fall.
		start = velocity * std::min(1.0f, LaunchTuning::EnemyMaxSpikeSpeed / -velocity.y);
	}

	StartRamp(controller, start);
}

void LaunchState::ApplyEnemyBallistic(CharacterController& controller, const glm::vec3& velocity, float gravityScale)
{
	StoreControllerState(controller);   // first, so baseGravity is the controller's own

	BeginFlight(controller, baseGravity * gravityScale, LaunchTuning::SawedEnemyDrag, LaunchTuning::SawedEnemyApexGravityScale,
		LaunchTuning::SawedEnemyHitPopSpeed);

	StartRamp(controller, velocity);
}

void LaunchState::Refresh(CharacterController& controller)
{
	// Not in the frame of the launch: the hit that launched it (the kick's own damage) must not change its arc (a light
	// kick has no lift and gets none from its own hit).
	if (mode != Mode::Flight || flightLanded || flightFresh) return;

	hitHangLeft = std::max(hitHangLeft, LaunchTuning::EnemyHitHangTime);

	// vy = max(vy, small pop): it goes back up a little and floats, never higher than the juggle ceiling.
	glm::vec3 velocity = controller.GetVelocity();
	if (velocity.y >= flightHitPopSpeed) return;

	const float room = std::max(0.0f, launchFloorY + LaunchTuning::EnemyJuggleCeiling - controller.GetPosition().y);
	const float maxPop = std::sqrt(2.0f * flightGravity * HitGravityScale() * room);
	velocity.y = std::max(velocity.y, std::min(flightHitPopSpeed, maxPop));
	controller.SetVelocity(velocity);
}

void LaunchState::AddImpact(CharacterController& controller, const glm::vec3& direction)
{
	// Not the launching hit itself (the launch is its effect), and no lift for one still sliding along the ground.
	if (mode != Mode::Flight || flightFresh) return;

	glm::vec3 flat = MathHelper::XZ(direction);
	const float flatLength = glm::length(flat);
	flat = flatLength > 0.001f ? flat / flatLength : glm::vec3(0.0f);

	const float up = controller.onGround ? 0.0f : LaunchTuning::EnemyImpactUpSpeed;
	pendingImpact += flat * LaunchTuning::EnemyImpactSpeed + glm::vec3(0.0f, up, 0.0f);
	const float speed = glm::length(pendingImpact);
	if (speed > LaunchTuning::EnemyImpactMaxSpeed)
		pendingImpact *= LaunchTuning::EnemyImpactMaxSpeed / speed;
}

float LaunchState::HitGravityScale() const
{
	// Never firmer than the arc's own top (a super-launch floats lower still).
	return std::min(flightApexGravityScale, LaunchTuning::EnemyHitHangGravityScale);
}

float LaunchState::FlightGravityFactor(float verticalSpeed) const
{
	// Low around the top of the arc, full on the way up, stronger on the way down: it rounds off without stopping and
	// comes down with weight.
	const float full = verticalSpeed < 0.0f ? LaunchTuning::EnemyFallGravityScale : 1.0f;
	float factor = glm::mix(flightApexGravityScale, full, AwayFromApex(verticalSpeed, LaunchTuning::EnemyApexBand));

	// A player hit keeps it floating (only once it is no longer rising fast: a hit on the way up does not carry it higher).
	if (hitHangLeft > 0.0f && verticalSpeed < LaunchTuning::EnemyApexBand)
		factor = HitGravityScale();

	// The fall approaches its top speed softly. A spike that starts faster keeps its speed.
	if (verticalSpeed < 0.0f && LaunchTuning::EnemyMaxFallSpeed > 0.0f)
	{
		const float r = -verticalSpeed / LaunchTuning::EnemyMaxFallSpeed;
		factor *= std::max(0.0f, 1.0f - r * r);
	}

	return factor;
}

void LaunchState::UpdateFlight(CharacterController& controller, float dt)
{
	const glm::vec3 push = AdvanceRamp(dt);

	// The physics step that moves the body along the launch velocity comes at the start of the next frame: only the push
	// starts, there is nothing to carry on yet (the hits of this frame wait in pendingImpact).
	if (flightFresh)
	{
		flightFresh = false;
		controller.SetVelocity(controller.GetVelocity() + push);
		return;
	}

	timeLaunched += dt;
	hitHangLeft = std::max(0.0f, hitHangLeft - dt);

	// What the physics left of last frame's velocity: a wall took its part, a ceiling stopped the rise, the controller
	// zeroed the vertical speed on the ground.
	const glm::vec3 velocity = controller.GetVelocity();
	const bool grounded = controller.onGround;

	if (!grounded)
		flightAirborne = true;
	else if (flightAirborne && timeLaunched > LaunchTuning::EnemyMinAirTime)
		flightLanded = true;

	glm::vec3 flat = MathHelper::XZ(velocity) + push;
	float vertical = velocity.y;

	// Drag, friction and gravity wait until the push is all there.
	const bool pushed = rampDelivered >= 1.0f;
	if (pushed)
	{
		if (grounded && !flightLanded && vertical <= 0.01f)
		{
			// Never left the ground (a level push): it slides to a stop.
			const float speed = glm::length(flat);
			if (speed > 0.0001f)
				flat *= std::max(0.0f, speed - LaunchTuning::EnemySlideDecel * dt) / speed;
		}
		else
		{
			// In the air it tapers with the flight's drag; after a landing a short skid.
			flat *= std::exp(-(flightLanded ? LaunchTuning::EnemyLandingFriction : flightDrag) * dt);
		}

		// The flight's gravity, shaped around the top of the arc. On the ground the controller holds it.
		if (!grounded)
			vertical -= flightGravity * FlightGravityFactor(vertical) * dt;
	}

	flat += MathHelper::XZ(pendingImpact);
	vertical += pendingImpact.y;
	pendingImpact = glm::vec3(0.0f);

	// On the ground and nearly still (a landed flight after its skid, or a level push that has slid out): the AI takes over.
	const bool settled = pushed && grounded && vertical <= 0.01f && timeLaunched > LaunchTuning::EnemyMinAirTime
		&& glm::length(flat) < LaunchTuning::EnemySettleSpeed;
	if (settled || timeLaunched > LaunchTuning::EnemyMaxAirTime)
	{
		controller.SetVelocity(glm::vec3(0.0f, std::min(velocity.y, 0.0f), 0.0f));
		Clear(controller);
		return;
	}

	controller.SetVelocity(glm::vec3(flat.x, vertical, flat.z));
	motion = glm::vec3(flat.x, vertical, flat.z) + rampImpulse * (1.0f - rampDelivered);
}

// ── Player: physical launch and the post-kick float ─────────────────────────

void LaunchState::ApplyBallistic(CharacterController& controller, const glm::vec3& velocity, float gravityScale, bool postKickFloat)
{
	StoreControllerState(controller);

	mode = Mode::Ballistic;
	timeLaunched = 0.0f;
	flightFresh = false;
	skidding = controller.onGround && velocity.y <= 0.01f;
	ballisticGravityScale = skidding ? 1.0f : gravityScale;   // a launch along the ground never flies
	skidTime = 0.0f;
	floating = false;
	floatArmed = postKickFloat && !skidding;
	floatElapsed = 0.0f;
	pendingImpact = glm::vec3(0.0f);

	controller.gravity = baseGravity * ballisticGravityScale;
	controller.SetVelocity(velocity);
}

void LaunchState::CancelFloat(CharacterController& controller)
{
	if (mode != Mode::Ballistic) return;
	if (floating || floatArmed)
		StopFloat(controller);
}

void LaunchState::StopFloat(CharacterController& controller)
{
	floating = false;
	floatArmed = false;
	floatElapsed = 0.0f;

	if (controllerStateStored)
		controller.gravity = baseGravity * ballisticGravityScale;
}

float LaunchState::FloatWeight() const
{
	// 0 -> 1 over the ease in, 1 in the middle, 1 -> 0 over the ease out; smoothstep on both ends, so neither the
	// start nor the end of the float can be felt as a step.
	const float in = LaunchTuning::FloatEaseInTime > 0.0f ? std::clamp(floatElapsed / LaunchTuning::FloatEaseInTime, 0.0f, 1.0f) : 1.0f;
	const float out = LaunchTuning::FloatEaseOutTime > 0.0f
		? std::clamp((LaunchTuning::FloatTime - floatElapsed) / LaunchTuning::FloatEaseOutTime, 0.0f, 1.0f) : 1.0f;
	const float w = std::min(in, out);
	return w * w * (3.0f - 2.0f * w);
}

void LaunchState::UpdateBallistic(CharacterController& controller, float dt)
{
	timeLaunched += dt;

	glm::vec3 velocity = controller.GetVelocity();

	// Isotropic launch drag: damp horizontal and upward speed together so vertical launches are not stronger than
	// horizontal ones and angled launches keep their direction. Downward fall speed is left untouched.
	glm::vec3 dragVec(velocity.x, std::max(velocity.y, 0.0f), velocity.z);
	const float dragSpeed = glm::length(dragVec);
	if (dragSpeed > LaunchTuning::PlayerLaunchDragFloor)
	{
		const float excess = (dragSpeed - LaunchTuning::PlayerLaunchDragFloor) * std::exp(-LaunchTuning::PlayerLaunchDrag * dt);
		const float scale = (LaunchTuning::PlayerLaunchDragFloor + excess) / dragSpeed;
		velocity.x *= scale;
		velocity.z *= scale;
		if (velocity.y > 0.0f)
			velocity.y *= scale;
		controller.SetVelocity(velocity);
	}

	if (skidding)
	{
		if (!controller.onGround)
		{
			// It has landed and leaves the ground again (a jump, a ledge): that is no part of the launch.
			Clear(controller);
			return;
		}
		else
		{
			skidTime += dt;
			if (glm::length(MathHelper::XZ(velocity)) < LaunchTuning::PlayerSkidEndSpeed
				|| skidTime >= LaunchTuning::PlayerSkidMaxTime
				|| timeLaunched > LaunchTuning::PlayerMaxAirTime)
			{
				Clear(controller);
			}
			return;
		}
	}

	// The float starts as the rise slows near the top of the arc (or at once when the launch has no rise to wait for).
	if (floatArmed && !floating && velocity.y <= LaunchTuning::FloatApexBand)
	{
		floating = true;
		floatArmed = false;
		floatElapsed = 0.0f;
	}

	if (floating)
	{
		floatElapsed += dt;
		if (floatElapsed >= LaunchTuning::FloatTime)
		{
			StopFloat(controller);   // the weight is already back at 0 here: nothing changes in one step
		}
		else
		{
			// Strongest at the very top, gone again once the fall is under way: gravity only, the motion is not damped.
			const float w = FloatWeight() * (1.0f - AwayFromApex(velocity.y, LaunchTuning::FloatApexBand));
			controller.gravity = baseGravity * glm::mix(ballisticGravityScale, LaunchTuning::FloatGravityScale, w);
		}
	}

	if (timeLaunched > LaunchTuning::PlayerMaxAirTime)
	{
		Clear(controller);
		return;
	}

	const bool landed = timeLaunched > LaunchTuning::PlayerMinAirTime && controller.onGround;
	if (landed)
	{
		// The low gravity belongs to the flight only: it is over, whatever the skid does.
		ballisticGravityScale = 1.0f;
		StopFloat(controller);
		if (glm::length(MathHelper::XZ(velocity)) < LaunchTuning::PlayerSkidEndSpeed)
		{
			Clear(controller);
			return;
		}

		skidding = true;
		skidTime = 0.0f;
	}
}

// ── Shared ──────────────────────────────────────────────────────────────────

void LaunchState::Update(CharacterController& controller)
{
	if (mode == Mode::None) return;

	const float dt = Time::DeltaTimeF;
	if (dt <= 0.0f) return;   // paused: nothing moves, so nothing is commanded

	if (mode == Mode::Flight)
		UpdateFlight(controller, dt);
	else
		UpdateBallistic(controller, dt);
}

void LaunchState::Clear(CharacterController& controller)
{
	if (controllerStateStored)
	{
		controller.gravity = baseGravity;
		if (ownsSuppressGravity)
			controller.suppressGravity = baseSuppressGravity;
	}

	Reset();
}

void LaunchState::Reset()
{
	mode = Mode::None;
	timeLaunched = 0.0f;
	flightFresh = false;
	controllerStateStored = false;
	ownsSuppressGravity = false;
	floatArmed = false;
	floating = false;
	floatElapsed = 0.0f;
	skidding = false;
	skidTime = 0.0f;
	flightAirborne = false;
	flightLanded = false;
	hitHangLeft = 0.0f;
	pendingImpact = glm::vec3(0.0f);
	rampImpulse = glm::vec3(0.0f);
	rampTime = 0.0f;
	rampDelivered = 1.0f;
	motion = glm::vec3(0.0f);
}

void LaunchState::DrawDebug(const glm::vec3& position) const
{
	if (!debugEnabled || !IsLaunched()) return;

	constexpr int segments = 16;
	constexpr float radius = 0.45f;
	const glm::vec3 center = position + glm::vec3(0.0f, 1.3f, 0.0f);
	const uint32_t color = floating ? DebugColor::Cyan : DebugColor::Red;

	for (int i = 0; i < segments; i++)
	{
		const float a0 = glm::two_pi<float>() * (float)i / segments;
		const float a1 = glm::two_pi<float>() * (float)(i + 1) / segments;

		DebugDraw::Line(center + glm::vec3(std::cos(a0), 0.0f, std::sin(a0)) * radius,
			center + glm::vec3(std::cos(a1), 0.0f, std::sin(a1)) * radius,
			0.05f, 0.03f, color);
	}
}