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

#include <Animation.h>
#include <AnimGraph/AnimInstance.h>

#include <BodyReaction/ReactiveBody.h>

#include <AiPerception/AiPerceptionSystem.h>
#include <AiPerception/Observer.h>
#include <AiPerception/ObservationTarget.h>

#include <Character/CharacterController.h>

#include "../../Ai/NpcTasks/TaskState.h"

#include "Investigations/InvestigationBase.h"
#include "Combat/CombatBase.h"
#include "Combat/SearchMap.h"
#include "States/NpcJob.h"
#include "Panic/Panic.h"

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

// What an NPC does with his weapon. These are the entries of "weapon" in guard.animgraph.json, which has a pose for each.
// Held and SwordHeld: he only has it in his hand and walks as he does without it.
ANIM_ENUM(WeaponPose, Holstered, Held, Ready, Aimed, SwordHeld, Sword);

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
	vec3 lastSeenVelocity = vec3(); // where he ran then
	float lastSeenTime = -1;

	// ── What he sees himself ──
	bool sees = false;
	bool lostSight = false; // in this frame, he saw him in the last one
	float detection_progress = 0.0f; // 1 = recognised
	float recognisedTime = 0.0f; // how long it has been at 1 already, 0 when he gives up
	bool isFocused = false; // he keeps an eye on him, that fills the detection too, but never up to 1 (NpcBase::GetFocusSpeed)
	Crime lastMinCrime = Crime::None; // worst thing the target was doing when it was seen last
	bool sawCrime = false; // he saw him do something wrong, until the detection is back at 0
	Delay stopUpdateLastSeenPositionDelay = Delay(); // for this long he still knows where the target is without seeing it

	// He only keeps an eye on him. The HUD does not show this detection.
	bool DidNothingWrong() const { return sawCrime == false && threat == TargetThreat::None; }

	// Another NPC tells what he knows about this target. False when it was nothing new.
	//   toldToHelp  he should do something about the target too, not only know where it is
	bool LearnFrom(const TargetInfo& told, bool toldToHelp);

	void Serialize(json& target) const
	{
		SERIALIZE_FIELD(target, id);
		SERIALIZE_FIELD(target, threat);
		SERIALIZE_FIELD(target, isActivelyTrespassing);
		SERIALIZE_FIELD(target, currentCrime);
		SERIALIZE_FIELD(target, warningTime);
		SERIALIZE_FIELD(target, lastSeenPosition);
		SERIALIZE_FIELD(target, lastSeenVelocity);
		SERIALIZE_FIELD(target, lastSeenTime);
		SERIALIZE_FIELD(target, sees);
		SERIALIZE_FIELD(target, detection_progress);
		SERIALIZE_FIELD(target, recognisedTime);
		SERIALIZE_FIELD(target, isFocused);
		SERIALIZE_FIELD(target, lastMinCrime);
		SERIALIZE_FIELD(target, sawCrime);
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
		DESERIALIZE_FIELD(source, lastSeenVelocity);
		DESERIALIZE_FIELD(source, lastSeenTime);
		DESERIALIZE_FIELD(source, sees);
		DESERIALIZE_FIELD(source, detection_progress);
		DESERIALIZE_FIELD(source, recognisedTime);
		DESERIALIZE_FIELD(source, isFocused);
		DESERIALIZE_FIELD(source, lastMinCrime);
		DESERIALIZE_FIELD(source, sawCrime);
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

	bool looksAround = false; // LookTowards or GlanceAt was called in this frame
	vec3 lookDirection = vec3();

	// What he is doing: arresting, combat, currentInvestigation or job.
	std::shared_ptr<NpcState> state;
	std::shared_ptr<CombatBase> arresting; // guards only
	std::shared_ptr<CombatBase> combat;
	std::shared_ptr<NpcJob> job;

	vec3 runDirection = vec3(); // RunAlong was called in this frame

	bool walking = false; // WalkTo has a path or is looking for one
	vec3 walkProgressPosition = vec3(); // where he was when he last got half a metre further
	float noProgressTime = 0.0f; // how long ago that was

	Delay tickIntervalDelay;

	std::string fractionTag = "citizen";

	// Everybody he remembers. Only he may touch it, other NPCs use publicTargets.
	std::unordered_map<std::string, TargetInfo> knownTargets;

	// The wanted and trespassing ones of them. Changes only in LateUpdate, so everybody can read it in AsyncUpdate.
	std::unordered_map<std::string, TargetInfo> publicTargets;

	std::vector<NpcBase*> npcsToTell; // found in AsyncUpdate, told in LateUpdate
	std::vector<NpcBase*> guardsToCall; // the same
	Delay callDelay; // until he calls again

	std::set<hashed_string> neutralTags = { "player" }; // default neutral tags
	std::set<hashed_string> hostileTags = {}; // tags that are always considered hostile


	Delay findGuardCooldown = Delay();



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

	vec3 spineRotation = vec3(); // to where he aims
	vec3 headRotation = vec3(); // to where he looks

	std::string modelPath = "GameData/models/npc/base.glb";

	std::string defaultTask = "np_0_0";

	std::string scheduledTask = "";
	std::string DesiredTask = "defaultTask";

private:

	float GetDetectionSpeed(Crime crime) const;

	std::shared_ptr<InvestigationBase> CreateInvestigationFromReason(InvestigationReason reason);

	mat4 ragdollPelvisModel = mat4(1.0f); // the pelvis on the ground, seen from where he gets up
	float ragdollBlendTime = 0.8f; // how long he takes from lying into the get up animation

	// ── Body reaction ──
	std::unique_ptr<ReactiveBody> reaction;
	AnimationPose animatedPose; // what the anim graph wants, before his body has a say in it
	bool hasNewAnimatedPose = false;

	vec3 walkVelocity = vec3(); // how he wants to walk
	bool isCarriedByBody = false; // his body moves him, not his walk

	void CreateBodyReaction();
	void ReactToHit(float damage, const vec3& point, const vec3& direction, const string& bone, Entity* weapon);
	void UpdateBodyReaction();

	void SetWalkVelocity(const vec3& velocity);
	vec3 GetWalkVelocity() const;

public:


	std::shared_ptr<Observer> observer;

	vec3 desiredDirection = vec3();
	vec3 movingDirection = vec3();

	// The most important one of knownTargets, chosen by SelectTarget. It is a copy: changes go to knownTargets (GetKnownTarget).
	TargetInfo currentTarget;

	bool needHelpStunned = false;
	bool found_guard = false;
	bool report_to_guard = false; // a civilian takes his current investigation to a guard
	std::string closestGuard = "";
	Delay movementLockDelay = Delay();
	std::shared_ptr<InvestigationBase> currentInvestigation;
	std::shared_ptr<Panic> panic; // civilians only

	float Height = 1.8f;

	bool DoingTask = true;
	bool DoingTaskOld = true;

	AnimInstance anim; // plays guard.animgraph.json. UpdateAnimations tells it what he does, every frame
	WeaponPose weaponPose = WeaponPose::Holstered;

	NpcType npcType = NpcType::Guard;

	bool noticeTrespass = true; // map key of civilians: off, trespassing is nothing to him

	const std::string vo_leave_area = "leave_area"; //unvoiced
	const std::string vo_reloading = "reloading"; //unvoiced
	const std::string vo_suspicious = "suspicious"; //unvoiced
	const std::string vo_scream = "scream"; //unvoiced
	const std::string vo_call_guards = "call_guards"; //unvoiced

	std::string lastPhrace; // for debugging, also set when the phrase is unvoiced


	static inline Delay globalPhraceDelay;

	CharacterController* controller = nullptr;

	SkeletalMesh* mesh = nullptr;
	StaticMesh* weaponMesh = nullptr;

	TaskState taskState;

	vec3 desiredLookVector = vec3();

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

	void FromData(EntityData data);

	void Start();

	void Death();

	void OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);
	void OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;

	// What a hit does once its damage is final (hit zone multiplier already applied or deliberately left out).
	void ApplyPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon);

	void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr);

	bool isStunned();
	bool IsOnTheGround() const { return stunnedRagdoll || returningFromRagdoll; } // a ragdoll, or getting up again

	void Stun(); // his swing was parried, or a blow hit him: he can't do anything until the stun animation is over

	// ── Body reaction (Engine/BodyReaction) ───────────────────────────────────────────────────────────────────────
	// His body reacts to bullets and pushes by itself: it winces, limps, staggers, or falls (StartStunnedRagdoll).
	void PushBody(const vec3& velocity) { if (dead == false) reaction->Push(velocity); } // m/s, the horizontal part
	void MakeBodyFall(const vec3& direction, float speed) { if (dead == false) reaction->ForceFall(direction, speed); }

	bool IsStaggering() const { return reaction && reaction->Staggers(); } // catches himself, he can't attack
	bool HasToWatchHisStep() const { return reaction && (reaction->IsBalancing() || reaction->MovesOwner()); } // finds his feet or limps: can't run, crouch or stay seated

	const ReactiveBody* GetReaction() const { return reaction.get(); }

	void StartStunnedRagdoll();
	void UpdateStunnedReturn();

	bool HasRoomToStand(const vec3& feet, const vec3& pelvisPos);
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
	void UpdateCrouch();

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

	bool IsInTrouble() const { return (IsDealingWithTarget() && currentTarget.threat != TargetThreat::None) || needHelpStunned; } // guards who notice it come to him
	bool IsInCombat() const { return IsDealingWithTarget() && currentTarget.threat == TargetThreat::Attack; }
	bool SeesTarget() const { return IsDealingWithTarget() && currentTarget.sees; }

	// Sees the target or lost it only a moment ago.
	bool KnowsTargetLocation() { return SeesTarget() || currentTarget.stopUpdateLastSeenPositionDelay.Wait(); }

	bool IsHunting(const std::string& id) const; // looks for him after he lost him, or brings a guard who does (WitnessInvestigation)

	Entity* GetTarget() const { return Level::Current->FindEntityWithId(currentTarget.id); }

	TargetInfo& GetKnownTarget(const std::string& id); // adds him when he is new


	class NpcSimulationState* GetSimulationStateRef();

	void Serialize(json& target);
	void Deserialize(json& source);

	void UpdateDebugUI();

	void FindClosestGuard();
	NpcBase* GetClosestGuard() const;

	// A civilian has something to tell a guard: what he investigates or who he saw.
	bool HasNewsForGuard() const;

	// He saw somebody do something wrong, and the nearest guard has not seen that one since.
	bool KnowsMoreThanGuard(const std::string& id) const;

	// He knows who it was and will tell a guard. The HUD shows it.
	bool IsWitnessAgainst(const std::string& id) const;
	float GetTellingProgress() const; // 1 = the guard knows it
	bool CanPanic() const { return npcType == NpcType::Civilian || npcType == NpcType::VIP; }

	// Can be asked by other NPCs.
	bool IsDealingWith(const std::string& id) const;

	bool InvestigationCanBeReTriggered(InvestigationReason reason, string causer);

	// For him alone. NpcAlert::Send tells everybody around. True when he takes it.
	bool TryStartInvestigation(InvestigationReason reason, vec3 target, string causer, bool sharedByNpc = false);

	// He looks into this place already, for this reason or a more important one.
	bool IsInvestigating(InvestigationReason reason, const vec3& place) const;
	void StopInvestigation(InvestigationReason reason); // only when it is this one

	void TryCommitCrime(Crime crime, const std::string& offender);

	void PrepareToStartMovement();
	void StopMovement();

	// Walks to a place. Called every frame while he should go there; true once he has arrived.
	// He sets off again when the place moves away from him.
	bool WalkTo(const vec3& target, float acceptanceRadius);

	// There is no way to where WalkTo should bring him (a roof): he went as close as he could and stands there.
	bool CantGetCloser() const { return walking && noProgressTime > 3.0f; }

	// He looks there while he stands: with his head, and he turns around when that is not enough. Called every frame.
	void LookTowards(const vec3& direction);

	void GlanceAt(const vec3& position); // only turns his head

	// Runs in a direction in this frame, without a path. Called every frame.
	void RunAlong(const vec3& direction);

	Eyes GetEyes() const { return { observer->position, observer->forward }; }

	// He gives up on a target, and so do the colleagues next to him.
	void StopTargetFollow() { StopTargetFollow(currentTarget.id, currentTarget.lastSeenTime); }
	void StopTargetFollow(const std::string& id, float lastSeenTime);

	// He lost his target and starts to hunt it.
	void TargetLost();

	// He heard a shot of somebody he fights with or hunts, or was hit by him: now he knows where he is.
	void NoticeTargetAt(const std::string& id, const vec3& position);

	// Another NPC tells him everything he knows. LateUpdate only.
	void LearnFrom(const NpcBase& teller);

	void BodyInvestigated();

	void Task_TargetReached();

	TaskState& GetTaskStateRef();

	void StartTask(const std::string& taskName);
	void StopTask();
	void UpdateTask();


	// ── Clips he plays in the slots of the graph ──
	// An action (stun, kick, swing) covers everything else. It is over when it begins to blend out; how long the whole clip
	// takes is anim.ClipLength.
	void PlayActionAnimation(const std::string& name, float blendIn = 0.3f, float blendOut = 0.3f);
	void StopActionAnimation();
	bool IsPlayingActionAnimation() const;

	// What he does at a task point. A clip that does not loop stays on its last frame until the task stops it.
	void PlayTaskAnimation(const std::string& name, bool loop);
	void StopTaskAnimation();

	void UpdateTargetLocation(std::string target, vec3 location);

protected:

	virtual void UpdateAnimations(bool forceFullUpdate = false);
	WeaponPose SelectWeaponPose() const;

	void LoadAssets();

	// ── UpdateObserver ──
	void UpdateEyes();
	void SeeBody(const std::shared_ptr<ObservationTarget>& body);
	void SeeTarget(const std::shared_ptr<ObservationTarget>& seen);
	Crime GetSeenCrime(const std::shared_ptr<ObservationTarget>& seen) const;

	// How fast he gets to know somebody he keeps an eye on, 0 = he does not. Override it for an NPC with more reasons for it.
	virtual float GetFocusSpeed(const std::shared_ptr<ObservationTarget>& seen) const;

	static constexpr float timeToTell = 1.5f; // a guard has to recognise a target for this long before others hear of it from him

	static constexpr float focusLimit = 0.7f; // how far the detection fills when he only keeps an eye on somebody

	void RaiseDetection(TargetInfo& target, float speed, float highest = 1.0f);
	void UpdateKnownTarget(TargetInfo& target);
	bool IsWorthALook(const TargetInfo& target) const;
	int GetTargetPriority(const TargetInfo& target) const;
	TargetInfo SelectTarget() const;

	void StopDealingWith(const std::string& id);

	void GetScared(InvestigationReason reason, const vec3& position, const string& causer);

	// ── Sharing: the search is in AsyncUpdate, everything that changes other NPCs is in LateUpdate ──
	void FindWhoToTell();
	bool HasNewsFor(const NpcBase& npc) const;
	bool AsksForHelp(const TargetInfo& target, const TargetInfo& listenersTarget) const;
	void ShareTargetKnowlage();
	void FindGuardsToCall();
	void CallGuards();
	void SpreadTargetLost();
	void TellSuspicions();
	void UpdatePublicTargets();

	bool IsNeutral(const std::shared_ptr<ObservationTarget>& target) const;
	bool IsHostile(const std::shared_ptr<ObservationTarget>& target) const;

	void MoveToScheduledTask();

	void UpdateScheduledTask();

private:

};