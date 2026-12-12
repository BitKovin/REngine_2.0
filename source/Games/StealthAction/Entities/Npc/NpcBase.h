#pragma once

// The body of every NPC: the character controller, the mesh and its animator, damage and the ragdoll, movement along a
// path, doors, and the task points of the schedule. It makes no decisions: the brain (Npc, Brain/) fills in the hooks at the
// bottom, and the only NPC class is Npc (NPC_AI_DESIGN.md).

#include <Entity.h>
#include <EntityHandle.h>
#include <MathHelper.hpp>
#include <Camera.h>
#include <SkeletalMesh.hpp>
#include <AssetRegistry.h>

#include <Navigation/PathFollowQuery.h>

#include <SoundSystem/SoundManager.hpp>
#include <Entities/SoundPlayer.h>
#include <Delay.hpp>

#include "Animators/NpcAnimatorBase.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <AiPerception/Observer.h>
#include <AiPerception/ObservationTarget.h>

#include <Character/CharacterController.h>

#include "../../Ai/NpcTasks/TaskState.h"

#include <memory>
#include <string>
#include <vector>

class TaskPoint;

class NpcBase : public Entity
{

	friend class NpcBody; // the brain's body (Brain/Body/NpcBody.h) drives the movement fields below

protected:

	CharacterController* controller = nullptr;

	SoundPlayer* VoiceSoundPlayer = nullptr;

	float speed = 2.0;

	bool dead = false;

	AnimationState animationStateSaveData;

	Animation* getFromRagdollAnimation = nullptr;
	AnimationPose ragdollPose;

	AnimationState getFromRagdollAnimationSaveState;

	vec3 desiredTargetLocation = vec3();

	Delay tickIntervalDelay;

	std::string fractionTag = "citizen";

	std::shared_ptr<ObservationTarget> observationTarget;

	StaticMesh* weaponMesh = nullptr;

	bool stunnedRagdoll = false;
	Delay stunnedRagdollDelay;
	bool returningFromRagdoll = false;

	std::string modelPath = "GameData/models/npc/base.glb";

	// The brain asks for a crouch; the controller changes its shape on the main thread (ApplyStance).
	bool crouchRequested = false;

	// Blows on other entities, queued from the brain's thread and applied in LateUpdate (main thread) so no worker thread
	// writes another entity.
	struct PendingMeleeHit
	{
		std::string targetId;
		float damage = 0.0f;
		vec3 point{};
		vec3 direction{};
		std::string bone;
		vec3 knockback{}; // velocity given to a player target
	};
	std::vector<PendingMeleeHit> pendingMeleeHits;

	std::string defaultTask = "np_0_0";

	std::string scheduledTask = "";
	std::string DesiredTask = "defaultTask";

private:

	vec3 ragdollPelvisWorldPos = vec3();
	float pelvisBlendTimer = 0.0f;

public:

	std::shared_ptr<Observer> observer;

	vec3 desiredDirection = vec3();
	vec3 movingDirection = vec3();

	// Walking straight along a flat direction instead of along a navmesh path (a crowd that follows a flow field has no path of its own); zero
	// when the NPC follows its path. The brain sets it every frame it wants it (NpcBody).
	vec3 steerDirection = vec3();

	float Height = 1.8f;

	// The task point (Ai/TaskPoint.h) the NPC has, and how the brain stands to it (NPC_AI_DESIGN.md 25.12): the routine skill has the body
	// (DoingTask), or another skill wants it and the task is to finish what it must first (taskWrapUp). The brain writes both, the main
	// thread (UpdateTask) reads them.
	bool DoingTask = true;
	bool taskWrapUp = false;

	std::unique_ptr<NpcAnimatorBase> animator = 0;

	SkeletalMesh* mesh = nullptr;

	TaskState taskState;
	EntityHandle taskPoint;
	bool taskArrived = false; // the walk to the point's target is over (the brain says so, the main thread tells the point)

	PathFollowQuery pathFollow;

	std::string SimulationId;

	NpcBase();

	~NpcBase();

	void SetupSoundPlayer(SoundPlayer* soundPlayer)
	{
		soundPlayer->MaxDistance = 40;
		soundPlayer->Volume = 1.0;
		soundPlayer->MinDistance = 0.5;
	}

	void FromData(EntityData data);

	void Death();

	void OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);
	void OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;

	// What a hit does once its damage is final (hit zone multiplier already applied or deliberately left out).
	void ApplyPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon);

	void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);

	bool isStunned();

	void StartStunnedRagdoll();
	void UpdateStunnedReturn();

	void StartReturnFromRagdoll();
	void UpdateReturnFromRagdoll();

	void Destroy();

	void Update();

	void AsyncUpdate();
	void UpdateWeaponMesh();

	void LateUpdate();

	void UpdateDoorUpdate();
	void OpenDoorsAlong(const std::vector<vec3>& path);

	vec3 GetControllerVelocity() const { return controller ? controller->GetVelocity() : vec3(0); }
	bool IsCrouched() const { return controller && controller->isCrouched; }
	bool CrouchRequested() const { return crouchRequested; }  // what the brain asked for this frame (the tests read it)
	const std::string& GetFractionTag() const { return fractionTag; }
	bool IsDead() const { return dead; }
	// The body is being put back on its feet after a ragdoll, and is turned the way it fell while it does (the tests read it).
	bool ReturningFromRagdoll() const { return returningFromRagdoll; }

	// Where a perfect shot at this entity would go (its body, led by how it moves, for a bullet of this speed).
	vec3 AimPointAt(Entity& target, float bulletSpeed) const;

	// Where a bullet leaves the gun.
	vec3 MuzzlePosition() const { return weaponMesh->Position; }

	// How high the muzzle is over the floor the NPC stands on.
	float MuzzleHeight() const { return weaponMesh->Position.y - (Position.y - controller->height * 0.5f); }

	// Fires one bullet at aimPoint with the fire animation.
	void FireShot(const vec3& aimPoint, float damage, float speed);

	// A blow on another entity (damage, and the velocity it throws a player with), applied on the main thread.
	void QueueMeleeHit(const std::string& targetId, float damage, vec3 point, vec3 direction, const std::string& bone, vec3 knockback = vec3(0));

	void Serialize(json& target);
	void Deserialize(json& source);

	void PrepareToStartMovement();
	void StopMovement();
	void MoveTo(const vec3& target, float acceptanceRadius);

	// A task point's walk is over (the routine skill calls it when the path follower arrived).
	void Task_TargetReached();

	TaskState& GetTaskStateRef();
	TaskPoint* CurrentTaskPoint();

	void StartTask(const std::string& taskName);
	void StopTask();
	void UpdateTask();

	// ── Action animation ──────────────────────────────────────────────────────
	// Thin wrappers over NpcAnimatorBase for stun and attack clips.
	void  PlayActionAnimation(const std::string& name, bool loop = false,
	                          float blendIn = 0.3f, float blendOut = 0.3f);
	bool  IsPlayingActionAnimation() const;
	void  StopActionAnimation();
	float GetActionAnimationRemainingTime() const;

	// A bullet passed close: the brain decides what it makes of it.
	virtual void OnNearMiss(Entity* shooter) = 0;

	// Whether the NPC is on duty: alive, awake and itself (not possessed or mesmerized). Off duty it holds no task point.
	virtual bool CanAct() const = 0;

	// In a fight: what blows and shots test against is posed every frame, on screen or not.
	virtual bool InFight() const = 0;

protected:

	void UpdateAnimations(bool forceFullUpdate = false);

	// The steps of AsyncUpdate, in order.
	void TickTheController();
	void UpdateWhileDead();
	void PutTheVoiceOnTheHead();
	void StunInPlace();
	void MoveThisFrame();
	void PlaceTheMesh();
	void RefreshHitboxes();
	void TickTheHitboxDelay();

	// The steps of MoveThisFrame, in order.
	void FollowThePath(bool steering, vec3& moveDirection);
	void SlowToAStop();
	void FaceTheWayItGoes(const vec3& moveDirection);
	void ApplyVelocity();


	// The places the brain plugs in (Npc).

	// Perception, decisions and the orders for this frame's movement (runs while alive).
	virtual void UpdateBrain() = 0;

	// Where the body faces after this frame's turn; `moveDirection` is the flat way it goes (zero when it stands). The brain's one facing rule.
	virtual vec3 ComputeFacing(const vec3& moveDirection, float dt) = 0;

	// The animator's weapon and scared flags (and the gaze), set before the pose is built.
	virtual void UpdateWeaponPosture() = 0;

	// What others perceive of this NPC (position, tags), set every frame.
	virtual void UpdateObservationTarget() = 0;

	// Whether a hit of this size at this bone throws the NPC to the ground (ragdoll).
	virtual bool KnocksDown(const std::string& bone, float damage) const = 0;

	void LoadAssets();

	// Stance changes rebuild the physics body, so they are applied on the main thread.
	void ApplyStance();
	void ApplyPendingMeleeHits();

	void UpdateScheduledTask();
};
