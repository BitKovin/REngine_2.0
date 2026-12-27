#pragma once

// Every NPC (NPC_AI_DESIGN.md): the body (character controller, mesh and animator, damage and the ragdoll, movement along a path,
// doors, task points) and the brain: Mind (what it perceives and makes of it, Detection/) -> Skills (what it does, Skills/) -> Body
// (how it moves and looks, Body/). What kind of NPC it is comes from the archetype classes (NpcGuard.h, NpcCivilian.h, NpcDog.h) and
// the faction classes (Factions/). Map keyvalues: `target` (start task point), `squad`, `reserve`, `access`.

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

#include <BodyReaction/ReactiveBody.h>

#include <AiPerception/AiPerceptionSystem.h>
#include <AiPerception/Observer.h>
#include <AiPerception/ObservationTarget.h>

#include <Character/CharacterController.h>

#include "../../Ai/NpcTasks/TaskState.h"

#include "Body/NpcBody.h"
#include "Detection/NpcBodyInfo.h"
#include "Detection/NpcMind.h"
#include "Investigations/Investigation.h"
#include "NpcTuning.h"
#include "Skills/NpcFightStats.h"
#include "Skills/NpcSkill.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class TaskPoint;
class CombatCoordinator;

class NpcBase : public Entity
{

	friend class NpcBody; // the brain's body (Brain/Body/NpcBody.h) drives the movement fields below
	friend class CombatCoordinator; // collects the outbox of the Mind and fills its inbox (main thread, between updates)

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
	float pelvisBlendTimer = 0.0f;               // no longer read, old save files hold it
	float ragdollBlendTime = 0.8f;              // how long the lying pose takes to turn into the clip
	mat4 ragdollPelvisModel = glm::identity<mat4>(); // the pelvis on the ground, in the mesh space it gets up in

	// The physical reaction of a standing NPC to hits and pushes (Engine/BodyReaction/), null for the kinds without one.
	std::unique_ptr<ReactiveBody> reaction;
	BodyReactionTuning reactionTuning;
	AnimationPose animatedPose;          // the animator's pose of this frame, the reaction works on top of it
	AnimationPose reactionPose;
	bool animatedPoseFresh = false;
	vec3 ownVelocity = vec3();           // the AI's own velocity while a stumble moves the body as well
	bool keepsOwnVelocity = false;

	void CreateReaction();
	void UpdateBodyReaction();
	vec3 OwnVelocity() const;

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

	void Death();

	void OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;

	// What a hit does once its damage is final (hit zone multiplier already applied or deliberately left out).
	void ApplyPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon);


	bool isStunned();

	// Physical reaction (BODY_REACTION_DESIGN.md): only the kinds that say so have one.
	virtual bool UsesBodyReaction() const { return false; }
	virtual BodyReactionTuning ReactionTuning() const { return {}; }
	virtual BodyReactionRig ReactionRig() const { return {}; }
	const ReactiveBody* Reaction() const { return reaction.get(); }

	// Throws a standing NPC off balance (m/s, horizontal): a shove by a weapon.
	void ForceBodyFall(const vec3& direction, float speed) { if (reaction && !dead) reaction->ForceFall(direction, speed); }
	void PushBody(const vec3& velocity) { if (reaction && !dead) reaction->Push(velocity); }

	void StartStunnedRagdoll();
	void UpdateStunnedReturn();

	bool HasRoomToStand(const vec3& feet, const vec3& pelvisPos);
	void StartReturnFromRagdoll();
	void UpdateReturnFromRagdoll();

	void Update();

	void AsyncUpdate();
	void UpdateWeaponMesh();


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
	// The events of the action clip that plays (null when none plays or the model has no metadata for it).
	const AnimationData* ActionClipData() const;
	void  StopActionAnimation();
	float GetActionAnimationRemainingTime() const;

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

	// Stance changes rebuild the physics body, so they are applied on the main thread.
	void ApplyStance();
	void ApplyPendingMeleeHits();

	void UpdateScheduledTask();

public:


	void FromData(EntityData data);
	void Start();
	void LateUpdate();

	void Destroy();

	void Serialize(json& target);
	void Deserialize(json& source);

	// Whether the NPC takes part in anything: it perceives, sends, holds roles. A dead, unconscious or destroyed one does not
	// (§4.1 rule 4).
	bool InFight() const { return hudAlert == NpcAlert::Combat; }
	bool CanAct() const { return dead == false && Destroyed == false && unconscious == false; }

	// The mind is panicking (set by the brain on its own thread): the PanicCrowd gathers its runners with it (14.1).
	bool IsPanicking() const { return panicking; }

	const std::vector<std::string>& AccessZones() const { return access; }

	// ── Messages (§7) ────────────────────────────────────────────────────────────────────────────────────────────────
	// What the NPCs queue on their own threads: the outbox of every NPC is sent once a frame (LateUpdate), and the messages that
	// are due are then delivered into the inboxes. The CombatCoordinator keeps the situations, the requests and the barks.

	// The outbox of every NPC: the messages that are due are sent (their delay begins), the ones whose time has come are delivered.
	static void StepMessages(double now);

	// What every NPC queued: a message gets its sender, its origin and its time, the ones that cannot be sent (a radio without a
	// radio, a bell) are dropped, and the outbox is emptied.
	static void SendMessages(double now);

	// The messages whose time has come are handed to the ones that can hear them; a message of a sender that cannot act is gone.
	static void DeliverMessages(double now);

	// One message to every NPC that can hear it: into its inbox, and the hunt it links (the director links the statuses).
	static void Deliver(const NpcMessage& message);

	// Messages sent but not delivered yet (the tests look at them).
	static const std::vector<NpcMessage>& PendingMessages() { return pendingMessages; }
	static void SetPendingMessages(std::vector<NpcMessage> messages);

	// The two factions are friends of each other (a faction is its own friend; neutral and hostile ones are not).
	static bool Friends(const NpcBase& a, const NpcBase& b);

	// Whether a shared fight (NpcMessageKind::Share, 25.20) from `sender` would reach `receiver` now: within the share radius, a
	// fighter, friends of each other, not in Combat with the target already, a clear line between the eyes.
	static bool ShareReaches(const NpcMessage& message, const NpcBase& sender, const NpcBase& receiver);

	// ── Bodies (§13.1) ──────────────────────────────────────────────────────────────────────────────────────────────
	// What lies there when the NPC is dead or out cold, as whoever finds it can tell. The hooks below are what the player's
	// verbs (takedowns, hiding places: later) call; nothing else changes an NPC's body state.

	NpcBodyInfo GetBodyInfo() const;
	bool IsUnconscious() const { return unconscious; }

	// Knocked out: down and out of everything for `bodies.wakeTime` seconds, or until woken.
	void KnockOut();

	// Shaken awake (a guard tending it, a verb): it stands up, alarmed, and remembers where it was and what it had seen.
	void WakeUp();

	// Dies of a cause that is not a hit; `culprit` is who did it, when somebody did (a crime if it is a player, 15.4).
	void Kill(NpcBodyCause cause, const Entity* culprit = nullptr);

	// In a hiding spot: nobody sees the body there.
	void SetBodyHidden(bool hidden) { bodyHidden = hidden; }

	// Says a line through the voice player (main thread). False when the bank has no such event: nothing is played then.
	bool Speak(const std::string& eventPath);

	void UpdateDebugUI();

	// Damage and near misses arrive on the main thread and are handed to the Mind on the worker thread.
	void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;
	void OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;
	void UpdateObservationTarget();
	void OnNearMiss(Entity* shooter);

	// ── For the HUD (main thread, valid after LateUpdate) ──────────────────────────────────────────────────────────

	struct HudMeter
	{
		std::string subject;
		float value = 0.0f;
	};

	const std::vector<HudMeter>& GetHudMeters() const { return hudMeters; }

	// How far this NPC has noticed each subject, 0..1 (the "?" and "!" over its head, and the edge arrows).
	struct AwarenessReading
	{
		std::string subject;
		float value = 0.0f;
	};

	bool ShowsAwareness() const { return dead == false && unconscious == false; }

	// It has seen something of this subject that an authority has to be told, and is on its way to tell it (the witness icon, 14.2, 18.1).
	bool IsWitnessAbout(const std::string& subject) const { return std::find(hudWitness.begin(), hudWitness.end(), subject) != hudWitness.end(); }

	void GetAwareness(std::vector<AwarenessReading>& out) const
	{
		for (const HudMeter& meter : hudMeters)
		{
			AwarenessReading reading;
			reading.subject = meter.subject;
			reading.value = meter.value;
			out.push_back(reading);
		}
	}

	vec3 GetAwarenessAnchor() const { return hudPosition; }
	vec3 GetHudPosition() const { return hudPosition; }
	NpcAlert GetAlert() const { return hudAlert; }
	bool IsAlive() const { return dead == false; }

	// The Mind, the body, the running skill and the profile as they are after the last update (the automated tests read them:
	// Debug/AiTests, which also queues messages through TestMind).
	const NpcMind& GetMind() const { return mind; }
	NpcMind& TestMind() { return mind; }
	const NpcBody& GetBody() const { return body; }
	const NpcProfile& GetProfile() const { return profile; }
	const std::string& ReserveOf() const { return reserve; }

	// Whether it has made this person out to be a hostile (what its shots may hurt, 15.1, 16.4); read between the NPCs' updates.
	bool TreatsAsHostile(const std::string& id) const { return mind.IsHostile(id); }
	const char* CurrentSkillId() const { return currentSkill ? currentSkill->Id() : ""; }

	// What it is looking into on its own (null: nothing). InvestigateSkill runs it for the walker; a LookAt is a turn of the head.
	const Investigation* GetInvestigation() const { return currentInvestigation.get(); }
	Investigation* CurrentInvestigation() { return currentInvestigation.get(); }
	void EndInvestigation() { currentInvestigation.reset(); }

	// Whether it is the one who walks to the place it looks into (it holds the claim on it).
	bool WalksToInvestigate(double now) const;

	// Starts looking into `causer` at `target` (§12), unless what it looks into now is more important. News of the matter it looks into
	// already only moves the place.
	void TryStartInvestigation(InvestigationReason reason, const vec3& target, const std::string& causer, double news, double now);

	// How the fight skill is doing (what the Combat situation and the tests look at); null for an NPC that cannot fight.
	const NpcFightStats* GetFightStats() const;

	// What the hits did to it and how the blade is doing (what the tests read), and whether it is in pain now: the stun clip plays (17.8).
	struct PainStats
	{
		int stuns = 0;
		int knockdowns = 0;
		double lastTime = -1.0e9;
	};
	const PainStats& GetPainStats() const { return painStats; }
	const NpcMeleeStats& GetMeleeStats() const { return body.Melee().Stats(); }
	bool InPain() const { return Time::GameTime < painUntil; }
	bool IsKnockedDown() const { return stunnedRagdoll; }

	// What the NPC's own thread asks of the main thread: a shot is a sound (sounds are emitted there). The shooter is the
	// sound's causer, so its friends know where the fight is.
	void QueueGunshot() { ++pendingGunshots; }

	// The blade is out (a swordsman, or a hybrid guard that has drawn it).
	bool MeleeDrawn() const { return body.Weapon() == NpcWeaponState::Sword; }
	std::string CurrentSkillDescription(double now) const { return currentSkill ? currentSkill->Describe(now) : std::string(); }

#ifndef DISTRIBUTION
	// The AI tests only: an NPC of a faction that has no class of its own (a neutral stranger).
	void SetFactionForTests(const std::string& faction) { profile.faction = faction; ApplyProfile(); }
	// A wish applied as a skill's is, after its own this frame.
	void ApplyIntentForTests(const BodyIntent& intent) { body.Apply(intent, Time::DeltaTimeF, Time::GameTime); }
	bool crouchForTests = false;             // it crouches whatever its brain asks for
#endif

protected:

	// What kind of NPC this is: the archetype and faction classes set it in their constructors.
	NpcProfile profile;

	void LoadAssets();
	void UpdateBrain();
	// A hit of over 50 damage throws it down (the ragdoll). A shot in the calf or the foot does so only to an NPC without a body
	// reaction: with one the leg gives way, and it falls when it cannot catch itself.
	bool KnocksDown(const std::string& bone, float damage) const
	{
		const bool shin = bone == "calf_l" || bone == "calf_r" || bone == "foot_l" || bone == "foot_r";
		return profile.knockedDown && (damage > 50.0f || shin && reaction == nullptr);
	}
	vec3 ComputeFacing(const vec3& moveDirection, float dt);
	void UpdateWeaponPosture();

	// What a hit does to the standing body, on the main thread.
	virtual void OnReactionHit(const std::string& bone, vec3 point, vec3 direction, float damage, Entity* weapon);
	// It lost its balance and is a ragdoll now (on the NPC's own thread).
	virtual void OnBalanceLost(const FallRequest& fall);

private:

	std::string squad;                       // map key: NPCs of one squad know each other
	std::string reserve;                     // map key: the alarm point whose bell calls this NPC (a reserve, 17.11)
	std::vector<std::string> access;         // map key: zones this NPC may enter (16.1)
	float baseNoticeMultiplier = 0.3f;       // how far off it is made out while its weapon is away

	NpcMind mind;
	NpcBody body;
	std::unique_ptr<NpcContext> context;

	std::vector<std::unique_ptr<NpcSkill>> skills;
	NpcSkill* currentSkill = nullptr;
	std::unique_ptr<Investigation> currentInvestigation;

	struct PendingHit
	{
		bool stun = false;          // a hit that plays the stun clip (not a gun's)
		bool knockdown = false;     // it threw the NPC down (the ragdoll started on the main thread)
		float amount = 0.0f;
		std::string attackerId;
		vec3 origin = vec3();
	};

	std::mutex hitMutex;
	std::vector<PendingHit> pendingHits;

	std::atomic<int> pendingGunshots{ 0 };

	// Pain: the hit is judged on the main thread when it arrives; the reaction (the whole stun clip) runs on the NPC's own thread.
	double painUntil = 0.0;
	bool painClipPending = false;   // painUntil is a guess until the stun clip has started and its length is known
	PainStats painStats;

	// Body state: only the hooks above and the update below change it.
	bool unconscious = false;
	double unconsciousSince = -1.0e9;
	double wakeAt = 0.0;
	bool wokenPending = false;               // woken: the Mind is told on its own thread
	bool bodyHidden = false;

	double deathTime = -1.0;                 // game time it was first seen dead; negative while it lives
	NpcBodyCause deathCause = NpcBodyCause::Unknown;
	NpcBodyCause lastDamageCause = NpcBodyCause::Unknown;
	std::string killerId;                    // the player whose hit (or deed) last hurt it, "" when none did: a death by it is a crime (15.4)

	// The body's chest and head hitboxes, found once; their positions are what the observation target publishes (main thread).
	std::atomic<bool> panicking{ false };   // the mind is panicking: set by the brain, read for the observation target on the main thread
	Body* chestHitbox = nullptr;
	Body* headHitbox = nullptr;
	const Body* SampleHitbox(Body*& cached, const char* bone) const;

	std::vector<HudMeter> hudMeters;
	std::vector<std::string> hudWitness;
	vec3 hudPosition = vec3();
	NpcAlert hudAlert = NpcAlert::Calm;

	void ApplyProfile();
	void SetupObserver();
	void CreateSkills();

	// The messages that were sent and are due later (the director saves them with the level).
	static inline std::vector<NpcMessage> pendingMessages;

	void TakeHits(double now);
	void StartPain(double now);
	void MeasurePainClip(double now);
	void AnnounceDeath();                    // the first time it is seen dead: when, and the sound it makes falling
	void UpdateUnconscious(double now);
	void ChooseSkill(double now);
	NpcSkill* DecideSkill();
	NpcSkill* FindSkill(const std::string& id) const;

	// Asks the director to take the NPC into the situations its concerns call for and to let it go of the others.
	void SyncSituations(double now);

	// What it is curious about is looked into: the newest news of each curious concern starts or moves an investigation, and one whose
	// concern is settled (or became more than curious) ends. One that somebody else walks to becomes a LookAt.
	void SyncInvestigation(double now);

	// The steps of UpdateBrain, in order.
	void LetGoOfTheSkill();
	void TellTheMindItWoke(double now);
	void RunTheMind(double now, float dt);
	void HoldThroughTheHit();
	void LetASkillRun(double now);
	void FaceWhatItWasAskedToFace();

protected:

	// The body's part of the entity calls below; the merged calls (FromData, OnDamage...) run them at their place.
	void BodyFromData(EntityData data);
	void BodyLoadAssets();
	void BodyDestroy();
	void BodyOnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);
	void BodyOnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);
	void BodyLateUpdate();
	void BodySerialize(json& target);
	void BodyDeserialize(json& source);
};
