#pragma once

#include <Entity.h>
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

#include "Investigations/InvestigationBase.h"
#include "Combat/CombatBase.h"
#include "States/NpcJob.h"

#include <unordered_map>
#include <set>
#include <limits>



enum class Crime
{

	WeaponFire, //aka violentCrime tag
	WeaponFireAttack,
	Group_Attack,
	WeaponFireSound,
	NearBody,
	WeaponHolding,
	Group_Arrest,
	Trespassing,
	Group_Follow,
	None
};

enum class NpcType
{
	None,
	Civilian,
	Guard,
	VIP
};

// What an NPC does about a target that did something wrong. A higher value is worse.
enum class TargetThreat
{
	None,
	Arrest, // warned first, attacked when the warning is over
	Attack
};

// What an NPC knows about one character that is neutral or hostile to him.
struct TargetInfo
{
	std::string id;

	// ── NPCs tell this to each other (NpcBase::ShareTargetKnowlage) ──
	TargetThreat threat = TargetThreat::None;
	bool isActivelyTrespassing = false; // was in a restricted zone when he was seen last
	Crime currentCrime = Crime::None;
	float warningTime = 5.0f; // how long the warning still lasts, for Arrest
	vec3 lastSeenPosition = vec3();
	float lastSeenTime = -1;

	// ── What he sees himself ──
	bool sees = false;
	float detection_progress = 0.0f; // 1 = recognised
	bool isFocused = false; // he keeps an eye on him: looks at him, but does nothing about it (NpcBase::GetFocusSpeed)
	float focus_progress = 0.0f; // grows while he does, up to 0.7. The detection starts from here when he sees a crime
	Crime lastMinCrime = Crime::None; // worst thing the target was doing when it was seen last
	Delay stopUpdateLastSeenPositionDelay = Delay(); // for this long he still knows where the target is without seeing it

	// Another NPC tells what he knows about this target. False when it was nothing new.
	bool LearnFrom(const TargetInfo& told, bool tellerDealsWithTarget);

	void Serialize(json& target) const
	{
		SERIALIZE_FIELD(target, id);
		SERIALIZE_FIELD(target, threat);
		SERIALIZE_FIELD(target, isActivelyTrespassing);
		SERIALIZE_FIELD(target, currentCrime);
		SERIALIZE_FIELD(target, warningTime);
		SERIALIZE_FIELD(target, lastSeenPosition);
		SERIALIZE_FIELD(target, lastSeenTime);
		SERIALIZE_FIELD(target, sees);
		SERIALIZE_FIELD(target, detection_progress);
		SERIALIZE_FIELD(target, isFocused);
		SERIALIZE_FIELD(target, focus_progress);
		SERIALIZE_FIELD(target, lastMinCrime);
		SERIALIZE_FIELD(target, stopUpdateLastSeenPositionDelay);
	}

	void Deserialize(const json& source)
	{
		DESERIALIZE_FIELD(source, id);
		DESERIALIZE_FIELD(source, threat);
		DESERIALIZE_FIELD(source, isActivelyTrespassing);
		DESERIALIZE_FIELD(source, currentCrime);
		DESERIALIZE_FIELD(source, warningTime);
		DESERIALIZE_FIELD(source, lastSeenPosition);
		DESERIALIZE_FIELD(source, lastSeenTime);
		DESERIALIZE_FIELD(source, sees);
		DESERIALIZE_FIELD(source, detection_progress);
		DESERIALIZE_FIELD(source, isFocused);
		DESERIALIZE_FIELD(source, focus_progress);
		DESERIALIZE_FIELD(source, lastMinCrime);
		DESERIALIZE_FIELD(source, stopUpdateLastSeenPositionDelay);
	}
};


class NpcBase : public Entity
{

protected:

	SoundPlayer* VoiceSoundPlayer = nullptr;

	struct TargetLostSpreadData
	{
		std::string targetId;
		float lastSeenTime;
	};
	std::vector<TargetLostSpreadData> pendingTargetLostSpreads; // targets he gave up in this frame, for SpreadTargetLost

	float maxSpeed = 4;
	float speed = 2.0;

	bool dead = false;

	AnimationState animationStateSaveData;

	Animation* getFromRagdollAnimation = nullptr;
	AnimationPose ragdollPose;

	AnimationState getFromRagdollAnimationSaveState;

	vec3 desiredTargetLocation = vec3();

	// What he is doing: arresting, combat, currentInvestigation or job.
	std::shared_ptr<NpcState> state;
	std::shared_ptr<CombatBase> arresting; // guards only
	std::shared_ptr<CombatBase> combat;
	std::shared_ptr<NpcJob> job;

	bool walking = false; // WalkTo has a path or is looking for one

	Delay tickIntervalDelay;

	std::string fractionTag = "citizen";

	// Everybody he remembers. Only he may touch it, other NPCs use publicTargets.
	std::unordered_map<std::string, TargetInfo> knownTargets;

	// The wanted and trespassing ones of them. Changes only in LateUpdate, so everybody can read it in AsyncUpdate.
	std::unordered_map<std::string, TargetInfo> publicTargets;

	std::vector<NpcBase*> npcsToTell; // found in AsyncUpdate, told in LateUpdate

	std::set<hashed_string> neutralTags = { "player" }; // default neutral tags
	std::set<hashed_string> hostileTags = {}; // tags that are always considered hostile


	Delay findGuardCooldown = Delay();
	Delay findFleeTargetCooldown = Delay();



	//InvestigationReason currentInvestigation = InvestigationReason::None;
	//vec3 investigation_target = vec3();
	//std::string investigation_targetId = "";

	bool needToInvestigateBody = false;// this body needs to be investigated

	std::shared_ptr<ObservationTarget> observationTarget;

	const std::string vo_base_event_path = "event:/Character/Guards/Guard1/";

	bool stunnedRagdoll = false;
	Delay stunnedRagdollDelay;
	bool returningFromRagdoll = false;

	Delay stunDelay; // Stun

	vec3 spineRotation = vec3();

	std::string modelPath = "GameData/models/npc/base.glb";

	std::string defaultTask = "np_0_0";

	std::string scheduledTask = "";
	std::string DesiredTask = "defaultTask";

private:

	float GetDetectionSpeed(Crime crime) const;

	std::shared_ptr<InvestigationBase> CreateInvestigationFromReason(InvestigationReason reason);

	vec3 ragdollPelvisWorldPos = vec3();
	float pelvisBlendTimer = 0.0f;

public:


	std::shared_ptr<Observer> observer;

	vec3 desiredDirection = vec3();
	vec3 movingDirection = vec3();

	// The most important one of knownTargets, chosen by SelectTarget. It is a copy: changes go to knownTargets (GetKnownTarget).
	TargetInfo currentTarget;

	vec3 flee_target = vec3(); // where a civilian runs when there is no guard

	bool needHelpStunned = false;
	bool found_guard = false;
	bool report_to_guard = false; // a civilian takes his current investigation to a guard
	std::string closestGuard = "";
	Delay movementLockDelay = Delay();
	std::shared_ptr<InvestigationBase> currentInvestigation;

	float Height = 1.8f;

	bool DoingTask = true;
	bool DoingTaskOld = true;

	std::unique_ptr<NpcAnimatorBase> animator = 0;

	NpcType npcType = NpcType::Guard;

	bool noticeTrespass = true; // map key of civilians: off, trespassing is nothing to him

	const std::string vo_leave_area = "leave_area"; //unvoiced

	std::string lastPhrace; // for debugging, also set when the phrase is unvoiced


	static inline Delay globalPhraceDelay;

	CharacterController* controller = nullptr;

	SkeletalMesh* mesh = nullptr;
	StaticMesh* weaponMesh = nullptr;

	TaskState taskState;

	vec3 desiredLookVector = vec3(1);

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

	void DoInterpolatedAnimationUpdate();

	void ProcessAnimationEvent(AnimationEvent& event);

	void FromData(EntityData data);

	void Start();

	void Death();

	void OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);
	void OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;

	// What a hit does once its damage is final (hit zone multiplier already applied or deliberately left out).
	void ApplyPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon);

	void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);

	bool isStunned();

	void Stun(); // his swing was parried: he can't do anything until the stun animation is over

	void StartStunnedRagdoll();
	void UpdateStunnedReturn();

	void StartReturnFromRagdoll();
	void UpdateReturnFromRagdoll();


	void Destroy();

	void PlayPhrace(std::string name);

	void Update();

	void AsyncUpdate();
	virtual void UpdateWeaponMesh();

	void LateUpdate();

	void UpdateDoorUpdate();

	virtual std::shared_ptr<CombatBase> CreateCombat(); // how he attacks

	std::shared_ptr<CombatBase> SelectCombat() const;
	std::shared_ptr<NpcState> SelectState();
	void UpdateState();
	void UpdateObserver();
	void UpdateObservationTarget();

	void UpdateSpeed();
	void UpdateSpineRotation();
	void UpdateHeadTurn();

	virtual bool IsPlayingRootMotionAnimation();

	// ── Awareness for the HUD (main thread) ───────────────────────────────────────────────────────────────────────
	// How far this NPC has noticed each subject, 0..1 (the "?" and "!" over its head, and the edge arrows).
	struct AwarenessReading
	{
		std::string subject;
		float value = 0.0f;
	};

	void GetAwareness(std::vector<AwarenessReading>& out) const;
	vec3 GetAwarenessAnchor() const { return Position + vec3(0.0f, 0.6f, 0.0f); }
	bool ShowsAwareness() const { return dead == false; }

	const std::string& GetFractionTag() const { return fractionTag; }

	// ── Current target ────────────────────────────────────────────────────────────────────────────────────────────
	// He recognised the target and does something about it: attacks, warns, runs away or follows a trespasser.
	bool IsDealingWith(const TargetInfo& target) const;
	bool IsDealingWithTarget() const { return IsDealingWith(currentTarget); }

	bool IsInCombat() const { return IsDealingWithTarget() && currentTarget.threat == TargetThreat::Attack; }
	bool SeesTarget() const { return IsDealingWithTarget() && currentTarget.sees; }

	// Sees the target or lost it only a moment ago.
	bool KnowsTargetLocation() { return SeesTarget() || currentTarget.stopUpdateLastSeenPositionDelay.Wait(); }

	Entity* GetTarget() const { return Level::Current->FindEntityWithId(currentTarget.id); }

	TargetInfo& GetKnownTarget(const std::string& id); // adds him when he is new


	class NpcSimulationState* GetSimulationStateRef();

	void Serialize(json& target);
	void Deserialize(json& source);

	void UpdateDebugUI();

	void FindClosestGuard();
	NpcBase* GetClosestGuard() const;
	void FindFleeTarget(const vec3& from, float distance);

	// Can be asked by other NPCs.
	bool IsDealingWith(const std::string& id) const;

	bool InvestigationCanBeReTriggered(InvestigationReason reason, string causer);

	void TryStartInvestigation(InvestigationReason reason, vec3 target, string causer, bool sharedByNpc = false);

	void TryCommitCrime(Crime crime, const std::string& offender);

	void PrepareToStartMovement();
	void StopMovement();

	// Walks to a place. Called every frame while he should go there; true once he has arrived.
	// He sets off again when the place moves away from him.
	bool WalkTo(const vec3& target, float acceptanceRadius);

	// He gives up on a target, and so do the colleagues next to him.
	void StopTargetFollow() { StopTargetFollow(currentTarget.id, currentTarget.lastSeenTime); }
	void StopTargetFollow(const std::string& id, float lastSeenTime);

	// He lost somebody he was fighting with and starts to search for him.
	void TargetLost();

	void BodyInvestigated();

	void Task_TargetReached();

	TaskState& GetTaskStateRef();

	void StartTask(const std::string& taskName);
	void StopTask();
	void UpdateTask();

	void WarnAboutAttack(Entity* from) { combat->WarnAboutAttack(from); }

	// ── Action animation ──────────────────────────────────────────────────────
	// Thin wrappers over NpcAnimatorBase so any NPC subclass (guard, civilian,
	// melee, hybrid…) can trigger stun / special-move animations without casting
	// the animator directly.  Implemented in NpcBase.cpp.
	void  PlayActionAnimation(const std::string& name, bool loop = false,
	                          float blendIn = 0.3f, float blendOut = 0.3f);
	bool  IsPlayingActionAnimation() const;
	float GetActionAnimationRemainingTime() const;

	void UpdateTargetLocation(std::string target, vec3 location);

protected:

	virtual void UpdateAnimations(bool forceFullUpdate = false);

	void LoadAssets();

	// ── UpdateObserver ──
	void UpdateEyes();
	void SeeBody(const std::shared_ptr<ObservationTarget>& body);
	void SeeTarget(const std::shared_ptr<ObservationTarget>& seen);
	Crime GetSeenCrime(const std::shared_ptr<ObservationTarget>& seen) const;

	// How fast he gets to know somebody he keeps an eye on, 0 = he does not. Override it for an NPC with more reasons for it.
	virtual float GetFocusSpeed(const std::shared_ptr<ObservationTarget>& seen) const;

	void RaiseDetection(TargetInfo& target, float speed);
	void UpdateKnownTarget(TargetInfo& target);
	bool IsWorthALook(const TargetInfo& target) const;
	int GetTargetPriority(const TargetInfo& target) const;
	TargetInfo SelectTarget() const;

	void StopDealingWith(const std::string& id);

	// ── Sharing: the search is in AsyncUpdate, everything that changes other NPCs is in LateUpdate ──
	void FindWhoToTell();
	bool HasNewsFor(const NpcBase& npc) const;
	void ShareTargetKnowlage();
	void LearnFrom(const NpcBase& teller);
	void SpreadTargetLost();
	void UpdatePublicTargets();

	bool IsNeutral(const std::shared_ptr<ObservationTarget>& target) const;
	bool IsHostile(const std::shared_ptr<ObservationTarget>& target) const;

	void MoveToScheduledTask();

	void UpdateScheduledTask();

private:

};