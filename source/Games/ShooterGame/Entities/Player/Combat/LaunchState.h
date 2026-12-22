#pragma once

#include <glm/glm.hpp>

#include "LaunchTuning.h"

class CharacterController;

// The one `Launched` state shared by the player and enemies (COMBAT_DESIGN.md, "Universal Launched State").
//
// Every launch is an arc that reads as a thrown body (not realistic, but plausible): the push winds the speed in over a
// few frames, the horizontal speed is nearly kept in the air, gravity is lowered, a little softer over the top and
// stronger on the way down, and the landing ends in a short skid. The controller's velocity is read back every frame and
// carried on, so the physics resolves every contact (a wall takes away the speed into it, a ceiling ends the rise) and
// nothing grinds.
// - Enemies fly (ApplyFlight for the kick, ApplyEnemyBallistic for the sawed-off): the flight owns the vertical speed
//   (the controller's own gravity is off), the AI is off until it lands, skids and settles. Every player hit keeps it up
//   (Refresh): it pops back up a little and floats.
// - The player (ApplyBallistic): the velocity is set once and the controller's gravity is lowered, so air control works
//   as usual; a big launch tapers. A kick recoil also arms the post-kick float: around the top of the arc gravity eases
//   down further for LaunchTuning::FloatTime. CancelFloat() ends it (Jump, Dash, Crouch). On the ground (a level recoil,
//   or the landing) it skids out: Player scales its walking friction down while IsSkidding().
//
// Nothing here is saved: a loaded game starts with no one launched.
class LaunchState
{
public:

	// The launch velocity for a direction and a speed: LaunchTuning::UpShare of the speed goes up, the rest goes along
	// the direction flattened to the ground (its length does not matter; a zero direction gives a straight-up launch).
	static glm::vec3 MakeVelocity(const glm::vec3& direction, float speed);

	// The same for a push in any direction: the direction keeps its own up or down part (normalised), and
	// UpShare of the speed is added on top as lift. A level direction gives exactly MakeVelocity.
	// upShare is the lift (default LaunchTuning::UpShare); 0 gives a push exactly along the direction.
	static glm::vec3 MakePushVelocity(const glm::vec3& direction, float speed, float upShare = LaunchTuning::UpShare);

	bool IsLaunched() const { return mode != Mode::None; }
	float TimeLaunched() const { return timeLaunched; }
	// The player hangs in the post-kick float right now.
	bool IsFloating() const { return floating; }
	// The player's launch has reached the ground and skids out: the walking friction is scaled by
	// LaunchTuning::PlayerSkidFrictionScale until it ends.
	bool IsSkidding() const { return mode == Mode::Ballistic && skidding; }

	// Enemy: starts (or restarts, from where it is) a flight. velocity is the launch "speed": its flat part sets the
	// direction and the travel (flat speed * LaunchTuning::EnemyTravelPerSpeed, the skid included), its up part the rise
	// (up speed * EnemyRisePerSpeed, at least EnemyMinRise * liftScale; 0 = a level push slides along the ground); a
	// downward velocity drives it down. hangScale softens the top of the arc further (a super-launch). ceiling: the most
	// it may rise above where it first left the ground (a kick passes its own, much higher one).
	void ApplyFlight(CharacterController& controller, const glm::vec3& velocity, float hangScale = 1.0f, float liftScale = 1.0f, float ceiling = LaunchTuning::EnemyJuggleCeiling);

	// Player: sets the full velocity and lowers gravity to gravityScale of the controller's own until the landing.
	// postKickFloat arms the float around the top of this arc (LaunchTuning::Float*).
	void ApplyBallistic(CharacterController& controller, const glm::vec3& velocity, float gravityScale, bool postKickFloat = false);

	// Enemy: a flight that reaches this exact velocity (no distance mapping; wound in like every launch), gravity at
	// gravityScale of the controller's own and the sawed-off's drag and apex. A player hit (Refresh) lifts its vertical
	// speed to at least LaunchTuning::SawedEnemyHitPopSpeed.
	void ApplyEnemyBallistic(CharacterController& controller, const glm::vec3& velocity, float gravityScale);

	// Enemy: a point hit shoves a flying enemy a very little (LaunchTuning::EnemyImpact*): along `direction`, the way the
	// hit travelled, and slightly up (not while it slides on the ground). The hits of one frame add up to at most
	// EnemyImpactMaxSpeed. No effect when not flying, nor in the frame of the launch (the launching hit itself).
	void AddImpact(CharacterController& controller, const glm::vec3& direction);

	// A player hit on a flying enemy: it pops back up a little (never above the juggle ceiling) and floats with
	// LaunchTuning::EnemyHitHangGravityScale for at least EnemyHitHangTime. Does nothing outside a flight, in the frame of
	// the launch (the launching hit itself) or once it has landed.
	void Refresh(CharacterController& controller);

	// Ends the post-kick float (armed or running); the player stays launched until the landing.
	void CancelFloat(CharacterController& controller);

	// Enemy: the velocity it flies with this frame. While the push is still wound in this is already the full launch, so
	// what it is about to run into can be judged from the first frame.
	const glm::vec3& GetMotion() const { return motion; }

	// Once per frame. Enemies: after controller.Update(), so the velocity set here is what the next physics step uses.
	// Player: before the movement code (air control adds to the velocity set here).
	void Update(CharacterController& controller);

	// Ends the state and gives the controller back its gravity. Call it before the controller goes away.
	void Clear(CharacterController& controller);

	// Forgets the state without touching a controller (a new controller that never saw the launch).
	void Reset();

	// combat.debug 1: a red ring over everyone who is launched, a cyan one while the player floats.
	static inline bool debugEnabled = false;
	void DrawDebug(const glm::vec3& position) const;

private:

	enum class Mode { None, Ballistic, Flight };

	void UpdateBallistic(CharacterController& controller, float dt);
	void UpdateFlight(CharacterController& controller, float dt);
	// Common start of an enemy flight: the flight owns the vertical speed from here.
	void BeginFlight(CharacterController& controller, float gravity, float drag, float apexGravityScale, float hitPopSpeed);
	// The push: the controller's velocity goes from what it is now to launchVelocity over LaunchTuning::EnemyLaunchRampTime.
	// (horizontally; the vertical speed is there at once).
	void StartRamp(CharacterController& controller, const glm::vec3& launchVelocity);
	// The part of the push that belongs to this frame.
	glm::vec3 AdvanceRamp(float dt);
	// Metres this flight covers per m/s of horizontal start speed (wind-up, air and skid), for this upward start speed from
	// `height` above the ground it was launched from.
	float TravelPerSpeed(float verticalSpeed, float height) const;
	// Share of the flight's gravity for this vertical speed: softer over the top of the arc, stronger on the way down,
	// fading near the top fall speed; low while a player hit keeps it floating.
	float FlightGravityFactor(float verticalSpeed) const;
	// Share of the flight's gravity while a player hit keeps it floating.
	float HitGravityScale() const;
	void StopFloat(CharacterController& controller);
	float FloatWeight() const;
	void StoreControllerState(CharacterController& controller);

	Mode mode = Mode::None;
	float timeLaunched = 0.0f;
	bool flightFresh = false;    // launched this frame: the body has not moved along the launch yet

	// Controller state given back by Clear().
	bool controllerStateStored = false;
	float baseGravity = 0.0f;
	bool baseSuppressGravity = false;
	bool ownsSuppressGravity = false;   // only a flight turns the controller's gravity off

	// Ballistic (player)
	float ballisticGravityScale = 1.0f;
	bool floatArmed = false;
	bool floating = false;
	float floatElapsed = 0.0f;
	bool skidding = false;               // on the ground after the launch: Player's friction is lowered (IsSkidding)
	float skidTime = 0.0f;

	// Flight (enemy)
	float flightGravity = 0.0f;          // m/s^2
	float flightDrag = 0.0f;             // 1/s, horizontal
	float flightApexGravityScale = 1.0f; // of flightGravity at the very top of the arc
	float flightHitPopSpeed = 0.0f;      // m/s: what a player hit lifts the vertical speed to
	glm::vec3 rampImpulse = glm::vec3(0.0f);   // the push still being wound in: launch velocity minus the velocity it had
	float rampTime = 0.0f;               // s since the push started (counted from the first physics step)
	float rampDelivered = 1.0f;          // 0..1 of rampImpulse added so far; 1 = the push is done, the arc runs
	glm::vec3 motion = glm::vec3(0.0f);  // see GetMotion
	bool flightAirborne = false;         // it has left the ground during this flight (on the ground after that: the landing skid)
	bool flightLanded = false;           // ...and come down again: it skids and settles
	float hitHangLeft = 0.0f;            // s: a player hit keeps the apex gravity on this long
	glm::vec3 pendingImpact = glm::vec3(0.0f);   // the shoves of this frame's hits, added in the next Update
	float launchFloorY = 0.0f;           // where it first left the ground (center height), for the juggle ceiling
};
