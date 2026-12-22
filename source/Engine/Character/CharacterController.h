#pragma once
#include "../Physics.h"
#include "../Entity.h"
#include <vector>
#include <algorithm>
#include <EntityHandle.h>

enum class CharacterControllerMovementQuality
{

	Player = 0,// Huge amount of shape casts, but very smooth movement. Use for player characters.
	NpcGeneric = 1, // One shape cast, few line casts when on slope.
	NpcLowQuality = 2 // One line cast, even less line casts, line casts only on steep slope.

};

class CharacterController
{
public:
	CharacterController();
	virtual ~CharacterController();

	virtual void Init(Entity* owner, vec3 position, float radius = 0.5, float height = 1.8, float mass = 30);

	void Destroy();

	virtual void Update(float deltaTime);

	vec3 GetPosition();
	vec3 GetSmoothPosition();
	void SetPosition(vec3 position);
	void SetSmoothPosition(vec3 position);

	vec3 GetSmoothOffset();

	void UpdateSmoothPosition(float deltaTime);

	virtual vec3 GetVelocity();
	virtual void SetVelocity(vec3 vel);

	Body* body = nullptr;
	Body* sensorBody = nullptr;

	BodyID standingOnBody;
	EntityHandle standingOnEntity;

	float gravity = 25;

	float stepHeight = 0.4;

	bool allowSleep = false;

	float height = 1.8;
	float radius = 0.4;

	vec3 currentGroundNormal = vec3(0.0f, 1.0f, 0.0f);

	float groundMaxAngle = 40;

	// Standing needs walkable ground within this fraction of the radius from the center, or ground on all sides of
	// the center. Ground only off to one side (a narrow sill along a wall, the corner of a post) cannot hold the
	// character: it slides off instead of perching on the edge.
	float ledgeSupportFraction = 0.5f;

	float stepSmoothingSpeed = 15.0f;

	bool onGround = false;

	float cameraHeightStanding = 1.6f;
	float cameraHeightCrouching = 0.8f;
	float crouchHeight = 0.80f;

	CharacterControllerMovementQuality movementQuality = CharacterControllerMovementQuality::Player;

	float GetCameraHeight();
	// Puts the eased camera height (above the feet) here; Update() eases it on from there to the standing or crouching one.
	void SetCameraHeight(float cameraHeight) { currentCameraHeight = cameraHeight; }

	void Crouch();
	void UnCrouch();

	static float GroundAngleRad(const glm::vec3& normal);

	/// Same, but returns degrees.
	static float GroundAngleDeg(const glm::vec3& normal);

	float heightSmoothOffset = 0;

	BodyType GetCollisionMask()
	{
		return Physics::GetCollisionMask(body);
	}

	void SetCollisionMask(BodyType mask)
	{
		Physics::SetCollisionMask(body, mask);
	}

	// Pass through every other character (and not push them): the mask loses CharacterCapsule, the stacking push is off,
	// and an ignore pair is added with each character that exists now (the mask alone is not enough: two bodies collide
	// when EITHER side's mask accepts the other's group, and the other characters still accept this one). Turn it off to
	// get the old mask and the pairs back. Characters that spawn while it is on are not covered.
	void SetIgnoreCharacters(bool ignore);
	bool IsIgnoringCharacters() const { return ignoringCharacters; }

	void SetBodyType(BodyType type)
	{
		Physics::SetBodyType(body, type);
	}

	bool isCrouched = false;

	// When true the ground snap is skipped: the body stays where it is put (SetPosition), however far above the ground
	// that is, instead of being swept back down to the standing height every update (and the visual smoothing that adds).
	// For code that places the character itself every frame (the kick's orbit).
	bool disableGroundSnap = false;

	// ── Ladder mode ───────────────────────────────────────────────────────────
	// When true, CharacterController::Update() skips manual gravity integration
	// so the ladder code has sole control over vertical velocity.
	// Call SetLadderMode(true/false) — it also rebuilds the physics body with
	// stepHeight = 0 so the capsule bottom sits flush with the player's feet
	// and can't catch on platform corners during descent.
	bool suppressGravity = false;
	bool isOnLadder = false;
	void SetLadderMode(bool enabled);

	// Registry of all live CharacterControllers. Populated in Init(), removed in destructor.
	static std::vector<CharacterController*> s_allControllers;

protected:

	// Exposed to subclasses (e.g. QuakeCharacterController) so alternate
	// movement implementations can reuse the existing ground-sampling,
	// character-stacking, and camera-smoothing logic instead of
	// reimplementing it. Platform-attach state below is protected (not
	// private) for the same reason: it's tightly coupled to the base
	// class's own velocity-integration order, so a subclass with a
	// different integration order (e.g. QuakeCharacterController) has to
	// re-sequence it rather than call a shared helper -- but it still
	// needs read/write access to reuse it instead of reimplementing its
	// own parallel copy.
	float currentCameraHeight = 0.0f;
	float targetCameraHeight = 0.0f;

	void UpdateGroundCheck(bool& hitsGround, float& calculatedCharacterHeight, bool& canStand, vec3& walkableNormal, vec3& notWalkableNormal);

	bool CheckGroundAt(vec3 location, float radius, float& height, bool& canStand, vec3& normal, const Body** hitBody, Entity** hitEntity = nullptr, vec3* hitPoint = nullptr);

	// From the last UpdateGroundCheck: horizontal offset from the center to the walkable ground under the feet
	// (zero when there is none, or it is all around the center). Points at the edge the character slides off.
	vec3 groundSupportOffset = vec3(0.0f);

	// Detects characters we are standing on, manages AddIgnorePair/RemoveIgnorePair,
	// and applies horizontal separation impulses to both bodies.
	void UpdateCharacterStacking(float deltaTime);

protected:

	Entity* owner = nullptr;
	float standingHeight = 1.8f;

	// Saved before SetLadderMode(true) zeroes stepHeight; restored on exit.
	float savedStepHeight = 0.4f;

	// SetIgnoreCharacters: the mask to give back and the ignore pairs to remove (this body and its sensor with the others').
	bool ignoringCharacters = false;
	BodyType maskBeforeIgnoringCharacters = BodyType::GroupCharacter;
	std::vector<std::pair<BodyID, BodyID>> ignoredCharacterPairs;

	BodyID lastStandingOnBody = BodyID();
	glm::vec3 baseLocalAttachPoint = glm::vec3(0.0f);
	glm::vec3 prevAttachWorldPos = glm::vec3(0.0f);
	glm::quat prevBaseRotation = glm::quat(1, 0, 0, 0);
	glm::vec3 prevBasePosition = glm::vec3(0.0f);
	glm::vec3 lastPlatformVelocity = glm::vec3(0.0f);
	bool wasOnPlatform = false;

	// BodyIDs of character bodies we have an active AddIgnorePair with.
	// This controller is always the "top" character in the pair.
	std::vector<BodyID> activeIgnorePairs;
	std::unordered_map<BodyID, Delay> removeCollisionCooldown;

	// Per-update scratch (capacity kept): stacking candidates from the broadphase, the ones below us.
	std::vector<BodyID> stackingCandidates;
	std::vector<BodyID> stackedBelow;
	std::vector<Entity*> groundTraceIgnore;   // { owner }: ground traces skip the owner's other bodies

	bool CanStandUp();
	// Whether the body can rise by `rise` without hitting anything above it (5 cm of slack at the top and the sides).
	bool HasRoomAbove(float rise);
	// Direction (horizontal, unit) to move the body off edges hooking the rim of its rounded bottom, and how far
	// (`clearance`); zero when none does, or they are on all sides.
	vec3 AwayFromEdgeUnderRim(float& clearance);
	std::vector<vec3> edgeContacts;   // scratch for AwayFromEdgeUnderRim (capacity kept)
	void TagBodies();   // marks body / sensorBody as this controller's (BodyData::characterController)
	static CharacterController* ControllerOf(const BodyID& id);

};