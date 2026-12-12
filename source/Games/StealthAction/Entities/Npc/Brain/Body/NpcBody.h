#pragma once

// The NPC's body as the brain sees it (NPC_AI_DESIGN.md §9): the running skill writes one BodyIntent per frame and the
// body applies it: path following, pace, facing, gaze and the weapon. Movement, animation, ragdoll and doors stay in
// NpcBase; this class only gives them their orders.

#include <MathHelper.hpp>

#include "../NpcData.h"
#include "NpcMelee.h"

#include <AiPerception/Observer.h>

class NpcBase;

enum class NpcGait
{
	Stand,
	Walk,
	Run
};

// How the gun is carried.
enum class NpcWeaponState
{
	Holstered,
	Held,    // pistol_hold: out, pointed down
	Ready,   // pistol_idle: up at the chest
	Aimed,   // pistol_aim
	Sword    // the blade drawn (sword_idle, sword_walk)
};

// What the body turns to (§9.2).
enum class BodyFacing
{
	Movement,
	Entity,
	Position
};

struct BodyIntent
{
	// Movement
	bool move = false;
	vec3 destination = vec3();
	float acceptRadius = 0.5f;
	NpcGait gait = NpcGait::Walk;
	float speed = 0.0f;                  // m/s; 0 = the gait's pace from the profile

	// Straight along a flat direction at the gait's pace, with no path (a crowd that follows a flow field); wins over `move`.
	bool steer = false;
	vec3 steerDirection = vec3();

	// Facing (§9.2): the skill chooses one of three, and the body turns to it at its one turn rate.
	//   Movement: the way the body moves (standing still keeps the last facing). The default.
	//   Entity:   the entity `facingEntity`, only while the NPC sees it: NpcBody never reads the entity, Npc turns the id into the place its Mind holds
	//             and falls back to Movement when the Mind does not see it.
	//   Position: a fixed point `facingPoint`, only where facing a place is the point of the action.
	BodyFacing facing = BodyFacing::Movement;
	std::string facingEntity;
	vec3 facingPoint = vec3();

	// The facing is the point of the action and stays while the body moves: a civilian that gives ground to a gunman it watches, a gunman that
	// backs off from a hostile on top of it, a guard that keeps up with a person it questions, all keep their face on him instead of turning to
	// the way they step (NpcBody::ApplyFacing leaves it alone).
	bool facingHolds = false;

	void FaceEntity(const std::string& id)
	{
		facing = BodyFacing::Entity;
		facingEntity = id;
	}

	void FacePosition(const vec3& point)
	{
		facing = BodyFacing::Position;
		facingPoint = point;
	}

	// A throw is due (wind-up and release): the gaze and the body stay on the facing, as they do while the gun is Aimed.
	bool throwing = false;

	// Gaze: where the head looks, and whether a noticed stimulus may take it for a moment. While the gun is Aimed (or a throw is due) the head
	// is on what the body faces and neither of these counts.
	bool hasGaze = false;                // otherwise the head looks where the body faces
	vec3 gazePoint = vec3();
	bool glanceAllowed = true;           // a noticed stimulus may take the gaze for a moment (§9.2)
	float headSpeed = -1.0f;             // degrees per second the head turns at; negative: the profile's `body.headSpeed`

	NpcWeaponState weapon = NpcWeaponState::Holstered;

	bool crouch = false;                 // down on one knee (crouch_idle): looking after a body

	// Blows (17.8): the attack to start (a key of the profile's melee attacks) at the target with this id, standing guarded, and
	// how fast the body may turn (negative: the profile's rates; 0: not at all). The melee module shapes these while a blow is on.
	std::string attack;
	std::string attackTarget;
	bool guard = false;
	float turnRate = -1.0f;

	// A clip played over everything (stun, slide), and the speed every clip plays at.
	std::string action;
	float animationSpeed = 1.0f;

	bool scared = false;                 // hands up (surrender)
};

class NpcBody
{
public:

	explicit NpcBody(NpcBase& owner) : npc(owner) {}

	void Setup(const NpcProfile* newProfile)
	{
		profile = newProfile;
		melee.Setup(newProfile);
	}

	// The head turns to a noticed point for the profile's glance time.
	void Glance(const vec3& point, double now);

	// Applies the intent for this frame (before NpcBase moves the body).
	void Apply(const BodyIntent& intent, float dt, double now);

	// The observer's eye and gaze for the next perception pass: the head, so the player can read where it looks.
	void UpdateObserver(Observer& observer, float visionRangeScale) const;

	// Gaze in degrees from the body's facing, for the animator.
	float GazeYaw() const { return gazeYaw; }
	float GazePitch() const { return gazePitch; }
	vec3 GazeDirection() const;
	vec3 EyePosition() const;

	// Asked by NpcBase once a frame: where the body faces after this frame's turn toward what the skill chose (Movement, or a point).
	// `moveDirection` is the flat way the NPC is going (zero when it is not). The turn is at the body's turn rate and is the only smoothing
	// the facing gets.
	vec3 Facing(const vec3& moveDirection, float dt) const;

	// The last destination was reached (never true in the first frames after a new destination).
	bool Arrived() const { return moving && settleFrames == 0 && reachedNow; }
	bool IsMoving() const { return moving; }

	bool Glancing(double now) const { return now < glanceUntil; }

	// The point the head aims at this frame (a glance, or the intent's gaze); false when it looks where the body faces.
	bool GazeTargetPoint(vec3& point) const
	{
		if (hasGazeTarget == false) return false;
		point = gazeTarget;
		return true;
	}

	// Degrees between where the body faces and `point` (flat), 0 to 180.
	float FacingError(const vec3& point) const;

	// Degrees between where the head looks and `point` (flat), 0 to 180: what a shot leaves along.
	float GazeError(const vec3& point) const;

	// The body is walking a path or steering this frame.
	bool Travelling() const { return moving || steering; }

	// A blow, a kick or a dodge is on, or just over (the skill faces what it fights while the body slides or steps, and the slide's momentum
	// runs out): what the run-facing test leaves alone.
	bool Committed() const { return committed; }

	// The body keeps the facing the skill chose while it moves (ApplyFacing: the gun up, a blade drawn, a throw, a slide, `facingHolds`).
	bool FacingHeld() const { return facingHeld; }

	NpcWeaponState Weapon() const { return weapon; }
	bool Scared() const { return scared; }

	NpcMelee& Melee() { return melee; }
	const NpcMelee& Melee() const { return melee; }

private:

	NpcBase& npc;
	const NpcProfile* profile = nullptr;

	bool moving = false;
	bool steering = false;
	bool committed = false;
	double committedUntil = 0.0;
	bool reachedNow = false;
	int settleFrames = 0;           // path results of the frame a destination was set are not trusted (the tree did the same)
	vec3 destination = vec3();

	// What the facing rule decided this frame (Apply), turned into a direction by Facing.
	enum class FacingMode { Keep, Move, Point };
	FacingMode facingMode = FacingMode::Keep;
	bool facingHeld = false;
	vec3 facingPoint = vec3();
	float facingRate = 0.0f;

	float gazeYaw = 0.0f;
	float gazePitch = 0.0f;

	vec3 glancePoint = vec3();
	double glanceUntil = -1.0;

	// What the head aims at this frame (a glance, else the intent's gaze).
	bool hasGazeTarget = false;
	vec3 gazeTarget = vec3();

	NpcWeaponState weapon = NpcWeaponState::Holstered;

	NpcMelee melee;
	bool scared = false;
	std::string action;             // the clip this body is playing over everything, from the intent

	float PaceFor(const BodyIntent& intent) const;
	void ApplyMovement(const BodyIntent& intent);
	void ApplyFacing(const BodyIntent& intent);
	void ApplyGaze(const BodyIntent& intent, float dt, double now);
};
