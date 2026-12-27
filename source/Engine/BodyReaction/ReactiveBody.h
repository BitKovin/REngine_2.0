#pragma once

// The reaction of one standing character to what hits it (BODY_REACTION_DESIGN.md in this folder): single parts of the
// body turn physical, it takes steps to catch itself, and it says when it has to fall. The owner moves the capsule, turns
// the mesh into a ragdoll and pastes the pose.

#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../SkeletalMesh.hpp"
#include "ActiveBalance.h"
#include "BalanceModel.h"
#include "FallBrace.h"
#include "GetUp.h"
#include "ShotReaction.h"
#include "Topple.h"

class CharacterController;
class Entity;

class ReactiveBody
{
public:
	ReactiveBody(Entity* owner, SkeletalMesh* mesh, CharacterController* controller,
		const BodyReactionRig& rig, const BodyReactionTuning& tuning);
	~ReactiveBody();

	ReactiveBody(const ReactiveBody&) = delete;
	ReactiveBody& operator=(const ReactiveBody&) = delete;

	void LoadAssets();   // main thread, after mesh->CreateHitboxes(): rest pose heights

	// Any thread; queued and taken by the next Update.
	void Hit(const ReactionHit& hit);
	void Push(const glm::vec3& velocity);          // m/s, horizontal part used
	void ForceFall(const glm::vec3& direction, float speed);

	// Owner's update, after the animator pose and this frame's mesh transform are known.
	// True: `outPose` must be pasted. False: paste `animatedPose` as usual.
	bool Update(const AnimationPose& animatedPose, float dt, AnimationPose& outPose);

	BodyReactionState State() const { return state; }
	bool IsActive() const { return state != BodyReactionState::Upright; }
	// Stumbling, or the capture distance is at least tuning.balancingCapture. The owner then blocks crouching and running.
	bool IsBalancing() const;
	void SetCrouched(bool value) { crouched = value; }   // owner, every frame before Update
	void SetWalk(const glm::vec3& velocity) { walk = velocity; }  // owner, every frame before Update: where it wants to go
	// Owner, every frame before Update: that hand holds no wound, and when it aims it stays on what it points at.
	void SetGun(bool inHand, bool aiming) { shot.gunInHand = inHand; shot.aiming = aiming; }
	// The body is simulated, and the owner's capsule goes with it (at BodyVelocity) instead of its own walk.
	bool MovesOwner() const { return active.Active() && (state == BodyReactionState::Reacting || state == BodyReactionState::Stumbling); }
	glm::vec3 BodyVelocity() const { return MovesOwner() ? active.OwnerVelocity() : glm::vec3(0.0f); }
	float WalkShare() const { return walkShare; }                // of its own walk it still goes with
	// Thrown off its feet for the moment: it only catches itself. Pain and a limp do not keep it from fighting.
	bool Staggers() const { return state == BodyReactionState::Stumbling; }
	// A leg is hurt too badly to run or to crouch on.
	bool Limps() const { return active.Active() && active.Limps() > 0.2f; }
	glm::quat AimDisturbance() const { return aim; }
	std::vector<BodyReactionEvent> TakeEvents();

	void ApplyFallKick(const FallRequest& request); // owner switched to ragdoll
	void EnterFallen();                             // owner went to ragdoll on its own (pain knockdown, death)
	void Brace();                                   // it is awake while it falls: after the switch to ragdoll
	void GoLimp();                                  // no longer
	// Owner, every frame the get-up animation plays, after Update: `pose` is what it wants, replaced by what the body does.
	// `timeLeft`: s of the animation still to come. Shot down again, it asks for a fall like a standing body.
	void GetUpWith(AnimationPose& pose, float timeLeft, float dt);
	float GetUpPace() const { return getUp.Active() ? getUp.Pace() : 1.0f; }   // 0..1, how fast that animation may go on
	bool GettingUp() const { return getUp.Active(); }
	void OnStoodUp();                               // get-up finished
	void Reset();                                   // teleport, load, death: everything off, bodies kinematic

	// Read only, for the owner's tools and tests.
	const BalanceModel& Balance() const { return balance; }
	const FallRequest& LastFall() const { return lastFall; }   // the latest fall it asked for
	// Caught itself, and the simulated body is leaving the pose.
	bool Recovering() const { return active.Recovering(); }
	const char* WhyItFell() const { return whyItFell; }
	// 0 left, 1 right: the foot stands on its spot.
	bool FootPlanted(int foot) const { return active.FootPlanted(foot); }

private:
	int PartIndex(const hashed_string& bone) const;
	void TakeHit(const ReactionHit& hit, const AnimationPose& pose);
	void Strike(const ReactionHit& hit, int hitPart);
	void TakeWhileGettingUp(const glm::vec3* fall, float fallSpeed);   // this frame's hits and pushes; `fall`: thrown down that way

	void BeginStumble();
	bool UpdateSimulated(float dt, AnimationPose& pose);   // false: it asked for a fall
	void FinishSimulated();
	void EndStumble();
	enum class Obstacle : uint8_t { None, Trip, Over, Wall };
	// What stands at most `reach` metres from the hips that way. Trip and Over fill in `request`.
	Obstacle FindObstacle(const glm::vec3& direction, float reach, FallRequest& request, Physics::HitResult& hit) const;
	bool RunProbes(float dt);                                  // false: it asked for a fall

	void RequestFall(FallKind kind, const glm::vec3& direction, float speed, FallRequest request = FallRequest());
	void StopReacting();                                 // nothing simulated, no stumble
	glm::vec3 Backward() const;

	Entity* owner;
	SkeletalMesh* mesh;
	CharacterController* controller;
	const BodyReactionRig rig;
	const BodyReactionTuning tuning;
	BalanceModel balance;

	std::mutex queueMutex;
	std::vector<ReactionHit> queuedHits;
	std::vector<glm::vec3> queuedPushes;
	bool queuedFall = false;
	glm::vec3 queuedFallDirection = glm::vec3(0.0f);
	float queuedFallSpeed = 0.0f;

	BodyReactionState state = BodyReactionState::Upright;
	FallRequest lastFall;
	std::vector<BodyReactionEvent> events;
	bool crouched = false;
	bool wasBalancing = false;
	glm::quat aim = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	// Powered bodies.
	std::vector<ReactionPart> parts;

	// Stumble.
	ActiveBalance active;
	glm::vec3 walk = glm::vec3(0.0f);
	float walkShare = 1.0f;
	const char* whyItFell = "";
	float wallEventCooldown = 0.0f;
	glm::vec3 arrival = glm::vec3(0.0f); // m/s, the speed it had a moment ago: running into something takes it away at once
	float tripHeight = 0.0f;         // m above the feet
	float overHeight = 0.0f;

	ShotReaction shot;

	FallBrace brace;

	Topple topple;

	GetUp getUp;

	// Per frame, kept to reuse their storage.
	std::vector<ReactionHit> hits;
	std::vector<glm::vec3> pushes;
};
