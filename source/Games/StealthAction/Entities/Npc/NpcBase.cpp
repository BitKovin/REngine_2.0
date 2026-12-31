#include "NpcBase.h"

#include <SoundSystem/FmodEventInstance.h>

#include <Particle/GlobalParticleSystem.hpp>

#include <Input.h>

#include <imgui/imgui.h>
#include <imgui/imgui_stdlib.h>

#include "Ai/TaskPoint.h"

#include "../Player/Player.hpp"

#include "../Enviroment/IDoor.h"
#include "../Enemy/Enemies/NpcHelper.h"


#include <EngineMain.h>

#include <RandomHelper.h>

#include <LevelTraversalSystem.h>
#include "../NpcSimulationManager.h"

#include "Investigations/InvestigationBase.h"
#include "Investigations/NpcAlert.h"
#include "Investigations/BodyInvestigation.h"
#include "Investigations/ExplosionInvestigation.h"
#include "Investigations/LoudNoiseInvestigation.h"
#include "Investigations/NoiseInvestigation.h"
#include "Investigations/NpcInTroubleInvestigation.h"
#include "Investigations/HuntingInvestigation.h"
#include "Investigations/SuspiciousInvestigation.h"
#include "Investigations/ScreamInvestigation.h"
#include "Investigations/WitnessInvestigation.h"
#include "Investigations/WeaponFireInvestigation.h"
#include "Investigations/LookAtInvestigation.h"
#include "Investigations/AttackedInvestigation.h"
#include "Investigations/TrespasserInvestigation.h"

#include "Combat/Arresting.h"
#include "Combat/CombatRanged.h"
#include "Combat/CivilianCombat.h"

#include <limits>
#include <tracy/tracy/Tracy.hpp>

#include "../../Gore/GoreSkeletalMesh.h"
#include "../../Gore/StealthGoreAdapter.h"

float NpcBase::GetDetectionSpeed(Crime crime) const
{
	switch (crime) {
	case Crime::WeaponFire:
		return 5.0f;
	case Crime::NearBody:
		return 2.5f;
	case Crime::WeaponFireAttack:
		return 3.0f; 
	case Crime::WeaponFireSound:
		return 1.5f;
	case Crime::WeaponHolding:
		return 1.0f;
	case Crime::Trespassing:
		// slow detection for trespassing: only apply slow detection for neutral targets (player)
		return 0.63f; // ~1.5 seconds to full detection
	default:
		return 0.0f; // no detection buildup
	}
}

std::shared_ptr<InvestigationBase> NpcBase::CreateInvestigationFromReason(InvestigationReason reason)
{
	switch (reason)
	{
	case InvestigationReason::Hunting:
		if (npcType == NpcType::Guard)
			return make_shared<HuntingInvestigation>(this);

		return make_shared<WitnessInvestigation>(this); // he leaves it to a guard
	case InvestigationReason::Attacked:
		return make_shared<AttackedInvestigation>(this);
	case InvestigationReason::NpcInTrouble:
		return make_shared<NpcInTroubleInvestigation>(this);
	case InvestigationReason::WeaponFire:
		return make_shared<WeaponFireInvestigation>(this);
	case InvestigationReason::LookAt:
		return make_shared<LookAtInvestigation>(this);
	case InvestigationReason::Body:
		return make_shared<BodyInvestigation>(this);
	case InvestigationReason::Explosion:
		return make_shared<ExplosionInvestigation>(this);
	case InvestigationReason::Scream:
		return make_shared<ScreamInvestigation>(this);
	case InvestigationReason::Suspicious:
		return make_shared<SuspiciousInvestigation>(this);
	case InvestigationReason::LoudNoise:
		return make_shared<LoudNoiseInvestigation>(this);
	case InvestigationReason::Noise:
		return make_shared<NoiseInvestigation>(this);
	case InvestigationReason::Trespasser:
		return make_shared<TrespasserInvestigation>(this);
	default:
		break;
	case InvestigationReason::None:
		return nullptr;
	}

	return make_shared<InvestigationBase>(this);
}

NpcBase::NpcBase()
{

	Gore::GoreSkeletalMesh* goreMesh = new Gore::GoreSkeletalMesh(this);
	mesh = goreMesh;
	goreMesh->goreSettings.level = Gore::GoreSettings::Level::Full;
	goreMesh->goreSettings.severAlive = false;   // limbs and the head only come off with the killing blow
	Drawables.push_back(mesh);
	weaponMesh = new StaticMesh(this);
	Drawables.push_back(weaponMesh);

	ClassName = "npc_base";
	SaveGame = true;

	Health = 200;
	MaxHealth = 200;

	mesh->UpdatePoseOnlyWhenRendered = true;
	mesh->softShadowSettings.enabled = true;

	Tags.push_back("npc");
	Tags.push_back(fractionTag);

}

NpcBase::~NpcBase()
{
	if(controller)
		delete controller;
}

void NpcBase::DoInterpolatedAnimationUpdate()
{
}

void NpcBase::FromData(EntityData data)
{

	Entity::FromData(data);

	defaultTask = data.GetPropertyString("target");
	noticeTrespass = data.GetPropertyBool("noticeTrespass", noticeTrespass);

}

void NpcBase::Start()
{



	//Drawables.push_back(mesh);

	desiredDirection = MathHelper::XZ(MathHelper::GetForwardVector(Rotation));
	movingDirection = desiredDirection;
	desiredLookVector = desiredDirection; // he keeps the angle from the map

	//pathFollow.Async = false;

	VoiceSoundPlayer = SoundPlayer::Create();
	VoiceSoundPlayer->SetSound(FmodEventInstance::Create("event:/Character/Dialogue"));
	SetupSoundPlayer(VoiceSoundPlayer);


	arresting = make_shared<Arresting>(this);
	combat = CreateCombat();
	job = make_shared<NpcJob>(this);
	panic = make_shared<Panic>(this);

	observationTarget = AiPerceptionSystem::CreateTarget(Position, Id, {});
	observationTarget->noticeMaxDistanceMultiplier = 0.3;
	observationTarget->npc = true;

	observer = AiPerceptionSystem::CreateObserver(Position + vec3(0, 0.7, 0), movingDirection, 90);
	observer->owner = Id;
	observer->ownerPtr = this;
	observer->ownTarget = observationTarget.get();
	observer->useVisionProfile = true; // focus, peripheral and near zones: the numbers are in VisionProfile (Observer.h)
	pathFollow.reachedTarget = true;

	StartTask(defaultTask);

	MoveToScheduledTask();

	controller = new CharacterController();
	controller->movementQuality = CharacterControllerMovementQuality::NpcGeneric;
	controller->Init(this, Position, 0.45f,1.8f, 90);

	mesh->Position = Position - vec3(0, controller->height / 2.0f, 0);
	mesh->Rotation = Rotation;

	CreateBodyReaction();

	pathFollow.allowPartialPath = true;

}


void NpcBase::Death()
{

	if (dead) return;

	needToInvestigateBody = true;

	reaction->Reset();
	reaction->EnterFallen(); // a ragdoll from here on

	//mesh->ClearHitboxes();
	DoInterpolatedAnimationUpdate();
	mesh->StartRagdoll();
	mesh->RagdollPoseFollowStrength = 0.0f;
	mesh->SetAnimationPaused(true);

	VoiceSoundPlayer->Stop();
	VoiceSoundPlayer->Volume = 0;



	if (controller)
	{
		delete controller;
		controller = nullptr;
	}



	dead = true;

	//Tags.clear();



	Tags.push_back("dead");

	AiPerceptionSystem::RemoveObserver(observer);
	observer = nullptr;



}

static bool IsSwordBlow(Entity* causer, Entity* weapon)
{
	return causer && weapon && weapon->ClassName.starts_with("weapon_");
}

void NpcBase::OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{
	if (dead == false && IsSwordBlow(DamageCauser, Weapon) && combat->BlocksHit(Damage, DamageCauser)) return;

	// The hit zone scales a point hit (headshots and so on).
	ApplyPointDamage(Damage * mesh->GetHitboxDamageMultiplier(bone), Point, Direction, bone, DamageCauser, Weapon);
}

void NpcBase::OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser, Entity* Weapon)
{
	// A blast hurts the whole body the same: the hit zone only tells the effects (blood, gore) where to act,
	// and that is the part of the body nearest to the blast.
	vec3 point = Position;
	const string bone = mesh->GetNearestHitboxBone(Origin, point);
	ApplyPointDamage(Damage, point, RadialDirection(Origin, point), bone, DamageCauser, Weapon);
}

void NpcBase::ApplyPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{
	const bool wasAliveBeforeHit = !dead && Health > 0;

	Entity::OnPointDamage(Damage, Point, Direction, bone, DamageCauser, Weapon);

	ReactToHit(Damage, Point, Direction, bone, Weapon);

	StealthGore::OnNpcPointDamage(this, Damage, Point, Direction, bone, DamageCauser, Weapon, wasAliveBeforeHit);

	if (mesh->GetHitboxDamageMultiplier(bone) > 1.1f && false)
	{
		Time::AddTimeScaleEffect(0.3f, 0.15f, true, "hit_slow");
	}

	if (Damage > 50) // a leg that is shot gives way by itself (ReactToHit)
	{
		StartStunnedRagdoll();
	}

	GlobalParticleSystem::SpawnParticleAt("hit_flesh", Point, MathHelper::FindLookAtRotation(vec3(0), Direction), vec3(Damage / 20.0f));

	if (dead || isStunned()) return;

	std::string causerId = DamageCauser ? DamageCauser->Id : "";
	

	if ((IsDealingWithTarget() && currentTarget.id == causerId) || IsHunting(causerId))
	{
		TryCommitCrime(Crime::WeaponFireAttack, causerId);
	}

	TryStartInvestigation(InvestigationReason::Attacked, DamageCauser ? DamageCauser->Position : Point + Direction * 1.0f, causerId);
	


	auto causerObserver = AiPerceptionSystem::GetObserverFromEntityId(causerId);

	if (causerObserver)
	{

		if (IsHostile(causerObserver) || IsNeutral(causerObserver))
		{
			NpcAlert::Send(InvestigationReason::Attacked, DamageCauser ? DamageCauser->Position : Point + Direction * 1.0f, causerId, Point, 5.0f);
		}
	}

	const bool isBullet = Weapon && Weapon->ClassName == "bullet";

	if (isBullet == false && Damage >= 3.0f)
		Stun();

}

void NpcBase::OnDamage(float Damage, Entity* DamageCauser, Entity* Weapon)
{

	Health -= Damage;

	if (Health <= 0)
	{
		Death();
	}

	if (DamageCauser != nullptr)
	{
		if (controller)
		{
			controller->SetVelocity(controller->GetVelocity() / 2.0f);
			speed /= 2.0f;
		}

		combat->OnHurt();
	}



}

bool NpcBase::isStunned()
{
	return returningFromRagdoll || stunnedRagdoll || stunDelay.Wait();
}

void NpcBase::Stun()
{
	PlayActionAnimation("stun", 0.2f, 0.8f);
	stunDelay.AddDelay(anim.ClipLength("stun"));
}

void NpcBase::StartStunnedRagdoll()
{

	if (dead)return;

	reaction->EnterFallen();

	if (stunnedRagdoll == false)
	{
		mesh->RagdollPoseFollowStrength = 0.0f; // limp: holding the pose made him fall stiff and springy
		DoInterpolatedAnimationUpdate();
		mesh->StartRagdoll();
		reaction->Brace();
		stunnedRagdoll = true;
	}

	getFromRagdollAnimation->SetAnimationPaused(true);

	stunnedRagdollDelay.AddDelay(2);
	needHelpStunned = true;
	returningFromRagdoll = false;
}

void NpcBase::UpdateStunnedReturn()
{

	if (stunnedRagdoll == false) return;

	Body* pelvisBody = mesh->FindHitboxByName("pelvis");

	vec3 pelvisPos = FromPhysics(pelvisBody->GetPosition());

	controller->SetPosition(pelvisPos + vec3(0, 0.4f, 0));

	if (stunnedRagdollDelay.Wait()) return;

	bool hitsGround = Physics::LineTrace(pelvisPos, pelvisPos - vec3(0, 0.5f, 0), BodyType::World).hasHit;

	if (hitsGround || pelvisBody->GetLinearVelocity().Length() < 0.1f)
	{

		StartReturnFromRagdoll();
		stunnedRagdoll = false;
		needHelpStunned = false;

	}
	else
	{
		stunnedRagdollDelay.AddDelay(0.3f + RandomHelper::RandomFloat() * 0.2f);
	}

}

// Whether a standing body fits with its feet there, on ground about as high, with nothing between it and the lying one.
bool NpcBase::HasRoomToStand(const vec3& feet, const vec3& pelvisPos)
{
	const float radius = controller->radius - 0.05f;
	const vec3 lowest = feet + vec3(0, controller->radius + 0.05f, 0);
	const vec3 highest = feet + vec3(0, controller->height - controller->radius, 0);
	// From the middle both ways: a trace does not report what it already touches and moves away from.
	const vec3 middle = (lowest + highest) * 0.5f;
	if (Physics::SphereTrace(middle, lowest, radius, BodyType::World, {}, { this }, true).hasHit) return false;
	if (Physics::SphereTrace(middle, highest, radius, BodyType::World, {}, { this }, true).hasHit) return false;

	const float groundReach = 0.3f;
	if (Physics::LineTrace(lowest, feet - vec3(0, groundReach, 0), BodyType::World).hasHit == false) return false;

	const vec3 overPelvis = pelvisPos + vec3(0, 0.1f, 0);
	return Physics::LineTrace(overPelvis, vec3(feet.x, overPelvis.y, feet.z), BodyType::World).hasHit == false;
}

void NpcBase::StartReturnFromRagdoll()
{

	mesh->UpdateHitboxes();

	// Everything about the body on the ground is read before anything moves.
	const mat4 oldPelvisWorld = mesh->GetBoneMatrixWorld("pelvis");
	const vec3 pelvisPos = vec3(oldPelvisWorld[3]);
	const vec3 neckPos = vec3(mesh->GetBoneMatrixWorld("neck_01")[3]);

	ragdollPose = mesh->GetAnimationPose();

	bool onFront = MathHelper::GetUpVector(MathHelper::DecomposeMatrix(oldPelvisWorld).Rotation).y > 0;

	getFromRagdollAnimation->PlayAnimation(onFront ? "front" : "back", false, 0);

	if (getFromRagdollAnimation->IsAnimationPlaying() == false)
	{
		Logger::Error("GetFromRagdoll animation not found!");
		assert(false);
	}

	getFromRagdollAnimation->Update(0.0f);

	std::unordered_map<hashed_string, mat4> firstFrame;
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), getFromRagdollAnimation->GetAnimationPose(), firstFrame);
	const vec3 firstPelvis = vec3(firstFrame["pelvis"][3]);

	// Faces the way the spine lies, and stands where the clip's first frame puts its pelvis over the one on the ground.
	const float yaw = onFront ? MathHelper::FindLookAtRotation(pelvisPos, neckPos).y
		: MathHelper::FindLookAtRotation(neckPos, pelvisPos).y;

	mesh->Position = vec3(0);

	const auto ground = Physics::LineTrace(pelvisPos, pelvisPos - vec3(0, 2.0f, 0), BodyType::World);
	// The controller's ground cast (CharacterController::CheckGroundAt) holds a standing body this far over the floor.
	const float standingClearance = 0.03f;
	const float feetHeight = ground.hasHit ? ground.position.y + standingClearance : pelvisPos.y - 0.15f;

	const auto feetFor = [&](float turn, const vec3& shift)
	{
		mesh->Rotation = vec3(0, yaw + turn, 0);
		const vec3 pelvisOffset = vec3(mesh->GetWorldMatrix() * vec4(firstPelvis, 1.0f));
		return vec3(pelvisPos.x - pelvisOffset.x, feetHeight, pelvisPos.z - pelvisOffset.z) + shift;
	};

	// Lying against or over something, that place can be inside it. Then the lying body turns and slides, as little as it
	// can, to where a standing one has room; with no such place around it gets up where it lies.
	float bestTurn = 0.0f, bestCost = 0.0f;
	vec3 bestShift = vec3(0);
	if (HasRoomToStand(feetFor(0.0f, vec3(0)), pelvisPos) == false)
	{
		const float costPerDegree = 0.5f / 90.0f;   // a quarter turn looks as bad as sliding half a metre
		bestCost = std::numeric_limits<float>::max();
		for (int turnStep = -6; turnStep < 6; ++turnStep)
		{
			const float turn = turnStep * 30.0f;
			for (int slide = 0; slide <= 24; ++slide)
			{
				const float distance = slide == 0 ? 0.0f : 0.2f * static_cast<float>(1 + (slide - 1) / 8);
				const float cost = std::abs(turn) * costPerDegree + distance;
				if (cost >= bestCost) continue;

				const vec3 shift = MathHelper::GetForwardVector(vec3(0, 45.0f * static_cast<float>(slide % 8), 0)) * distance;
				if (HasRoomToStand(feetFor(turn, shift), pelvisPos) == false) continue;

				bestTurn = turn;
				bestShift = shift;
				bestCost = cost;
			}
		}
		if (bestCost == std::numeric_limits<float>::max())
			bestCost = 0.0f;
	}
	ragdollBlendTime = 0.8f + 0.6f * bestCost;
	const vec3 meshPos = feetFor(bestTurn, bestShift);

	Position = meshPos + vec3(0, controller->height / 2.0f, 0);
	controller->SetPosition(Position);
	// Placed every frame while it lay there, the capsule has gathered a fall speed that would drive it into the ground,
	// and a step smoothing offset (from being snapped back up to standing height) that would sink the mesh under it.
	controller->SetVelocity(vec3(0));
	controller->UpdateSmoothPosition(1.0f);
	mesh->Position = meshPos;

	ragdollPelvisModel = glm::inverse(mesh->GetWorldMatrix()) * oldPelvisWorld;

	mesh->StopRagdoll();

	returningFromRagdoll = true;

	movingDirection = MathHelper::GetForwardVector(mesh->Rotation);
	desiredDirection = movingDirection;


}

void NpcBase::UpdateReturnFromRagdoll()
{



	if (getFromRagdollAnimation->IsAnimationPlaying() == false)
	{
		if (returningFromRagdoll)
		{
			returningFromRagdoll = false;
			stunnedRagdoll = false;
			reaction->OnStoodUp();
		}
		return;
	}


	auto meshPose = mesh->GetAnimationPose();

	getFromRagdollAnimation->Update(reaction->GetUpPace());   // it waits for a body that falls behind

	const float blendInTime = ragdollBlendTime;
	float blendOutTime = 0.7f;

	const float blendIn = glm::smoothstep(0.0f, 1.0f, getFromRagdollAnimation->GetAnimationTime() / blendInTime);

	auto animationPose = getFromRagdollAnimation->GetAnimationPose();

	auto newPose = AnimationPose::Lerp(ragdollPose, animationPose, blendIn);

	// The pelvis is blended in model space: its local transforms hang on two different root transforms.
	std::unordered_map<hashed_string, mat4> clipModel;
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), animationPose, clipModel);

	const auto lying = MathHelper::DecomposeMatrix(ragdollPelvisModel);
	auto pelvis = MathHelper::DecomposeMatrix(clipModel["pelvis"]);
	pelvis.Position = mix(lying.Position, pelvis.Position, blendIn);
	pelvis.RotationQuaternion = glm::slerp(lying.RotationQuaternion, pelvis.RotationQuaternion, blendIn);

	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), newPose, {}, {}, "pelvis", pelvis.ToMatrix());

	// Turning a limb from the one pose into the other swings it through an arc that can dip into the floor: a hand or a
	// foot is never taken lower than it is at either end of the blend.
	if (blendIn < 1.0f)
	{
		auto startPose = ragdollPose;
		AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), startPose, {}, {}, "pelvis", ragdollPelvisModel);

		std::unordered_map<hashed_string, mat4> startModel;
		std::unordered_map<hashed_string, mat4> blendedModel;
		AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), startPose, startModel);
		AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), newPose, blendedModel);

		static const char* limbs[4][3] = { { "thigh_l", "calf_l", "foot_l" }, { "thigh_r", "calf_r", "foot_r" },
			{ "upperarm_l", "lowerarm_l", "hand_l" }, { "upperarm_r", "lowerarm_r", "hand_r" } };
		for (const auto& limb : limbs)
		{
			const hashed_string end(limb[2]);
			const float lowest = std::min(startModel[end][3].y, clipModel[end][3].y);
			vec3 target = vec3(blendedModel[end][3]);
			if (target.y >= lowest) continue;

			target.y = lowest;
			AnimationPose::ApplyTwoBoneIKInPlace(mesh->GetRootNode(), newPose, limb[0], limb[1], limb[2], target, 1.0f);
		}
	}

	float lerpProgressFromEnd = ((blendOutTime - (getFromRagdollAnimation->GetAnimationDuration() - getFromRagdollAnimation->GetAnimationTime())) / blendOutTime);

	newPose = AnimationPose::Lerp(meshPose, newPose, 1.0f - lerpProgressFromEnd);

	// So far that is what it wants to do. The body does it with its muscles, and what is in its way or hits it shows.
	reaction->GetUpWith(newPose, getFromRagdollAnimation->GetAnimationDuration() - getFromRagdollAnimation->GetAnimationTime(), Time::DeltaTimeF);

	mesh->PasteAnimationPose(newPose);


}


// ── Body reaction (Engine/BodyReaction): what hits and pushes do to his body ──

void NpcBase::CreateBodyReaction()
{
	reaction = std::make_unique<ReactiveBody>(this, mesh, controller, BodyReactionRig(), BodyReactionTuning());
	reaction->LoadAssets();
	animatedPose = mesh->GetAnimationPose();
}

// Bullets and explosions only. A sword plays the stun animation instead.
void NpcBase::ReactToHit(float damage, const vec3& point, const vec3& direction, const string& bone, Entity* weapon)
{
	if (dead || weapon == nullptr || length(direction) < 0.001f) return;

	const bool isBullet = weapon->ClassName == "bullet";
	const bool isExplosion = weapon->ClassName == "explosion";

	if (isBullet == false && isExplosion == false) return;

	const vec3 along = normalize(direction);
	const float impulse = 4.0f * std::min(1.0f, damage / 10.0f) + damage * 0.35f; // a shotgun pellet has less than a bullet

	reaction->Hit({ bone, point, along * impulse });

	if (isExplosion)
		PushBody(MathHelper::Normalized(MathHelper::XZ(along)) * std::min(6.0f, damage * 0.06f));
}

// Shows the animation, or what the body makes of it.
void NpcBase::UpdateBodyReaction()
{
	reaction->SetCrouched(controller->isCrouched);
	reaction->SetWalk(walkVelocity);
	reaction->SetGun(weaponMesh->Visible, weaponPose != WeaponPose::Holstered && combat->AimsAtTarget());

	AnimationPose bodyPose;

	if (reaction->Update(animatedPose, Time::DeltaTimeF, bodyPose))
		mesh->PasteAnimationPose(bodyPose);
	else if (hasNewAnimatedPose)
		mesh->PasteAnimationPose(animatedPose);

	hasNewAnimatedPose = false;

	for (const BodyReactionEvent& event : reaction->TakeEvents())
	{
		if (event.type != BodyReactionEventType::FallRequested) continue;

		StartStunnedRagdoll();
		reaction->ApplyFallKick(event.fall);
	}
}

// Every frame, how he wants to walk. While he staggers his body carries him along, and his own walk is only a part of that.
void NpcBase::SetWalkVelocity(const vec3& velocity)
{
	walkVelocity = velocity;
	isCarriedByBody = reaction->MovesOwner();

	vec3 move = isCarriedByBody ? reaction->BodyVelocity() : walkVelocity;
	move.y = controller->GetVelocity().y;

	controller->SetVelocity(move);
}

vec3 NpcBase::GetWalkVelocity() const
{
	return isCarriedByBody ? walkVelocity : MathHelper::XZ(controller->GetVelocity());
}

void NpcBase::Destroy()
{

	Entity::Destroy();

	mesh->ClearHitboxes();

	VoiceSoundPlayer->Destroy();
	AiPerceptionSystem::RemoveTarget(observationTarget);
	AiPerceptionSystem::RemoveObserver(observer);

}

void NpcBase::PlayPhrace(std::string name)
{

	if (EngineMain::MainInstance->SimulatingGameTicks) return;

	if (VoiceSoundPlayer == nullptr) return;

	const bool isFromOtherLevel = globalPhraceDelay.GetRemainTime() > 1.0; // the game time starts again in every level

	if (globalPhraceDelay.Wait() && isFromOtherLevel == false) return;

	if (name.empty()) return;

	lastPhrace = name;

	auto phrase = FmodEventInstance::Create(vo_base_event_path + name);

	if (phrase == nullptr) return; // unvoiced

	VoiceSoundPlayer->Stop();
	VoiceSoundPlayer->SetSound(phrase);
	VoiceSoundPlayer->Play();

	globalPhraceDelay.AddDelay(1.0f);

}

void NpcBase::Update()
{
	Entity::Update();

	UpdateTask();

}

void NpcBase::AsyncUpdate()
{
	ZoneScopedN("NpcBase::AsyncUpdate");

	if (controller)
	{
		ZoneScopedN("Controller Update");

		if (taskState.HasToLockPosition == false || DoingTask == false)
		{
			controller->Update(Time::DeltaTimeF);
			Position = controller->GetSmoothPosition();
		}


	}

	{
		ZoneScopedN("PathFollow Wait");

		pathFollow.WaitToFinish();
	}

	//DebugDraw::Line(pathFollow.desiredTarget, pathFollow.desiredTarget + vec3(0, 1, 0));

	if (dead == false)
	{
		{
			ZoneScopedN("UpdateObserver");
			UpdateObserver();
		}

		UpdateSpeed();

		{
			ZoneScopedN("FindWhoToTell");
			FindWhoToTell();
			FindGuardsToCall();
		}

		{
			ZoneScopedN("UpdateState");
			UpdateState();
		}

		UpdateSpineRotation();

		{
			ZoneScopedN("UpdateScheduledTask");
			UpdateScheduledTask();
		}
	}

	if (dead)
	{
		{
			ZoneScopedN("Dead UpdateAnimations");
			UpdateAnimations();
		}

		{
			ZoneScopedN("Dead UpdateHitboxes");

			if (mesh->WasRended)
			{
				mesh->UpdateHitboxes();
			}
			else if (tickIntervalDelay.Wait() == false)
			{
				mesh->UpdateHitboxes();
			}
		}

		weaponMesh->Visible = false;

		{
			ZoneScopedN("Dead UpdateWeaponMesh");
			UpdateWeaponMesh();
		}

		return;
	}

	auto headHitbox = mesh->FindHitboxByName("neck_01");

	if (headHitbox)
	{
		VoiceSoundPlayer->Position = FromPhysics(headHitbox->GetPosition());
	}

	VoiceSoundPlayer->Velocity = controller->GetVelocity();

	vec3 curMove = GetWalkVelocity();

	bool lockAtTarget = false;

	if (GetTarget() && DoingTask == false && IsDealingWithTarget())
	{
		const bool standsStill = SeesTarget() && length(curMove) < 1;
		const bool isNextToTarget = SeesTarget() && distance(currentTarget.lastSeenPosition, Position) < 2.5f;

		lockAtTarget = combat->FacesTarget() || standsStill || isNextToTarget;
	}

	if (isStunned() || mesh->InRagdoll)
	{
		ZoneScopedN("Stunned/Ragdoll");

		{
			ZoneScopedN("UpdateStunnedReturn");
			UpdateStunnedReturn();
		}

		SetWalkVelocity(vec3());
	}
	else if (IsPlayingRootMotionAnimation())
	{
		ZoneScopedN("RootMotion");

		SetWalkVelocity(vec3());

		if (lockAtTarget && combat->IsSwinging())
		{
			ZoneScopedN("RootMotion LockAtTarget");

			desiredLookVector = currentTarget.lastSeenPosition - Position;

			movingDirection = MathHelper::Interp(
				movingDirection,
				desiredLookVector,
				Time::DeltaTimeF,
				15.0f
			);
		}
	}
	else if (movementLockDelay.Wait())
	{
		ZoneScopedN("MovementLocked");

		desiredDirection = MathHelper::Interp(
			curMove,
			vec3(),
			Time::DeltaTimeF,
			5.0f
		);

		SetWalkVelocity(desiredDirection);
	}
	else
	{
		ZoneScopedN("Movement Update");

		desiredDirection = vec3(0);

		const bool runsAlong = length(runDirection) > 0.01f;

		if (runsAlong == false && (pathFollow.reachedTarget == false || pathFollow.CalculatedPath == false))
		{
			ZoneScopedN("PathFollow Request");

			pathFollow.UpdateStartAndTarget(Position, desiredTargetLocation);
			pathFollow.TryPerform();
		}

		if (runsAlong || (pathFollow.reachedTarget == false && pathFollow.CalculatedPath))
		{
			ZoneScopedN("PathFollow Move");

			{
				ZoneScopedN("UpdateDoorUpdate");
				UpdateDoorUpdate();
			}

			vec3 dir = runsAlong ? runDirection : MathHelper::XZ(pathFollow.CalculatedTargetLocation - Position);

			if (length(dir) > 0.001f)
			{
				vec3 newMove = normalize(dir) * speed;

				vec3 curMove = GetWalkVelocity();

				desiredDirection = MathHelper::Interp(
					curMove,
					newMove,
					Time::DeltaTimeF,
					5.0f
				);

				if (lockAtTarget == false)
				{
					movingDirection += desiredDirection * Time::DeltaTimeF * 3.0f;
				}

				desiredLookVector = movingDirection;
			}
		}
		else
		{
			ZoneScopedN("Idle Movement");

			vec3 curMove = GetWalkVelocity();

			desiredDirection = MathHelper::Interp(
				curMove,
				vec3(0),
				Time::DeltaTimeF,
				8.0f
			);

			if (lockAtTarget == false)
			{
				movingDirection = MathHelper::Interp(
					movingDirection,
					desiredLookVector,
					Time::DeltaTimeF,
					2
				);
			}
		}

		if (lockAtTarget)
		{
			ZoneScopedN("LockAtTarget");

			desiredLookVector = currentTarget.lastSeenPosition - Position;

			movingDirection = MathHelper::Interp(
				movingDirection,
				desiredLookVector,
				Time::DeltaTimeF,
				4.0f
			);
		}

		{
			ZoneScopedN("Normalize MovementDirection");

			if (length(movingDirection) > 1.0f)
			{
				movingDirection = normalize(movingDirection);
			}

			if (length(movingDirection) < 0.5f && length(movingDirection) > 0.01f)
			{
				movingDirection = normalize(movingDirection) * 0.3f;
			}
		}

		{
			ZoneScopedN("Apply Velocity");
			SetWalkVelocity(desiredDirection);
		}
	}

	runDirection = vec3();

	UpdateHeadTurn();

	{
		ZoneScopedN("Mesh Transform Update");

		mesh->Position = Position - vec3(0, controller->height / 2.0f, 0);

		mesh->Rotation = vec3(
			0,
			MathHelper::FindLookAtRotation(vec3(), movingDirection).y,
			0
		);
	}

	{
		ZoneScopedN("UpdateAnimations"); // after the mesh is in its place: the graph is told where he stands
		UpdateAnimations();
	}

	{
		ZoneScopedN("UpdateBodyReaction");
		UpdateBodyReaction();
	}

	{
		ZoneScopedN("UpdateReturnFromRagdoll");
		UpdateReturnFromRagdoll();
	}

	{
		ZoneScopedN("UpdateHitboxes");

		if (mesh->WasRended || reaction->IsActive())
		{
			mesh->UpdateHitboxes();
		}
		else if (tickIntervalDelay.Wait() == false)
		{
			mesh->UpdateHitboxes();
		}
	}

	{
		ZoneScopedN("UpdateWeaponMesh");
		UpdateWeaponMesh();
	}

	{
		ZoneScopedN("TickIntervalDelay");

		if (tickIntervalDelay.Wait() == false)
		{
			if (EngineMain::MainInstance->SimulatingGameTicks)
			{
				tickIntervalDelay.AddDelay(RandomHelper::RandomFloat() + 0.5f);
			}
			else
			{
				tickIntervalDelay.AddDelay(
					0.15f + distance(Position, Camera::position) / 200.0f
				);
			}
		}
	}
}


void NpcBase::UpdateWeaponMesh()
{

	weaponMesh->Visible = false;

	if (weaponPose == WeaponPose::Holstered) return;

	if (taskState.AllowWeapon == false && DoingTask)
	{
		return;
	}

	weaponMesh->Visible = true;

	const mat4 rotationFixMatrix = MathHelper::GetRotationMatrix(vec3(90, 0, 0));

	auto weaponTrans = MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("weapon") * rotationFixMatrix);

	weaponMesh->Position = weaponTrans.Position;
	weaponMesh->Rotation = weaponTrans.Rotation;


}

void NpcBase::LateUpdate()
{
	UpdateObservationTarget();

	if (dead)
	{
		npcsToTell.clear();
		guardsToCall.clear();
		pendingTargetLostSpreads.clear();
		return;
	}

	if (state)
		state->LateUpdate();

	UpdateCrouch();

	ShareTargetKnowlage();
	CallGuards();
	SpreadTargetLost();
	TellSuspicions();
	panic->UpdateFear();
	UpdatePublicTargets();
}

void NpcBase::UpdateDoorUpdate()
{

	if (observer->id % 3 != (EngineMain::MainInstance->frame + 1) % 3) return;


	auto trimmedPath = MathHelper::GetPathWithLength(Position, pathFollow.CurrentPath, 3.0f);

	if (length(runDirection) > 0.01f)
		trimmedPath = { Position, Position + runDirection * 3.0f };


	bool first = true;

	vec3 prevPoint = vec3();

	for (auto& point : trimmedPath)
	{
		if (first)
		{
			prevPoint = point;
			first = false;
			continue;
		}

		auto hitResult = Physics::LineTrace(prevPoint + vec3(0, 0.2f, 0), point + vec3(0, 0.5f, 0), BodyType::MainBody);

		if (hitResult.hasHit)
		{
			auto door = dynamic_cast<IDoor*>(hitResult.entity);
			if (door)
			{

				if (door->IsDoorOpen() == false)
				{
					door->OpenFromPosition(Position);
				}

			}
		}

		prevPoint = point;

	}


}

std::shared_ptr<CombatBase> NpcBase::CreateCombat()
{
	if (npcType == NpcType::Guard)
		return make_shared<CombatRanged>(this);

	return make_shared<CivilianCombat>(this);
}

std::shared_ptr<CombatBase> NpcBase::SelectCombat() const
{
	if (npcType == NpcType::Guard && IsInCombat() == false) return arresting; // the warning comes first

	return combat;
}

std::shared_ptr<NpcState> NpcBase::SelectState()
{
	if (taskState.CanBeCanceled == false) return job; // he has to stand up first
	if (panic->IsScared() && panic->CanTellGuard() == false) return panic; // his own life first
	if (IsDealingWithTarget()) return SelectCombat();
	if (currentInvestigation) return currentInvestigation;

	return job;
}

void NpcBase::UpdateState()
{

	if (isStunned())
	{
		combat->StopFight();
		return;
	}

	std::shared_ptr<NpcState> newState = SelectState();

	if (newState != state)
	{
		if (state)
			state->Exit();

		StopMovement();

		state = newState;
		DoingTask = state == job;

		state->Enter();
	}

	state->Update(Time::DeltaTimeF);

}

void NpcBase::UpdateObserver()
{

	if (!observer) return;

	UpdateEyes();

	for (auto& [id, target] : knownTargets)
	{
		target.lostSight = target.sees;
		target.sees = false;
		target.isFocused = false;
	}

	for (const std::shared_ptr<ObservationTarget>& seen : observer->visibleTargets)
	{
		if (seen->ownerId == Id) continue;

		if (seen->HasTag("dead"))
			SeeBody(seen);
		else if (IsNeutral(seen) || IsHostile(seen))
			SeeTarget(seen);
		else if (seen->HasTag("in_trouble"))
			TryStartInvestigation(InvestigationReason::NpcInTrouble, seen->position, seen->ownerId);
	}

	for (auto& [id, target] : knownTargets)
	{
		UpdateKnownTarget(target);
	}

	currentTarget = SelectTarget();
}

void NpcBase::UpdateEyes()
{

	observer->vision.rangeScale = currentTarget.threat == TargetThreat::Attack ? 1.6f : 1.0f; // sees further in a fight

	if (distance(Camera::finalizedPosition, Position) < 40)
	{

		MathHelper::Transform headTrans;

		headTrans = MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("head"));

		observer->forward = MathHelper::TransformVector(vec3(0, -1, 0), headTrans.RotationQuaternion);

		observer->position = headTrans.Position - observer->forward * 0.2f;
	}
	else
	{
		observer->forward = movingDirection;

		observer->position = Position + vec3(0, 0.65, 0);
	}

}

// Whoever stands next to a body is blamed for it. When nobody does, he goes and looks at it.
void NpcBase::SeeBody(const std::shared_ptr<ObservationTarget>& body)
{
	knownTargets.erase(body->ownerId); // nothing to do about him any more

	if (IsHostile(body)) return;
	if (body->HasTag("body") == false) return; // somebody has looked at it already

	bool suspectNearby = false;

	for (const std::shared_ptr<ObservationTarget>& seen : observer->visibleTargets)
	{
		if (seen->npc || IsNeutral(seen) == false) continue;
		if (distance(body->position, seen->position) > 8) continue;

		suspectNearby = true;

		TargetInfo& suspect = GetKnownTarget(seen->ownerId);

		RaiseDetection(suspect, GetDetectionSpeed(Crime::NearBody));

		if (suspect.detection_progress >= 1.0f)
			TryCommitCrime(Crime::NearBody, seen->ownerId);
	}

	if (suspectNearby == false)
		TryStartInvestigation(InvestigationReason::Body, body->position, body->ownerId);
}

void NpcBase::SeeTarget(const std::shared_ptr<ObservationTarget>& seen)
{
	TargetInfo& target = GetKnownTarget(seen->ownerId);

	target.sees = true;
	target.lostSight = false;
	target.lastSeenPosition = seen->position;
	if (Entity* targetRef = Level::Current->FindEntityWithId(target.id))
		target.lastSeenVelocity = NpcHelper::GetVelocity(targetRef);
	target.lastSeenTime = Time::GameTime;
	target.isActivelyTrespassing = seen->HasTag("trespassing");

	const float focusSpeed = GetFocusSpeed(seen);
	target.isFocused = focusSpeed > 0.0f;

	if (IsHostile(seen))
		target.threat = TargetThreat::Attack;

	const Crime crime = GetSeenCrime(seen);
	target.lastMinCrime = crime;

	if (crime == Crime::None)
	{
		if (target.isFocused && target.threat == TargetThreat::None)
			RaiseDetection(target, focusSpeed, focusLimit);

		return;
	}

	target.sawCrime = true;
	RaiseDetection(target, IsNeutral(seen) ? GetDetectionSpeed(crime) : 10000.0f); // an enemy is recognised at once

	if (target.detection_progress >= 1.0f)
		TryCommitCrime(crime, seen->ownerId);
}

// The worst thing the target is doing right now.
Crime NpcBase::GetSeenCrime(const std::shared_ptr<ObservationTarget>& seen) const
{
	Crime crime = Crime::None;

	if (seen->HasTag("trespassing") && noticeTrespass) crime = std::min(crime, Crime::Trespassing);
	if (seen->HasTag("illegal_weapon")) crime = std::min(crime, Crime::WeaponHolding);
	if (IsHostile(seen)) crime = std::min(crime, Crime::Group_Attack);
	if (seen->HasTag("violentCrime")) crime = std::min(crime, Crime::WeaponFire);

	// He is looking for the one who fired or hit him, and finds him near the place.
	if (currentInvestigation && currentInvestigation->causer == seen->ownerId)
	{
		const float distanceToPlace = distance(seen->position, currentInvestigation->TargetLocation);

		if (currentInvestigation->reason == InvestigationReason::WeaponFire && distanceToPlace < 6)
			crime = std::min(crime, Crime::WeaponFireSound);

		if (currentInvestigation->reason == InvestigationReason::Attacked && distanceToPlace < 10)
			crime = std::min(crime, Crime::WeaponFireAttack);
	}

	return crime;
}

float NpcBase::GetFocusSpeed(const std::shared_ptr<ObservationTarget>& seen) const
{
	if ((seen->HasTag("suspicious") && distance(Position, seen->position) < 7)
		|| distance(Position, seen->position) < 2.5) // crouches near him
		return 0.35f; // 2 seconds to focusLimit

	return 0.0f;
}

void NpcBase::RaiseDetection(TargetInfo& target, float speed, float highest)
{
	if (target.detection_progress < highest)
		target.detection_progress = std::min(highest, target.detection_progress + speed * Time::DeltaTimeF);
}

// What changes with time, for everybody he remembers.
void NpcBase::UpdateKnownTarget(TargetInfo& target)
{
	const bool wanted = target.threat != TargetThreat::None;

	if (target.sees && wanted && target.detection_progress < 1.0f)
	{
		// Somebody who got away before. He recognises him faster while he hunts him.
		RaiseDetection(target, IsHunting(target.id) ? 1.0f : 0.65f);

		if (target.detection_progress >= 1.0f)
			PlayPhrace("target_found");
	}
	else if (IsDealingWith(target) == false)
	{
		const bool seesCrime = target.sees && target.lastMinCrime != Crime::None;
		const bool isWatched = target.isFocused && target.detection_progress <= focusLimit;
		const float lowest = IsHunting(target.id) ? 0.5f : 0.0f; // he expects to see him

		if (seesCrime == false && isWatched == false)
			target.detection_progress = std::max(lowest, target.detection_progress - 0.5f * Time::DeltaTimeF);

		if (target.detection_progress <= 0.0f)
		{
			target.currentCrime = Crime::None;
			target.sawCrime = false;
		}
	}

	target.recognisedTime = IsDealingWith(target) ? target.recognisedTime + Time::DeltaTimeF : 0.0f;

	if (target.sees && target.detection_progress >= 1.0f)
		target.stopUpdateLastSeenPositionDelay.AddDelay(1.0f);

	if (target.stopUpdateLastSeenPositionDelay.Wait())
	{
		if (Entity* targetRef = Level::Current->FindEntityWithId(target.id))
		{
			target.lastSeenPosition = targetRef->Position;
			target.lastSeenVelocity = NpcHelper::GetVelocity(targetRef);
		}
	}

	if (IsDealingWith(target) && Time::GameTime - target.lastSeenTime > 45) // longer than a fight goes on without him
		StopTargetFollow(target.id, target.lastSeenTime);
}

bool NpcBase::IsDealingWith(const TargetInfo& target) const
{
	if (target.detection_progress < 1.0f) return false; // has not recognised him, or gave up
	if (target.threat != TargetThreat::None) return true;

	return target.isActivelyTrespassing && npcType == NpcType::Guard;
}

// He turns his head to him before he does anything about him.
bool NpcBase::IsWorthALook(const TargetInfo& target) const
{
	if (target.sees == false) return false;
	if (target.isFocused) return true;

	const bool didSomething = target.lastMinCrime != Crime::None || target.threat != TargetThreat::None;

	return didSomething && target.detection_progress > 0.5f;
}

// Higher is more important, 0 is not worth his attention.
int NpcBase::GetTargetPriority(const TargetInfo& target) const
{
	if (IsDealingWith(target))
	{
		if (target.threat == TargetThreat::Attack) return 5;
		if (target.threat == TargetThreat::Arrest) return 4;
		return 3; // trespasser
	}

	if (target.threat != TargetThreat::None) return 2; // got away, but he remembers him

	return IsWorthALook(target) ? 1 : 0;
}

TargetInfo NpcBase::SelectTarget() const
{
	const TargetInfo* best = nullptr;
	int bestPriority = 0;
	float bestDistance = 0.0f;

	for (const auto& [id, target] : knownTargets)
	{
		const int priority = GetTargetPriority(target);

		if (priority == 0) continue;
		if (Level::Current->FindEntityWithId(id) == nullptr) continue; // not in this level

		const float distanceToTarget = distance(Position, target.lastSeenPosition);

		bool better = best == nullptr || priority > bestPriority;

		if (best && priority == bestPriority) // the worse crime, then the nearer one
		{
			better = target.currentCrime < best->currentCrime
				|| (target.currentCrime == best->currentCrime && distanceToTarget < bestDistance);
		}

		if (better)
		{
			best = &target;
			bestPriority = priority;
			bestDistance = distanceToTarget;
		}
	}

	return best ? *best : TargetInfo();
}

TargetInfo& NpcBase::GetKnownTarget(const std::string& id)
{
	TargetInfo& target = knownTargets[id];
	target.id = id;

	return target;
}

bool NpcBase::IsNeutral(const std::shared_ptr<ObservationTarget>& target) const
{
	for (const auto& t : target->tags)
	{
		if (neutralTags.contains(t)) return true;
	}
	return false;
}

bool NpcBase::IsHostile(const std::shared_ptr<ObservationTarget>& target) const
{
	for (const auto& t : target->tags)
	{
		if (hostileTags.count(t)) return true;
	}
	return false;
}

void NpcBase::MoveToScheduledTask()
{

	float scheduleTime = Time::GameTime;

}

void NpcBase::UpdateScheduledTask()
{

	if (SimulationId.empty()) return;

	auto SimulationStateRef = NpcSimulationManager::GetSimulationStateRef(SimulationId);


	if (scheduledTask != SimulationStateRef->currentTask)
	{

		scheduledTask = SimulationStateRef->currentTask;

		DesiredTask = scheduledTask;

		//StartTask(SimulationStateRef->currentTask);

	}

}

void NpcBase::UpdateObservationTarget()
{

	observationTarget->tags.clear();

	observationTarget->active = true;

	if (dead)
	{
		observationTarget->position = FromPhysics(mesh->FindHitboxByName("pelvis")->GetPosition()) + vec3(0, 0.5, 0);
	}
	else
	{
		observationTarget->position = Position + vec3(0, 0.5, 0);
	}

	if (dead)
	{
		if (needToInvestigateBody)
		{
			observationTarget->tags.insert("body");

			observationTarget->active = true;

		}
	}

	else
	{
		if (npcType == NpcType::Guard)
		{
			observationTarget->tags = { "guard" };
		}
		else
		{
			observationTarget->tags = { "civilian" };

			if (panic->IsActive())
				observationTarget->tags.insert("panicking");
		}

		if (IsInTrouble())
		{

			observationTarget->tags.insert("in_trouble");

		}
		else
		{
			if (npcType == NpcType::Guard)
			{
				observationTarget->tags.emplace("guard_safe");
			}
		}

	}

	if (dead)
	{
		observationTarget->tags.insert("dead");
	}

	observationTarget->tags.insert(fractionTag);

}


void NpcBase::UpdateSpeed()
{
	speed = (IsDealingWithTarget() || (currentInvestigation && currentInvestigation->Alerted())) ? 5 : 2;

	if (combat->FacesTarget())
	{
		speed = combat->GetSlowSpeed();
	}

	if (state == panic)
		speed = panic->GetSpeed();

	if (HasToWatchHisStep())
		speed = std::min(speed, 2.0f);
}

// Before he does something about a target he only looks at it.
void NpcBase::UpdateHeadTurn()
{
	vec3 desiredRotation = vec3();

	const bool looksAtTarget = IsDealingWithTarget() == false && IsWorthALook(currentTarget);

	if (looksAtTarget || looksAround)
	{
		const vec3 lookVector = looksAtTarget ? currentTarget.lastSeenPosition - observer->position : lookDirection;
		const vec3 localVector = MathHelper::RotateVector(lookVector, mesh->Rotation * -1.0f);

		desiredRotation = MathHelper::FindLookAtRotation(vec3(), localVector);

		if (glm::isnan(desiredRotation.x) || glm::isnan(desiredRotation.y))
			desiredRotation = vec3();
	}

	const bool isAlarmed = currentTarget.detection_progress > 0.5f && currentTarget.DidNothingWrong() == false;
	const float turnSpeed = isAlarmed || looksAround ? 5.0f : 2.0f; // slower when he only keeps an eye on him
	looksAround = false;

	headRotation.x = mix(headRotation.x, glm::clamp(desiredRotation.x, -30.0f, 30.0f), Time::DeltaTimeF * turnSpeed);
	headRotation.y = mix(headRotation.y, glm::clamp(desiredRotation.y, -70.0f, 70.0f), Time::DeltaTimeF * turnSpeed);
}

void NpcBase::GlanceAt(const vec3& position)
{
	looksAround = true;
	lookDirection = position - observer->position;
}

void NpcBase::RunAlong(const vec3& direction)
{
	runDirection = MathHelper::Normalized(MathHelper::XZ(direction));
}

void NpcBase::LookTowards(const vec3& direction)
{
	looksAround = true;
	lookDirection = direction;

	const float bodyYaw = MathHelper::FindLookAtRotation(vec3(), movingDirection).y;
	const float lookYaw = MathHelper::FindLookAtRotation(vec3(), direction).y;

	const float angle = std::remainder(lookYaw - bodyYaw, 360.0f);

	if (std::abs(angle) > 45.0f)
	{
		const float turn = std::min(std::abs(angle) - 45.0f, 180.0f * Time::DeltaTimeF);

		movingDirection = MathHelper::GetForwardVector(vec3(0, bodyYaw + std::copysign(turn, angle), 0));
	}

	desiredLookVector = movingDirection;
}

// LateUpdate, because it changes his body in the physics world.
void NpcBase::UpdateCrouch()
{
	if (controller->onGround == false || isStunned() || mesh->InRagdoll) return;

	if (combat->IsDucking() && HasToWatchHisStep() == false)
		controller->Crouch();
	else
		controller->UnCrouch();
}

bool NpcBase::IsPlayingRootMotionAnimation()
{
	return false;
}

// He bends towards the target he deals with, and aims at it or at the place where he saw it last.
void NpcBase::UpdateSpineRotation()
{
	vec3 desiredSpineRotation = vec3();

	if (SeesTarget() || combat->FacesTarget())
	{
		vec3 lookAtTargetVector = normalize(currentTarget.lastSeenPosition - Position);

		vec3 localVector = MathHelper::RotateVector(lookAtTargetVector, mesh->Rotation * -1.0f);

		desiredSpineRotation = MathHelper::FindLookAtRotation(vec3(), localVector);

		if (glm::isnan(desiredSpineRotation.x) || glm::isnan(desiredSpineRotation.y) || glm::isnan(desiredSpineRotation.z))
		{
			desiredSpineRotation = spineRotation;
		}
	}

	spineRotation = mix(spineRotation, desiredSpineRotation, Time::DeltaTimeF * 10);

	if (glm::isnan(spineRotation.x) || glm::isnan(spineRotation.y) || glm::isnan(spineRotation.z))
	{
		spineRotation = vec3();
	}
}

void NpcBase::GetAwareness(std::vector<AwarenessReading>& out) const
{
	for (const auto& entry : knownTargets)
	{
		if (entry.second.detection_progress <= 0.0f || entry.second.DidNothingWrong()) continue;

		AwarenessReading reading;
		reading.subject = entry.first;
		reading.value = entry.second.detection_progress;

		if (panic->IsActive() && panic->GetDanger().id == entry.first)
			reading.value = 1.0f; // he knows who he runs from

		out.push_back(reading);
	}
}

NpcSimulationState* NpcBase::GetSimulationStateRef()
{

	return NpcSimulationManager::GetSimulationStateRef(SimulationId);

}

WeaponPose NpcBase::SelectWeaponPose() const
{
	if (npcType != NpcType::Guard || currentTarget.threat == TargetThreat::None) return WeaponPose::Holstered;
	if (mesh->InRagdoll || IsOnTheGround()) return WeaponPose::Holstered;

	const bool isReady = IsDealingWithTarget() || IsHunting(currentTarget.id);

	if (combat->UsesSword())
		return isReady ? WeaponPose::Sword : WeaponPose::SwordHeld;

	if (combat->AimsAtTarget()) return WeaponPose::Aimed;

	return isReady ? WeaponPose::Ready : WeaponPose::Held;
}

// Tells the anim graph what he does. Which clips that makes, and how they blend, is in guard.animgraph.json (Anim Studio).
void NpcBase::UpdateAnimations(bool forceFullUpdate)
{
	weaponPose = SelectWeaponPose();

	if (EngineMain::MainInstance->SimulatingGameTicks)
		mesh->WasRended = false;

	if (dead)
	{
		if (mesh->WasRended)
			mesh->PasteAnimationPose(animatedPose); // the ragdoll only moves the bones that have a body
		return;
	}

	const vec3 velocity = isCarriedByBody ? walkVelocity * reaction->WalkShare() : controller->GetVelocity(); // the legs only show his own walk

	anim.Set("speed", length(velocity));

	// sideways and backwards when he walks one way and faces another
	anim.Set("moveForward", glm::dot(MathHelper::XZ(velocity), MathHelper::GetForwardVector(mesh->Rotation)));
	anim.Set("moveRight", glm::dot(MathHelper::XZ(velocity), MathHelper::GetRightVector(mesh->Rotation)));

	anim.Set("crouched", controller->isCrouched);
	anim.Set("scared", npcType != NpcType::Guard && (IsInCombat() || panic->IsActive()));

	anim.Set("weapon", weaponPose);
	anim.Set("blocking", combat->IsBlocking());

	anim.Set("aimPitch", spineRotation.x);
	anim.Set("aimYaw", spineRotation.y);
	anim.Set("gazePitch", headRotation.x);
	anim.Set("gazeYaw", headRotation.y);

	anim.Update(Time::DeltaTimeF, mesh->GetWorldMatrix()); // also when nobody sees him: what he plays goes on

	for (const AnimNotify& notify : anim.Came())
		combat->OnAnimationEvent(notify);

	if (reaction->IsActive() && reaction->State() != BodyReactionState::Fallen)
		forceFullUpdate = true; // his body follows the animation, seen or not

	if (mesh->WasRended == false && forceFullUpdate == false) return;

	if (mesh->InRagdoll == false)
		animatedPose = anim.GetPose().ToAnimationPose();

	hasNewAnimatedPose = true; // UpdateBodyReaction shows it
}

void NpcBase::LoadAssets()
{

	SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/SFX.bank");
	SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/VO.bank");

	StealthGore::LoadAssets();

	mesh->LoadFromFile(modelPath);
	mesh->DepthPrePath = false;
	mesh->Masked = true;
	//mesh->Transparent = true;

	mesh->LoadMetaFromFile("GameData/models/npc/base.glb.skmm");
	// A ragdoll gets more solver iterations than the rest of the world, so its joints hold under hard hits.
	mesh->RagdollVelocitySteps = 10;
	mesh->RagdollPositionSteps = 4;
	// A loose, heavy body: the joints have no springs and no friction, so nothing holds a posture up. What keeps loose
	// limbs from swinging on and on is damping of the joints, which slows no fall. It is light, so a limb swings free and a
	// leg goes to and fro from the hip a few times. The bodies themselves are hardly damped.
	mesh->RagdollAngularDamping = 0.5f;
	mesh->RagdollJointDamping = 2.0f;
	mesh->RagdollCorrection.enabled = true;
	// On its back a body can rest with a knee standing on its folded leg.
	mesh->RagdollCorrection.raisedKneeHeight = 0.25f;
	// A loose leg on the floor is often a little over 2 cm apart for a moment, which the drawn pose does not show.
	mesh->RagdollCorrection.gapPatience = 0.5f;
	// Lying, the pelvis is about 0.15 m up, on a folded leg up to 0.26 m; over this it is stuck face down on its knees.
	mesh->RagdollCorrection.proppedHeight = 0.29f;
	mesh->CreateHitboxes(this);
	// The body slides a little on the floor: with full grip one that fell on its face stays propped on its knees.
	for (Body* part : mesh->hitboxBodies)
		Physics::SetFriction(part, 0.5f);

	weaponMesh->LoadFromFile("GameData/models/weapons/glock.glb");
	weaponMesh->TexturesLocation = "GameData/models/weapons/glock.glb/";
	weaponMesh->PreloadAssets();
	weaponMesh->DepthPrePath = false; //reduce driver overhead

	getFromRagdollAnimation = new Animation(this);
	getFromRagdollAnimation->LoadFromFile("GameData/animations/npc/standUp.glb");

	// All NPCs move with the clips of base.glb, whatever model they have.
	anim.Load("GameData/animations/npc/graph/guard.animgraph.json");

	//mesh->ColorTexture = AssetRegistry::GetTextureFromFile("GameData/cat.png");



}

// AsyncUpdate: looks for NPCs nearby who don't know yet what he knows. Only reads, they are told in ShareTargetKnowlage.
void NpcBase::FindWhoToTell()
{
	if (knownTargets.empty()) return;
	if (observer->id % 7 != EngineMain::MainInstance->frame % 7) return;

	for (auto& ob : AiPerceptionSystem::GetObserversInRadius(observer->position, npcType == NpcType::Guard ? 7 : 6))
	{
		NpcBase* npc = dynamic_cast<NpcBase*>(ob->ownerPtr);

		if (npc == nullptr || npc == this || npc->fractionTag != fractionTag) continue;

		if (npcType != NpcType::Guard && npc->npcType == NpcType::Guard) continue; // he has to tell him in person (WitnessInvestigation)

		if (HasNewsFor(*npc) == false) continue;

		if (distance(Position, npc->Position) > 2)
			if (Physics::LineTrace(Position, npc->Position, BodyType::WorldOpaque).hasHit)
				continue;

		npcsToTell.push_back(npc);
	}
}

bool NpcBase::HasNewsFor(const NpcBase& npc) const
{
	for (const auto& [id, target] : knownTargets)
	{
		TargetInfo known; // what the other one knows; nothing when it's not in his publicTargets

		if (auto it = npc.publicTargets.find(id); it != npc.publicTargets.end())
			known = it->second;

		if (known.LearnFrom(target, AsksForHelp(target, known))) return true;
	}

	return false;
}

// He does not when he gave up on the target. A guard needs a moment before he does, so whoever is fast can stop him. But somebody
// who knows already that the target is wanted hears it at once.
bool NpcBase::AsksForHelp(const TargetInfo& target, const TargetInfo& listenersTarget) const
{
	if (IsDealingWith(target) == false) return false;

	const bool isNewToHim = listenersTarget.threat == TargetThreat::None;

	return npcType != NpcType::Guard || isNewToHim == false || target.recognisedTime > timeToTell;
}

void NpcBase::ShareTargetKnowlage()
{
	for (NpcBase* npc : npcsToTell)
	{
		npc->LearnFrom(*this);
	}

	npcsToTell.clear();
}

void NpcBase::LearnFrom(const NpcBase& teller)
{
	for (const auto& [id, target] : teller.knownTargets)
	{
		TargetInfo& known = GetKnownTarget(id);
		known.LearnFrom(target, teller.AsksForHelp(target, known));
	}
}

// AsyncUpdate: he fights and sees the target, so he calls all guards around him. From further away they only hear him when
// nothing is in between.
void NpcBase::FindGuardsToCall()
{
	const bool wantsHelp = npcType == NpcType::Guard && IsInCombat() && currentTarget.sees && currentTarget.recognisedTime > timeToTell;

	if (wantsHelp == false || isStunned() || callDelay.Wait()) return;

	callDelay.AddDelay(3.0f); // the fight moves, later others hear him

	const vec3 eyes = observer->position;

	for (auto& ob : AiPerceptionSystem::GetObserversInRadius(eyes, 20.0f))
	{
		NpcBase* npc = dynamic_cast<NpcBase*>(ob->ownerPtr);

		if (npc == nullptr || npc == this || npc->fractionTag != fractionTag || npc->npcType != NpcType::Guard) continue;

		const bool isClose = distance(eyes, ob->position) < 8.0f;

		if (isClose || Physics::LineTrace(eyes, ob->position, BodyType::WorldOpaque).hasHit == false)
			guardsToCall.push_back(npc);
	}
}

// They come to him, and hear about the target when they are there (ShareTargetKnowlage).
void NpcBase::CallGuards()
{
	bool somebodyComes = false;

	for (NpcBase* npc : guardsToCall)
	{
		if (npc->TryStartInvestigation(InvestigationReason::NpcInTrouble, Position, Id, true))
			somebodyComes = true;
	}

	if (somebodyComes)
		PlayPhrace(vo_call_guards);

	guardsToCall.clear();
}

bool TargetInfo::LearnFrom(const TargetInfo& told, bool toldToHelp)
{
	bool learned = false;

	const bool recognised = detection_progress >= 1.0f;

	toldToHelp = toldToHelp && told.threat != TargetThreat::None; // nobody has to help him follow a trespasser

	// Whoever saw him last knows better where he is and if he is still trespassing.
	if (told.lastSeenTime > lastSeenTime + 0.2f)
	{
		if (recognised || toldToHelp || told.isActivelyTrespassing != isActivelyTrespassing)
		{
			lastSeenPosition = told.lastSeenPosition;
			lastSeenVelocity = told.lastSeenVelocity;
			lastSeenTime = told.lastSeenTime;
			isActivelyTrespassing = told.isActivelyTrespassing;
			learned = true;
		}
	}

	if (toldToHelp)
	{
		const bool startsToHelp = recognised == false && Time::GameTime - told.lastSeenTime < 25.0f; // later he only remembers him
		const bool worseCrime = recognised && told.currentCrime < currentCrime;

		if (startsToHelp || worseCrime || told.threat > threat || told.warningTime < warningTime - 0.2f)
		{
			if (startsToHelp)
				detection_progress = 1.0f;

			threat = std::max(threat, told.threat);
			currentCrime = std::min(currentCrime, told.currentCrime);
			warningTime = std::min(warningTime, told.warningTime);
			learned = true;
		}
	}

	return learned;
}

// He almost recognised somebody and lost sight of him: somebody has to go there and look.
void NpcBase::TellSuspicions()
{
	if (isStunned()) return;

	for (const auto& [id, target] : knownTargets)
	{
		if (target.lostSight == false || IsHunting(id)) continue;
		if (target.currentCrime != Crime::None) continue; // he had recognised him before

		if (target.detection_progress > 0.5f && target.detection_progress < 1.0f)
			NpcAlert::Send(InvestigationReason::Suspicious, target.lastSeenPosition, id, observer->position, 13.0f);
	}
}

// What other NPCs can read about him in the next AsyncUpdate.
void NpcBase::UpdatePublicTargets()
{
	publicTargets.clear();

	for (const auto& [id, target] : knownTargets)
	{
		if (target.threat != TargetThreat::None || target.isActivelyTrespassing)
			publicTargets[id] = target;
	}
}

void NpcBase::UpdateTargetLocation(std::string target, vec3 location)
{


	auto res = knownTargets.find(target);

	if (res == knownTargets.end()) return;

	res->second.lastSeenPosition = location;

}

void NpcBase::TryCommitCrime(Crime crime, const std::string& offender)
{
	TargetInfo& target = GetKnownTarget(offender);

	if (crime >= target.currentCrime) return;

	const TargetThreat oldThreat = target.threat;

	target.currentCrime = crime;
	target.stopUpdateLastSeenPositionDelay.AddDelay(0.5f);

	if (crime < Crime::Group_Attack)
	{
		target.threat = TargetThreat::Attack;
	}
	else if (crime < Crime::Group_Arrest)
	{
		target.threat = std::max(target.threat, TargetThreat::Arrest);
	}

	if (crime == Crime::Trespassing && npcType != NpcType::Guard) // a guard deals with him in Arresting
	{
		StopInvestigation(InvestigationReason::Suspicious); // found him
		TryStartInvestigation(InvestigationReason::Trespasser, target.lastSeenPosition, offender);
	}

	if (target.threat == TargetThreat::Attack && oldThreat != TargetThreat::Attack)
	{
		PlayPhrace("arrest_final");
	}
	else if (target.threat == TargetThreat::Arrest && oldThreat == TargetThreat::None)
	{
		if (crime == Crime::WeaponHolding || crime == Crime::WeaponFireSound)
		{
			PlayPhrace("weapon_surrender");
		}
		else if (crime == Crime::NearBody)
		{
			PlayPhrace("arrest");
		}
	}

	currentTarget = SelectTarget();
}

// He stops dealing with a target but still remembers what it is wanted for.
void NpcBase::StopDealingWith(const std::string& id)
{
	auto known = knownTargets.find(id);

	if (known != knownTargets.end())
	{
		TargetInfo& target = known->second;

		target.detection_progress = 0.0f;
		target.sees = false;
		target.currentCrime = Crime::None;
	}

	currentTarget = SelectTarget();
}

void NpcBase::StopTargetFollow(const std::string& id, float lastSeenTime)
{
	const TargetInfo target = GetKnownTarget(id);

	if (target.threat != TargetThreat::None && npcType == NpcType::Guard) // a civilian does not call off the guards
		pendingTargetLostSpreads.push_back({ target.id, lastSeenTime });

	StopDealingWith(target.id);
}

void NpcBase::TargetLost()
{
	const TargetInfo target = currentTarget;

	StopDealingWith(target.id);

	currentInvestigation = nullptr; // this is more important than what he was doing before

	TryStartInvestigation(InvestigationReason::Hunting, target.lastSeenPosition, target.id);
}

bool NpcBase::IsHunting(const std::string& id) const
{
	return currentInvestigation && currentInvestigation->reason == InvestigationReason::Hunting && currentInvestigation->causer == id;
}

void NpcBase::NoticeTargetAt(const std::string& id, const vec3& position)
{
	TargetInfo& target = GetKnownTarget(id);

	if (target.sees) return;

	target.lastSeenPosition = position;
	target.lastSeenVelocity = vec3(); // he only knows that he is there
	target.lastSeenTime = Time::GameTime;
	target.detection_progress = 1.0f; // when he hunts him the fight goes on
}

// LateUpdate: colleagues next to him who have not seen the target any later than he did give up too, and tell the ones next to them.
void NpcBase::SpreadTargetLost()
{
	for (const TargetLostSpreadData& lost : pendingTargetLostSpreads)
	{
		PlayPhrace("target_lost");

		for (auto& ob : AiPerceptionSystem::GetObserversInRadius(Position, 5))
		{
			NpcBase* npc = dynamic_cast<NpcBase*>(ob->ownerPtr);

			if (npc == nullptr || npc == this || npc->fractionTag != fractionTag) continue;

			auto known = npc->knownTargets.find(lost.targetId);

			if (known == npc->knownTargets.end() || npc->IsDealingWith(known->second) == false) continue;

			if (known->second.lastSeenTime < lost.lastSeenTime + 1.0f)
				npc->StopTargetFollow(lost.targetId, lost.lastSeenTime);
		}
	}

	pendingTargetLostSpreads.clear();
}

void NpcBase::Serialize(json& target)
{

	pathFollow.WaitToFinish();

	Entity::Serialize(target);


	animationStateSaveData = mesh->GetAnimationState();

	getFromRagdollAnimationSaveState = getFromRagdollAnimation->GetAnimationState();

	Rotation = mesh->Rotation;

	SERIALIZE_FIELD(target, Rotation);
	SERIALIZE_FIELD(target, desiredDirection);
	SERIALIZE_FIELD(target, movingDirection);
	SERIALIZE_FIELD(target, desiredLookVector);
	SERIALIZE_FIELD(target, speed);
	SERIALIZE_FIELD(target, dead);
	SERIALIZE_FIELD(target, animationStateSaveData);
	SERIALIZE_FIELD(target, getFromRagdollAnimationSaveState);
	SERIALIZE_FIELD(target, ragdollPose);

	StealthGore::Serialize(this, target);

	SERIALIZE_FIELD(target, ragdollPelvisModel);

	SERIALIZE_FIELD(target, pathFollow.acceptanceRadius);
	SERIALIZE_FIELD(target, pathFollow.CalculatedTargetLocation);
	SERIALIZE_FIELD(target, pathFollow.FoundTarget);
	SERIALIZE_FIELD(target, pathFollow.reachedTarget);
	SERIALIZE_FIELD(target, pathFollow.CalculatedPath);
	SERIALIZE_FIELD(target, pathFollow.CurrentPath);


	SERIALIZE_FIELD(target, taskState);

	SERIALIZE_FIELD(target, report_to_guard);
	SERIALIZE_FIELD(target, found_guard);
	SERIALIZE_FIELD(target, closestGuard);

	InvestigationReason investigationReason = InvestigationReason::None;
	if (currentInvestigation)
	{
		investigationReason = currentInvestigation->reason;

		auto investigationData = currentInvestigation->Serialize();

		SERIALIZE_FIELD(target, investigationData);

	}
	SERIALIZE_FIELD(target, investigationReason);


	//SERIALIZE_FIELD(target, currentInvestigation);

	SERIALIZE_FIELD(target, needToInvestigateBody);

	SERIALIZE_FIELD(target, noticeTrespass);

	if (combat)
	{
		json panicData = panic->Serialize();
		SERIALIZE_FIELD(target, panicData);

		json arrestingData = arresting->Serialize();
		SERIALIZE_FIELD(target, arrestingData);

		json combatData = combat->Serialize();
		SERIALIZE_FIELD(target, combatData);
	}

	SERIALIZE_FIELD(target, needHelpStunned);
	SERIALIZE_FIELD(target, stunnedRagdoll);
	SERIALIZE_FIELD(target, stunnedRagdollDelay);
	SERIALIZE_FIELD(target, returningFromRagdoll);

	SERIALIZE_FIELD(target, movementLockDelay);

	SERIALIZE_FIELD(target, DoingTask);
	SERIALIZE_FIELD(target, DoingTaskOld);
	SERIALIZE_FIELD(target, DesiredTask);

	SERIALIZE_FIELD(target, scheduledTask);

	SERIALIZE_FIELD(target, SimulationId);


	json animData = anim.Save();
	SERIALIZE_FIELD(target, animData);

	// Serialize knownTargets map
	json ktJson = json::object();
	for (const auto& pair : knownTargets)
	{
		json infoJson;
		pair.second.Serialize(infoJson);
		ktJson[pair.first] = infoJson;
	}
	target["knownTargets"] = ktJson;

	const std::string currentTargetId = currentTarget.id;
	SERIALIZE_FIELD(target, currentTargetId);

	std::string currentMap = Level::Current->mapName;

	SERIALIZE_FIELD(target, currentMap);
}

void NpcBase::Deserialize(json& source)
{

	reaction->Reset(); // a stagger or a limp is not saved

	Entity::Deserialize(source);

	DESERIALIZE_FIELD(source, Rotation);
	DESERIALIZE_FIELD(source, desiredDirection);
	DESERIALIZE_FIELD(source, movingDirection);
	DESERIALIZE_FIELD(source, desiredLookVector);
	DESERIALIZE_FIELD(source, speed);
	DESERIALIZE_FIELD(source, dead);
	DESERIALIZE_FIELD(source, animationStateSaveData);
	DESERIALIZE_FIELD(source, getFromRagdollAnimationSaveState);
	DESERIALIZE_FIELD(source, ragdollPose);

	StealthGore::Deserialize(this, source);

	DESERIALIZE_FIELD(source, ragdollPelvisModel);

	DESERIALIZE_FIELD(source, pathFollow.acceptanceRadius);
	DESERIALIZE_FIELD(source, pathFollow.CalculatedTargetLocation);
	DESERIALIZE_FIELD(source, pathFollow.FoundTarget);
	DESERIALIZE_FIELD(source, pathFollow.reachedTarget);
	DESERIALIZE_FIELD(source, pathFollow.CalculatedPath);
	DESERIALIZE_FIELD(source, pathFollow.CurrentPath);

	DESERIALIZE_FIELD(source, taskState);

	DESERIALIZE_FIELD(source, report_to_guard);
	DESERIALIZE_FIELD(source, found_guard);
	DESERIALIZE_FIELD(source, closestGuard);

	//DESERIALIZE_FIELD(source, currentInvestigation);

	InvestigationReason investigationReason = InvestigationReason::None;
	DESERIALIZE_FIELD(source, investigationReason);

	if (investigationReason != InvestigationReason::None && source.contains("investigationData"))
	{
		nlohmann::json investigationData;
		DESERIALIZE_FIELD(source, investigationData);

		currentInvestigation = CreateInvestigationFromReason(investigationReason);
		currentInvestigation->Deserialize(investigationData);

	}

	DESERIALIZE_FIELD(source, needToInvestigateBody);

	DESERIALIZE_FIELD(source, noticeTrespass);

	DESERIALIZE_FIELD(source, movementLockDelay);

	json panicData = json::object();
	DESERIALIZE_FIELD(source, panicData);
	panic->Deserialize(panicData);

	json arrestingData = json::object();
	DESERIALIZE_FIELD(source, arrestingData);
	arresting->Deserialize(arrestingData);

	json combatData = json::object();
	DESERIALIZE_FIELD(source, combatData);
	combat->Deserialize(combatData);

	DESERIALIZE_FIELD(source, scheduledTask);

	// Deserialize knownTargets map if present
	if (source.contains("knownTargets"))
	{
		const json& ktJson = source["knownTargets"];
		for (auto it = ktJson.begin(); it != ktJson.end(); ++it)
		{
			TargetInfo info;
			info.Deserialize(it.value());
			knownTargets[it.key()] = info;
		}
	}

	// Not SelectTarget: the target itself may not be loaded yet.
	std::string currentTargetId;
	DESERIALIZE_FIELD(source, currentTargetId);

	currentTarget = knownTargets.contains(currentTargetId) ? knownTargets[currentTargetId] : TargetInfo();

	if(HasTag("npc") == false)
		Tags.push_back("npc");

	if (HasTag(fractionTag) == false)
		Tags.push_back(fractionTag);

	controller->SetPosition(Position);



	if (dead)
	{
		
		if (controller)
		{
			delete controller;
			controller = nullptr;
		}

		/*
		DeathSoundPlayer->Destroy();
		HurtSoundPlayer->Destroy();
		StunSoundPlayer->Destroy();
		AttackSoundPlayer->Destroy();
		DeathSoundPlayer = nullptr;
		HurtSoundPlayer = nullptr;
		StunSoundPlayer = nullptr;
		AttackSoundPlayer = nullptr;
		*/

	}


	mesh->Rotation = Rotation;

	if (source.contains("animationStateSaveData"))
	{
		mesh->SetAnimationState(animationStateSaveData);
		if (getFromRagdollAnimation)
			getFromRagdollAnimation->SetAnimationState(getFromRagdollAnimationSaveState);
	}


	//mesh->Update(0);
	//mesh->PullRootMotion();

	DESERIALIZE_FIELD(source, needHelpStunned);
	DESERIALIZE_FIELD(source, stunnedRagdoll);
	DESERIALIZE_FIELD(source, stunnedRagdollDelay);
	DESERIALIZE_FIELD(source, returningFromRagdoll);

	if (dead || stunnedRagdoll || returningFromRagdoll)
		reaction->EnterFallen();

	animatedPose = mesh->GetAnimationPose();
	hasNewAnimatedPose = false;

	json animData;
	DESERIALIZE_FIELD(source, animData);
	anim.Restore(animData);
	anim.StopSlot("Action", 0.0f); // that he is stunned, kicks or swings is not saved

	DESERIALIZE_FIELD(source, DoingTask);
	DESERIALIZE_FIELD(source, DoingTaskOld);
	DESERIALIZE_FIELD(source, DesiredTask);

	DESERIALIZE_FIELD(source, SimulationId);

	std::string currentMap = "";

	DESERIALIZE_FIELD(source, currentMap);

	if (currentMap != Level::Current->mapName)
	{
		taskState = TaskState();
		scheduledTask = "";
		DesiredTask = "";
		DoingTask = true;
		DoingTaskOld = true;
		currentTarget = TargetInfo();
		anim.StopSlot("Task", 0.0f);

		UpdateObserver();
	}

	// He goes on with what he was doing: no Enter, which would start it from the beginning.
	state = SelectState();
	DoingTask = state == job;

	/*
	if (LevelTraversalSystem::Traveling) //we know that we are being loaded into level and not loaded using save game.
	{

		MoveToScheduledTask();

	}
	*/
}

void NpcBase::PrepareToStartMovement()
{

	pathFollow.WaitToFinish();
	pathFollow.CalculatedPath = false;
	pathFollow.reachedTarget = false;
	pathFollow.isPerformingDelay.AddDelay(-1);

}

void NpcBase::StopMovement()
{

	pathFollow.WaitToFinish();
	pathFollow.CalculatedPath = true;
	pathFollow.reachedTarget = true;
	walking = false;
	//desiredDirection = vec3(0);

}

bool NpcBase::WalkTo(const vec3& target, float acceptanceRadius)
{

	const bool arrived = pathFollow.reachedTarget && pathFollow.CalculatedPath;
	const float moved = distance(target, desiredTargetLocation); // how far the place is from where he goes or has arrived

	if (walking && arrived && moved < 0.1f) return true;

	// A small move on the way is picked up by the next path. Anything else needs a new one at once.
	const bool needsNewPath = walking == false || arrived || moved > 1.0f;

	const bool isGettingFurther = distance(Position, walkProgressPosition) > 0.5f;

	if (needsNewPath || isGettingFurther || movementLockDelay.Wait())
	{
		walkProgressPosition = Position;
		noProgressTime = 0.0f;
	}
	else
	{
		noProgressTime += Time::DeltaTimeF;
	}

	desiredTargetLocation = target;
	pathFollow.acceptanceRadius = acceptanceRadius;

	if (needsNewPath)
	{
		const bool onTheWay = walking && arrived == false && pathFollow.CalculatedPath;

		walking = true;
		PrepareToStartMovement();
		pathFollow.CalculatedPath = onTheWay; // he goes on along the old path until the new one is there
	}

	return false;
}

void NpcBase::BodyInvestigated()
{
	needToInvestigateBody = false;
}

void NpcBase::Task_TargetReached()
{

	if (taskState.HasToMoveToTarget == false) return;

	TaskPoint* taskPoint = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithName(taskState.TaskName));

	if (taskPoint == nullptr)
		return;

	taskState.HasToMoveToTarget = false;

	taskPoint->OnNpcTargetReached(this);


}

TaskState& NpcBase::GetTaskStateRef()
{
	return taskState;
}

void NpcBase::StartTask(const std::string& taskName)
{

	DesiredTask = taskName;

	StopTask();

	TaskPoint* taskPoint = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithName(taskName));

	if (taskPoint == nullptr)
		return;

	taskPoint->NpcEntered(this);

}

void NpcBase::StopTask()
{

	if (taskState.TaskName.empty()) return;

	TaskPoint* taskPoint = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithName(taskState.TaskName));

	if (taskPoint == nullptr) return;

	taskPoint->NpcExited(this);

	taskState = TaskState();

}

void NpcBase::UpdateTask()
{


	TaskPoint* taskPoint = nullptr;

	if (taskState.TaskName.empty() == false)
	{
		taskPoint = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithName(taskState.TaskName));
	}

	bool actualDoingTask = DoingTask;

	if (isStunned())
		actualDoingTask = false;

	// Pushed off a chair or a post he has to be free to take a step. He goes on with the job after that.
	if (HasToWatchHisStep() && (taskState.HasToLockPosition || taskState.TaskStage.empty()))
		actualDoingTask = false;


	if (actualDoingTask)
	{
		if (controller != nullptr)
		{
			if (taskState.HasToLockPosition)
			{
				//Physics::SetMotionType(LeadBody, JPH::EMotionType::Kinematic);
				controller->SetPosition(taskState.LockPosition);
				Position = taskState.LockPosition;
			}
			else
			{

			}
		}
	}

	if (taskPoint == nullptr)
	{

		DoingTaskOld = actualDoingTask;

		if (DesiredTask != "")
		{
			StartTask(DesiredTask);
		}


		return;
	}


	if (actualDoingTask != DoingTaskOld)
	{

		if (actualDoingTask)
		{
			taskPoint->NpcReturned(this);
		}
		else
		{
			taskPoint->NpcInterrupted(this);
		}

	}
	else
	{

		if (actualDoingTask)
		{

			if (IsDealingWithTarget() || currentInvestigation != nullptr || panic->IsScared() || taskState.TaskName != DesiredTask)
			{
				taskPoint->NpcTryInterrupt(this);
			}

		}

	}

	// A task that hands over to the next one (a patrol point) changes the desired task itself.
	if (actualDoingTask)
	{
		taskPoint->NpcUpdate(this);
	}

	DoingTaskOld = actualDoingTask;


	if (DesiredTask != "")
	{
		if (taskState.DoingJob == false && taskState.TaskName != DesiredTask)
		{
			StartTask(DesiredTask);
		}
	}
	

}

void NpcBase::UpdateDebugUI()
{

	ImGui::Begin(Id.c_str());

	if (state)
		ImGui::Text("%s", state->GetDebugText().c_str());

	ImGui::Text("detection:");
	ImGui::SameLine();
	ImGui::ProgressBar(currentTarget.detection_progress);

	ImGui::DragFloat("activeragdoll strength", &mesh->RagdollPoseFollowStrength, 0.1f);
	ImGui::Checkbox("update ragdoll pose", &mesh->UpdateRagdollPose);

	ImGui::End();


	auto hit = Physics::LineTrace(Camera::position, Camera::position + Camera::Forward() * 500.0f, BodyType::CharacterCapsule, {}, {Player::Instance});

	if (hit.entity == this)
	{

		ImGui::Begin("look at npc info");

		ImGui::DragFloat("Health", &Health);

		static const char* threatNames[] = { "none", "arrest", "attack" };

		ImGui::Text("target: %s", currentTarget.id.c_str());
		ImGui::Text("deals with it: %d, sees it: %d, aims at it: %d", IsDealingWithTarget(), currentTarget.sees, combat->AimsAtTarget());
		ImGui::Text("threat: %s, warning time: %.1f", threatNames[(int)currentTarget.threat], currentTarget.warningTime);
		ImGui::Text("trespassing: %d, focused: %d", currentTarget.isActivelyTrespassing, currentTarget.isFocused);
		ImGui::Text("last seen: %.1f s ago", Time::GameTime - currentTarget.lastSeenTime);

		ImGui::Text("last phrase: %s", lastPhrace.c_str());

		ImGui::LabelText("task", taskState.TaskName.c_str());

		ImGui::End();

	}

}

// How long until he looks again for a guard or for a place to run to.
static float GetSearchCooldown()
{
	if (EngineMain::MainInstance->SimulatingGameTicks)
		return 2.3f + RandomHelper::RandomFloat();

	return 0.3f + RandomHelper::RandomFloat() / 3.0f;
}

void NpcBase::FindClosestGuard()
{

	if (findGuardCooldown.Wait()) return;

	found_guard = false;
	closestGuard = "";

	for (auto& npc : AiPerceptionSystem::GetTargetsInRadiusWithTagOrdered(Position, 150, "guard_safe"))
	{

		NpcBase* guardRef = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(npc->ownerId));

		if (guardRef == nullptr || guardRef->dead) continue;

		if (guardRef->hostileTags.count(fractionTag)) continue; // hostile to us

		closestGuard = npc->ownerId;
		found_guard = true;
		break;
	}

	findGuardCooldown.AddDelay(GetSearchCooldown());

}

NpcBase* NpcBase::GetClosestGuard() const
{
	if (found_guard == false) return nullptr;

	NpcBase* guard = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(closestGuard));

	return guard && guard->dead == false ? guard : nullptr;
}

bool NpcBase::IsDealingWith(const std::string& id) const
{
	auto it = publicTargets.find(id);

	return it != publicTargets.end() && IsDealingWith(it->second);
}

bool NpcBase::InvestigationCanBeReTriggered(InvestigationReason reason, string causer)
{
	switch (reason)
	{
	case InvestigationReason::WeaponFire:
		if (currentInvestigation && currentInvestigation->causer == causer)
			return true;
		break;

	// These two are reported every frame while the NPC sees them. Starting over every frame would also lock his movement
	// every frame, and he would stand still for as long as he sees them.
	case InvestigationReason::NpcInTrouble:
	case InvestigationReason::Body:
	case InvestigationReason::Hunting:
		return false;
		break;

	case InvestigationReason::Explosion:
	case InvestigationReason::Suspicious:
	case InvestigationReason::LoudNoise:
	case InvestigationReason::Noise:
	case InvestigationReason::Trespasser:
		return false;
		break;

	case InvestigationReason::LookAt:
		if (currentInvestigation && currentInvestigation->causer == causer)
			return true;
		break;
	case InvestigationReason::None:
		break;
	default:
		break;
	}

	return false;
}

// Civilians run away from this (Panic).
static bool IsDangerous(InvestigationReason reason)
{
	switch (reason)
	{
	case InvestigationReason::Attacked:
	case InvestigationReason::WeaponFire:
	case InvestigationReason::Body:
	case InvestigationReason::Explosion:
	case InvestigationReason::Scream:
		return true;
	default:
		return false;
	}
}

void NpcBase::GetScared(InvestigationReason reason, const vec3& position, const string& causer)
{
	const NpcBase* npc = dynamic_cast<const NpcBase*>(Level::Current->FindEntityWithId(causer));

	Danger danger;
	danger.id = causer;
	danger.position = position;
	danger.isBody = reason == InvestigationReason::Body || (npc && npc->dead);

	if (reason == InvestigationReason::WeaponFire)
		danger.shotTime = Time::GameTime;

	panic->Scare(danger, reason == InvestigationReason::Scream);
}

bool NpcBase::HasNewsForGuard() const
{
	if (currentInvestigation && report_to_guard) return true;

	return IsDealingWithTarget() && KnowsMoreThanGuard(currentTarget.id);
}

bool NpcBase::KnowsMoreThanGuard(const std::string& id) const
{
	const NpcBase* guard = GetClosestGuard();
	const auto target = knownTargets.find(id);

	if (guard == nullptr || target == knownTargets.end() || target->second.sawCrime == false) return false;

	const auto guardsTarget = guard->publicTargets.find(id);

	return guardsTarget == guard->publicTargets.end() || guardsTarget->second.lastSeenTime + 1.0f < target->second.lastSeenTime;
}

bool NpcBase::IsWitnessAgainst(const std::string& id) const
{
	if (npcType == NpcType::Guard || KnowsMoreThanGuard(id) == false) return false;

	const bool reportsHim = currentInvestigation && report_to_guard && currentInvestigation->causer == id;

	return reportsHim || IsDealingWith(id);
}

float NpcBase::GetTellingProgress() const
{
	return currentInvestigation && report_to_guard ? currentInvestigation->GetWaitingProgress() : 0.0f;
}

bool NpcBase::TryStartInvestigation(InvestigationReason reason, vec3 target, string causer, bool sharedByNpc)
{

	if (dead) return false;

	if (CanPanic())
	{
		if (IsDangerous(reason))
			GetScared(reason, target, causer);

		if (reason == InvestigationReason::Scream) return false; // it only scares him
		if (panic->IsScared() && reason > InvestigationReason::Scream) return false; // he has other worries
	}

	if (IsHunting(causer) || (IsInCombat() && causer == currentTarget.id))
	{
		NoticeTargetAt(causer, target);
		return false;
	}

	if (IsInCombat()) return false;

	if (IsDealingWithTarget())
	{
		if (reason == InvestigationReason::WeaponFire && causer == currentTarget.id) // now he knows where his target is
		{
			TargetInfo& targetInfo = GetKnownTarget(causer);
			targetInfo.stopUpdateLastSeenPositionDelay.AddDelay(0.5f);
			targetInfo.lastSeenPosition = target;
		}

		if (currentTarget.threat != TargetThreat::None) return false;
		if (reason > InvestigationReason::Body) return false; // following a trespasser is more important
	}

	if (npcType == NpcType::Guard == false && reason == InvestigationReason::NpcInTrouble) return false;

	if (currentInvestigation && reason > currentInvestigation->reason)
	{
		return false;
	}


	bool restart = currentInvestigation && currentInvestigation->reason == reason;

	float oldRotationTime = 0.0f;

	if (restart)
	{
		oldRotationTime = currentInvestigation->orientTimer;
	}

	if (restart)
	{
		if (InvestigationCanBeReTriggered(reason, causer) == false)
			return false;
	}

	std::shared_ptr<InvestigationBase> investigation = CreateInvestigationFromReason(reason);

	currentInvestigation = investigation;
	investigation->Start(reason, target, causer, sharedByNpc, restart); // can finish at once: a body and no guard to tell

	if (restart)
	{
		investigation->orientTimer = oldRotationTime;
	}

	return true;
}

bool NpcBase::IsInvestigating(InvestigationReason reason, const vec3& place) const
{
	if (dead || currentInvestigation == nullptr || report_to_guard) return false;

	return currentInvestigation->reason <= reason && distance(currentInvestigation->target, place) < 5.0f;
}

void NpcBase::StopInvestigation(InvestigationReason reason)
{
	if (currentInvestigation && currentInvestigation->reason == reason)
		currentInvestigation = nullptr;
}

// His walk moves him, not what the root does in the clips.
void NpcBase::PlayActionAnimation(const std::string& name, float blendIn, float blendOut)
{
	anim.PlayClip(name, { .slot = "Action", .blendIn = blendIn, .blendOut = blendOut, .rootMotion = false });
}

void NpcBase::StopActionAnimation()
{
	anim.StopSlot("Action");
}

bool NpcBase::IsPlayingActionAnimation() const
{
	return anim.IsSlotBusy("Action");
}

void NpcBase::PlayTaskAnimation(const std::string& name, bool loop)
{
	anim.PlayClip(name, { .slot = "Task", .loop = loop, .hold = loop == false, .rootMotion = false });
}

void NpcBase::StopTaskAnimation()
{
	anim.StopSlot("Task");
}


REGISTER_ENTITY(NpcBase, "npc_base")