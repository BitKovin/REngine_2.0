#include "NpcBase.h"

#include <Particle/GlobalParticleSystem.hpp>

#include "Ai/TaskPoint.h"
#include "Animators/NpcHybridAnimator.h"

#include "../Player/Weapons/Projectiles/Bullet.h"
#include "../Player/Player.hpp"

#include "../Enviroment/Door.h"

#include <EngineMain.h>

#include <RandomHelper.h>

#include <LevelTraversalSystem.h>
#include "../NpcSimulationManager.h"

#include <limits>
#include <tracy/tracy/Tracy.hpp>

#include "NpcPerf.h"

#include "../../Gore/GoreSkeletalMesh.h"
#include "../../Gore/StealthGoreAdapter.h"
#include "../../Gore/GoreProfile.h"

NpcBase::NpcBase() : body(*this)
{
	Gore::GoreSkeletalMesh* goreMesh = new Gore::GoreSkeletalMesh(this);
	mesh = goreMesh;
	goreMesh->goreSettings.level = Gore::GoreSettings::Level::Full;
	goreMesh->goreSettings.severAlive = false;   // limbs and the head only come off with the killing blow
	Drawables.push_back(mesh);
	weaponMesh = new StaticMesh(this);
	Drawables.push_back(weaponMesh);

	SaveGame = true;

	Health = 100;

	mesh->UpdatePoseOnlyWhenRendered = true;

	animator = std::make_unique<NpcAnimatorBase>(this);

	Tags.push_back("npc");
	Tags.push_back(fractionTag);

	// knownTargets empty by default, neutralTags already has "player"

	animator = std::make_unique<NpcHybridAnimator>(this);
}

NpcBase::~NpcBase()
{
	if (controller)
		delete controller;
}

void NpcBase::BodyFromData(EntityData data)
{
	Entity::FromData(data);

	defaultTask = data.GetPropertyString("target");
}

void NpcBase::Death()
{

	if (dead) return;

	// The corpse is a ragdoll from here on. This comes before the controller is deleted.
	if (reaction)
	{
		reaction->Reset();
		reaction->EnterFallen();
	}

	//mesh->ClearHitboxes();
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


void NpcBase::BodyOnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{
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

	OnReactionHit(bone, Point, Direction, Damage, Weapon);

	StealthGore::OnNpcPointDamage(this, Damage, Point, Direction, bone, DamageCauser, Weapon, wasAliveBeforeHit);

	if (dead == false && KnocksDown(bone, Damage))
	{
		StartStunnedRagdoll();

		PendingHit down;
		down.knockdown = true;
		std::lock_guard<std::mutex> lock(hitMutex);
		pendingHits.push_back(std::move(down));
	}

	GlobalParticleSystem::SpawnParticleAt("hit_flesh", Point, MathHelper::FindLookAtRotation(vec3(0), Direction), vec3(Damage / 20.0f));
}

void NpcBase::BodyOnDamage(float Damage, Entity* DamageCauser, Entity* Weapon)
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
	}



}

bool NpcBase::isStunned()
{
	return returningFromRagdoll || stunnedRagdoll;
}

void NpcBase::StartStunnedRagdoll()
{

	if (dead)return;

	// A fall stops everything under way, whatever threw it down.
	if (reaction)
		reaction->EnterFallen();
	body.Melee().Cancel(*this);

	if (stunnedRagdoll == false)
	{
		mesh->RagdollPoseFollowStrength = 0.0f;   // limp: joint motors holding the pose made it fall stiff and springy
		mesh->StartRagdoll();
		if (reaction && !unconscious)
			reaction->Brace();
		stunnedRagdoll = true;
		pelvisBlendTimer = 0;
	}
	else if (reaction && unconscious)
		reaction->GoLimp();

	getFromRagdollAnimation->SetAnimationPaused(true);

	stunnedRagdollDelay.AddDelay(2);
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

	ragdollPelvisWorldPos = pelvisPos;
	pelvisBlendTimer = 0.0f;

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
			if (reaction)
				reaction->OnStoodUp();
		}
		return;
	}


	auto meshPose = mesh->GetAnimationPose();

	getFromRagdollAnimation->Update(reaction ? reaction->GetUpPace() : 1.0f);   // it waits for a body that falls behind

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
	if (reaction)
		reaction->GetUpWith(newPose, getFromRagdollAnimation->GetAnimationDuration() - getFromRagdollAnimation->GetAnimationTime(), Time::DeltaTimeF);

	mesh->PasteAnimationPose(newPose);


}



void NpcBase::BodyDestroy()
{
	StopTask();

	Entity::Destroy();

	mesh->ClearHitboxes();

	VoiceSoundPlayer->Destroy();
	AiPerceptionSystem::RemoveTarget(observationTarget);
	AiPerceptionSystem::RemoveObserver(observer);

}


void NpcBase::Update()
{
	Entity::Update();

	UpdateTask();
}

void NpcBase::AsyncUpdate()
{
	ZoneScopedN("NpcBase::AsyncUpdate");
	NpcPerf::Scope asyncCost(NpcPerf::Layer::Async);

	TickTheController();

	if (dead == false)
	{
		ZoneScopedN("UpdateBrain");
		UpdateBrain();
	}

	if (dead)
	{
		UpdateWhileDead();
		return;
	}

	PutTheVoiceOnTheHead();

	if (isStunned() || mesh->InRagdoll)
		StunInPlace();
	else
		MoveThisFrame();

	{
		ZoneScopedN("UpdateAnimations");
		NpcPerf::Scope cost(NpcPerf::Layer::Animation);
		UpdateAnimations();
	}

	PlaceTheMesh();

	{
		ZoneScopedN("UpdateBodyReaction");
		UpdateBodyReaction();
	}

	{
		ZoneScopedN("UpdateReturnFromRagdoll");
		UpdateReturnFromRagdoll();
	}

	RefreshHitboxes();

	{
		ZoneScopedN("UpdateWeaponMesh");
		UpdateWeaponMesh();
	}

	TickTheHitboxDelay();
}

// The body's own motion, before the brain has anything to say: the controller walks it along, and the path follower is left to
// finish whatever it was still doing.
void NpcBase::TickTheController()
{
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
}

// What a corpse still does: its animations and its hitboxes go on, and the weapon is out of sight.
void NpcBase::UpdateWhileDead()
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
}

// The voice is heard from the head, and moves with the body.
void NpcBase::PutTheVoiceOnTheHead()
{
	auto headHitbox = mesh->FindHitboxByName("neck_01");

	if (headHitbox)
	{
		VoiceSoundPlayer->Position = FromPhysics(headHitbox->GetPosition());
	}

	VoiceSoundPlayer->Velocity = controller->GetVelocity();
}

// Stunned or in a ragdoll: it is worked back on its feet and holds still, whatever the sideways velocity was.
void NpcBase::StunInPlace()
{
	ZoneScopedN("Stunned/Ragdoll");

	{
		ZoneScopedN("UpdateStunnedReturn");
		UpdateStunnedReturn();
	}

	controller->SetVelocity(vec3(0, controller->GetVelocity().y, 0));
	keepsOwnVelocity = false;
}

// The frame's movement: along the path or the steer direction, or easing to a stop, and then the one facing rule and the velocity.
void NpcBase::MoveThisFrame()
{
	ZoneScopedN("Movement Update");

	desiredDirection = vec3(0);

	// The flat way it goes this frame (zero when it stands): the body's facing rule reads it.
	vec3 moveDirection = vec3();

	const bool steering = glm::length(steerDirection) > 0.01f;

	if (steering == false && (pathFollow.reachedTarget == false || pathFollow.CalculatedPath == false))
	{
		ZoneScopedN("PathFollow Request");

		pathFollow.UpdateStartAndTarget(Position, desiredTargetLocation);
		pathFollow.TryPerform();
	}

	if (steering || (pathFollow.reachedTarget == false && pathFollow.CalculatedPath))
		FollowThePath(steering, moveDirection);
	else
		SlowToAStop();

	FaceTheWayItGoes(moveDirection);
	ApplyVelocity();
}

// Along the path, or straight along the steer direction: the doors on the way are opened, and the velocity is turned toward the way
// it goes. `moveDirection` is what the facing rule reads.
void NpcBase::FollowThePath(bool steering, vec3& moveDirection)
{
	ZoneScopedN("PathFollow Move");

	{
		ZoneScopedN("UpdateDoorUpdate");
		UpdateDoorUpdate();
	}

	vec3 dir = steering ? steerDirection : MathHelper::XZ(pathFollow.CalculatedTargetLocation - Position);

	if (length(dir) > 0.001f)
	{
		vec3 newMove = normalize(dir) * speed;

		vec3 curMove = OwnVelocity();

		desiredDirection = MathHelper::Interp(
			curMove,
			newMove,

			Time::DeltaTimeF,
			5.0f
		);

		moveDirection = length(desiredDirection) > 0.5f ? normalize(desiredDirection) : normalize(dir);
	}
}

// Nothing to walk to: the velocity is eased to a stop.
void NpcBase::SlowToAStop()
{
	ZoneScopedN("Idle Movement");

	vec3 curMove = OwnVelocity();

	desiredDirection = MathHelper::Interp(
		curMove,
		vec3(0),
		Time::DeltaTimeF,
		8.0f
	);
}

// The body's one facing rule and its one turn rate (NPC_AI_DESIGN.md 9.2): the path and the task points both end up here.
void NpcBase::FaceTheWayItGoes(const vec3& moveDirection)
{
	ZoneScopedN("Facing");

	movingDirection = ComputeFacing(moveDirection, Time::DeltaTimeF);
}

// The velocity the body goes with this frame: the way it was turned toward, and the fall it is already in.
void NpcBase::ApplyVelocity()
{
	ZoneScopedN("Apply Velocity");

	float gravity = controller->GetVelocity().y;

	vec3 move = desiredDirection;

	// A simulated body carries the capsule along, its own walk is part of that. Its own velocity is remembered apart, so that the
	// next frame eases that one and not the body's.
	keepsOwnVelocity = reaction && reaction->MovesOwner();
	if (keepsOwnVelocity)
	{
		ownVelocity = desiredDirection;
		move = reaction->BodyVelocity();
	}

	move.y = gravity;

	controller->SetVelocity(move);
}

// The flat velocity the NPC itself goes with, without what a stumble adds.
vec3 NpcBase::OwnVelocity() const
{
	return keepsOwnVelocity ? ownVelocity : MathHelper::XZ(controller->GetVelocity());
}

// Where the mesh is drawn: over the body's feet, turned the way it faces.
void NpcBase::PlaceTheMesh()
{
	ZoneScopedN("Mesh Transform Update");

	mesh->Position = Position - vec3(0, controller->height / 2.0f, 0);

	mesh->Rotation = vec3(
		0,
		MathHelper::FindLookAtRotation(vec3(), movingDirection).y,
		0
	);
}

// The hitboxes are refreshed when the mesh was rendered or the NPC is in a fight, and otherwise only once in a while.
void NpcBase::RefreshHitboxes()
{
	ZoneScopedN("UpdateHitboxes");
	NpcPerf::Scope cost(NpcPerf::Layer::Hitboxes);

	if (mesh->WasRended || InFight() || (reaction && reaction->IsActive()))
	{
		mesh->UpdateHitboxes();
	}
	else if (tickIntervalDelay.Wait() == false)
	{
		mesh->UpdateHitboxes();
	}
}

// The wait between two refreshes of the hitboxes: a random one while the game is simulating ticks, and one that grows with the
// distance from the camera otherwise.
void NpcBase::TickTheHitboxDelay()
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


void NpcBase::UpdateWeaponMesh()
{

	weaponMesh->Visible = false;

	if (animator->weapon_holds == false && animator->weapon_ready == false && animator->weapon_aims == false) return;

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
void NpcBase::BodyLateUpdate()
{
	ApplyStance();
	ApplyPendingMeleeHits();

	UpdateObservationTarget();
}

void NpcBase::UpdateDoorUpdate()
{

	if (observer->id % 3 != (EngineMain::MainInstance->frame + 1) % 3) return;


	// A steering NPC has no path: the way ahead is a straight line along where it goes.
	if (glm::length(steerDirection) > 0.01f)
		OpenDoorsAlong({ Position, Position + glm::normalize(steerDirection) * 3.0f });
	else
		OpenDoorsAlong(MathHelper::GetPathWithLength(Position, pathFollow.CurrentPath, 3.0f));
}

// The doors on the first metres of a path are opened for the NPC.
void NpcBase::OpenDoorsAlong(const std::vector<vec3>& trimmedPath)
{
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
			auto door = dynamic_cast<Door*>(hitResult.entity);
			if (door)
			{

				if (door->IsOpen == false)
				{
					door->OpenFromPosition(Position);
				}

			}
		}

		prevPoint = point;

	}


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

vec3 NpcBase::AimPointAt(Entity& target, float bulletSpeed) const
{
	// Another NPC is aimed at where it publishes its chest (the chest hitbox as it is posed, which follows a crouch), not at the capsule's centre.
	vec3 predictedTargetPosition = target.Position;
	if (NpcBase* npcRef = dynamic_cast<NpcBase*>(&target))
		predictedTargetPosition = npcRef->observationTarget->SightPoint();

	if (Player* playerRef = dynamic_cast<Player*>(&target))
	{
		predictedTargetPosition = playerRef->controller.GetSmoothPosition() - (vec3(0, 1.0f, 0) * playerRef->controller.height * 0.5f) + vec3(0, 1.0f, 0) * playerRef->controller.GetCameraHeight() - vec3(0, 0.6f, 0);

		predictedTargetPosition += playerRef->controller.GetVelocity() * distance(Position, target.Position) / bulletSpeed;
	}
	else if (target.LeadBody)
	{
		predictedTargetPosition += FromPhysics(target.LeadBody->GetLinearVelocity()) * distance(Position, target.Position) / bulletSpeed;
	}

	return predictedTargetPosition;
}

void NpcBase::FireShot(const vec3& aimPoint, float damage, float speed)
{
	animator->weapon_pendingAttack = true;

	vec3 aim = aimPoint - Position;
	if (reaction)
		aim = reaction->AimDisturbance() * aim;   // a hit on the gun arm throws the shot off
	vec3 bulletRotation = MathHelper::FindLookAtRotation(vec3(), aim);

	Bullet* bullet = (Bullet*)Spawn("bullet");
	bullet->LoadAssets();
	bullet->Position = weaponMesh->Position;
	bullet->Rotation = bulletRotation;
	bullet->Speed = speed;
	bullet->OwnerTag = fractionTag;
	bullet->Damage = damage;
	bullet->owner = this;
	bullet->OwnerId = Id;
	bullet->Start();
}

void NpcBase::QueueMeleeHit(const std::string& targetId, float damage, vec3 point, vec3 direction, const std::string& bone, vec3 knockback)
{
	PendingMeleeHit hit;
	hit.targetId = targetId;
	hit.damage = damage;
	hit.point = point;
	hit.direction = direction;
	hit.bone = bone;
	hit.knockback = knockback;
	pendingMeleeHits.push_back(std::move(hit));
}

void NpcBase::ApplyPendingMeleeHits()
{
	for (const PendingMeleeHit& hit : pendingMeleeHits)
	{
		Entity* target = Level::Current->FindEntityWithId(hit.targetId);
		if (!target) continue;

		target->OnPointDamage(hit.damage, hit.point, hit.direction, hit.bone, this, this);

		if (target == Player::Instance && glm::length(hit.knockback) > 0.0f)
			Player::Instance->controller.SetVelocity(hit.knockback);
	}

	pendingMeleeHits.clear();
}

// Stance changes rebuild the physics body, so they are applied here on the main thread rather than from the brain's worker thread.
void NpcBase::ApplyStance()
{
	if (dead || !controller) return;
	if (isStunned() || mesh->InRagdoll) return;

	// The controller keeps a player's camera where it was when the shape changes in the air, which puts the feet of a body that stands up in the
	// frame after it crouched (not grounded yet) through the floor: an NPC changes stance on the ground only.
	if (controller->onGround == false) return;

	bool crouch = crouchRequested;
#ifndef DISTRIBUTION
	crouch = crouch || crouchForTests;
#endif

	if (crouch)
		controller->Crouch();
	else
		controller->UnCrouch();
}

void NpcBase::UpdateAnimations(bool forceFullUpdate)
{

	//if (dead) return;


	UpdateWeaponPosture();

	if (EngineMain::MainInstance->SimulatingGameTicks)
		mesh->WasRended = false;

	// A body that reacts is posed every frame, seen or not. Not once it is down: a ragdoll is driven as before.
	forceFullUpdate = forceFullUpdate
		|| (reaction && !dead && reaction->IsActive() && reaction->State() != BodyReactionState::Fallen);

	if (mesh->WasRended || forceFullUpdate)
	{
		animator->UpdatePose = mesh->WasRended && mesh->InRagdoll == false || forceFullUpdate;

		if (controller != nullptr)
		{
			// The animation shows its own walk: what a stumble does to the body is not for the clips to follow.
			const vec3 velocity = keepsOwnVelocity ? ownVelocity * reaction->WalkShare() : controller->GetVelocity();
			const vec3 flatVelocity = MathHelper::XZ(velocity);

			animator->movementSpeed = length(velocity);
			animator->moveForward = glm::dot(flatVelocity, MathHelper::GetForwardVector(mesh->Rotation));
			animator->moveRight = glm::dot(flatVelocity, MathHelper::GetRightVector(mesh->Rotation));
			animator->crouched = controller->isCrouched;
		}

		animator->Update();

		auto pose = animator->GetResultPose();

		if (reaction && !dead)
		{
			animatedPose = pose;          // pasted by UpdateBodyReaction
			animatedPoseFresh = true;
		}
		else
			mesh->PasteAnimationPoseWithCloth(pose, Time::DeltaTime);
	}

	// Nothing here reacts to the clips' events (blows run on their own timeline): emptied so they don't pile up.
	animator->PullAnimationEvents();
	//if (forceFullUpdate == false)
		//animator->UsePrecomputedFrames = true;

}

void NpcBase::CreateReaction()
{
	reaction.reset();
	if (UsesBodyReaction() == false) return;

	reactionTuning = ReactionTuning();
	reaction = std::make_unique<ReactiveBody>(this, mesh, controller, ReactionRig(), reactionTuning);
	reaction->LoadAssets();
	animatedPose = mesh->GetAnimationPose();
}

// The reaction on top of the animator's pose: the one place that pastes the pose of a reacting NPC. A fall it asks for is
// carried out here.
void NpcBase::UpdateBodyReaction()
{
	if (!reaction) return;

	reaction->SetCrouched(controller->isCrouched);
	reaction->SetWalk(MathHelper::XZ(desiredDirection));
	reaction->SetGun(weaponMesh->Visible, animator->weapon_aims);

	if (reaction->Update(animatedPose, Time::DeltaTimeF, reactionPose))
		mesh->PasteAnimationPoseWithCloth(reactionPose, Time::DeltaTime);
	else if (animatedPoseFresh)
		mesh->PasteAnimationPoseWithCloth(animatedPose, Time::DeltaTime);

	animatedPoseFresh = false;

	for (const BodyReactionEvent& event : reaction->TakeEvents())
	{
		if (event.type != BodyReactionEventType::FallRequested) continue;

		StartStunnedRagdoll();
		reaction->ApplyFallKick(event.fall);
		OnBalanceLost(event.fall);
	}
}

void NpcBase::BodyLoadAssets()
{

	SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/SFX.bank");
	SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/VO.bank");

	StealthGore::LoadAssets();
	Gore::PreloadProfile(modelPath);

	mesh->LoadFromFile(modelPath);
	mesh->DepthPrePath = false;
	mesh->Masked = true;
	//mesh->Transparent = true;

	//mesh->LoadMetaFromFile("GameData/models/npc/base.glb.skmm");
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

	animator->LoadAssetsIfNeeded();

	// Entities NPCs spawn at run time: create them now so their assets are read during the level load.
	PreloadEntityType("bullet");
	PreloadEntityType("combat_coordinator");

	//mesh->ColorTexture = AssetRegistry::GetTextureFromFile("GameData/cat.png");



}

void NpcBase::BodySerialize(json& target)
{
	pathFollow.WaitToFinish();

	Entity::Serialize(target);

	animationStateSaveData = mesh->GetAnimationState();

	getFromRagdollAnimationSaveState = getFromRagdollAnimation->GetAnimationState();

	Rotation = mesh->Rotation;

	SERIALIZE_FIELD(target, Rotation);
	SERIALIZE_FIELD(target, desiredDirection);
	SERIALIZE_FIELD(target, movingDirection);
	SERIALIZE_FIELD(target, speed);
	SERIALIZE_FIELD(target, dead);
	SERIALIZE_FIELD(target, animationStateSaveData);
	SERIALIZE_FIELD(target, getFromRagdollAnimationSaveState);
	SERIALIZE_FIELD(target, ragdollPose);

	StealthGore::Serialize(this, target);

	SERIALIZE_FIELD(target, ragdollPelvisWorldPos);
	SERIALIZE_FIELD(target, pelvisBlendTimer);
	SERIALIZE_FIELD(target, ragdollPelvisModel);

	SERIALIZE_FIELD(target, pathFollow.acceptanceRadius);
	SERIALIZE_FIELD(target, pathFollow.CalculatedTargetLocation);
	SERIALIZE_FIELD(target, pathFollow.FoundTarget);
	SERIALIZE_FIELD(target, pathFollow.reachedTarget);
	SERIALIZE_FIELD(target, pathFollow.CalculatedPath);
	SERIALIZE_FIELD(target, pathFollow.CurrentPath);

	SERIALIZE_FIELD(target, taskState);

	SERIALIZE_FIELD(target, stunnedRagdoll);
	SERIALIZE_FIELD(target, stunnedRagdollDelay);
	SERIALIZE_FIELD(target, returningFromRagdoll);

	SERIALIZE_FIELD(target, DoingTask);
	SERIALIZE_FIELD(target, DesiredTask);

	std::string taskPointId = taskPoint.entityId;
	SERIALIZE_FIELD(target, taskPointId);

	SERIALIZE_FIELD(target, scheduledTask);

	SERIALIZE_FIELD(target, SimulationId);

	AnimationState taskAnimationState;

	taskAnimationState = animator->taskAnimation->GetAnimationState();

	SERIALIZE_FIELD(target, taskAnimationState);

	std::string currentMap = Level::Current->mapName;

	SERIALIZE_FIELD(target, currentMap);
}

// A save made by the earlier NPC classes loads too: the fields it shares are read, the ones it had for the old brain are ignored.
void NpcBase::BodyDeserialize(json& source)
{
	Entity::Deserialize(source);

	DESERIALIZE_FIELD(source, Rotation);
	DESERIALIZE_FIELD(source, desiredDirection);
	DESERIALIZE_FIELD(source, movingDirection);
	DESERIALIZE_FIELD(source, speed);
	DESERIALIZE_FIELD(source, dead);
	DESERIALIZE_FIELD(source, animationStateSaveData);
	DESERIALIZE_FIELD(source, getFromRagdollAnimationSaveState);
	DESERIALIZE_FIELD(source, ragdollPose);

	StealthGore::Deserialize(this, source);

	DESERIALIZE_FIELD(source, ragdollPelvisWorldPos);
	DESERIALIZE_FIELD(source, pelvisBlendTimer);
	DESERIALIZE_FIELD(source, ragdollPelvisModel);

	DESERIALIZE_FIELD(source, pathFollow.acceptanceRadius);
	DESERIALIZE_FIELD(source, pathFollow.CalculatedTargetLocation);
	DESERIALIZE_FIELD(source, pathFollow.FoundTarget);
	DESERIALIZE_FIELD(source, pathFollow.reachedTarget);
	DESERIALIZE_FIELD(source, pathFollow.CalculatedPath);
	DESERIALIZE_FIELD(source, pathFollow.CurrentPath);

	// The point the NPC held before the load is let go; the saved one is taken below, once the rest of the state is read.
	StopTask();

	DESERIALIZE_FIELD(source, taskState);

	DESERIALIZE_FIELD(source, scheduledTask);

	if (HasTag("npc") == false)
		Tags.push_back("npc");

	if (HasTag(fractionTag) == false)
		Tags.push_back(fractionTag);

	// A dead NPC loaded in place has no controller any more.
	if (controller)
		controller->SetPosition(Position);

	if (dead && controller)
	{
		delete controller;
		controller = nullptr;
	}

	mesh->Rotation = Rotation;

	if (source.contains("animationStateSaveData"))
	{
		mesh->SetAnimationState(animationStateSaveData);
		if (getFromRagdollAnimation)
			getFromRagdollAnimation->SetAnimationState(getFromRagdollAnimationSaveState);
	}

	DESERIALIZE_FIELD(source, stunnedRagdoll);
	DESERIALIZE_FIELD(source, stunnedRagdollDelay);
	DESERIALIZE_FIELD(source, returningFromRagdoll);

	AnimationState taskAnimationState;
	DESERIALIZE_FIELD(source, taskAnimationState);

	if (animator->taskAnimation)
		animator->taskAnimation->SetAnimationState(taskAnimationState);

	DESERIALIZE_FIELD(source, DoingTask);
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
		animator->taskAnimation->StopAnimation();
		return;
	}

	// The point is the NPC's again as it was: the point itself saves nothing. A save of the earlier NPC classes has no id: the name finds it.
	// A dead NPC holds nothing.
	std::string taskPointId;
	DESERIALIZE_FIELD(source, taskPointId);

	TaskPoint* point = nullptr;

	if (dead == false)
	{
		if (taskPointId.empty() == false)
			point = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithId(taskPointId));
		else if (taskState.TaskName.empty() == false)
			point = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithName(taskState.TaskName));
	}

	if (point == nullptr)
	{
		taskState = TaskState();
		return;
	}

	taskPoint = EntityHandle::FromEntity(point);
	point->NpcRestored(this);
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
	//desiredDirection = vec3(0);

}

void NpcBase::MoveTo(const vec3& target, float acceptanceRadius)
{
	desiredTargetLocation = target;
	pathFollow.acceptanceRadius = acceptanceRadius;

}
// The routine skill's walk to the task point's target is over. The point is told on the main thread (UpdateTask).
void NpcBase::Task_TargetReached()
{
	if (taskState.HasToMoveToTarget)
		taskArrived = true;
}

TaskState& NpcBase::GetTaskStateRef()
{
	return taskState;
}

TaskPoint* NpcBase::CurrentTaskPoint()
{
	return dynamic_cast<TaskPoint*>(taskPoint.Resolve());
}

// Takes the task point `taskName`: the one it held is let go, the new one has the NPC enter (or wait for its turn).
void NpcBase::StartTask(const std::string& taskName)
{
	DesiredTask = taskName;

	StopTask();

	if (taskName.empty()) return;

	TaskPoint* point = dynamic_cast<TaskPoint*>(Level::Current->FindEntityWithName(taskName));

	if (point == nullptr)
	{
		Logger::Warning("%s: task point '%s' does not exist", Name.c_str(), taskName.c_str());
		DesiredTask = "";
		return;
	}

	taskPoint = EntityHandle::FromEntity(point);
	point->NpcEntered(this);
}

// Lets the task point go: it is free for others, the animation and the lock are off. DesiredTask stays (the NPC takes it up again).
void NpcBase::StopTask()
{
	if (TaskPoint* point = CurrentTaskPoint())
		point->NpcExited(this);

	if (taskState.TaskName.empty() == false)
		animator->StopTaskAnimation();

	taskState = TaskState();
	taskPoint.Clear();
	taskWrapUp = false;
	taskArrived = false;
}

// The bridge to the task point (main thread): the point does what the NPC's brain asks through DoingTask (the routine skill has the body)
// and taskWrapUp (another skill wants it: the task finishes what it must, then the brain takes it), see NPC_AI_DESIGN.md 25.12.
void NpcBase::UpdateTask()
{
	// Off duty (dead, out cold, possessed, mesmerized): the point is free for others at once. The NPC takes its task up again when it is back.
	if (CanAct() == false)
	{
		StopTask();
		return;
	}

	TaskPoint* point = CurrentTaskPoint();

	if (point == nullptr)
	{
		if (DesiredTask.empty() == false)
			StartTask(DesiredTask);
		return;
	}

	// A push that has it balancing takes it off a point that holds it in place, so that it can step; it takes the task up
	// again once it has its balance.
	const bool pushedOff = reaction && (reaction->IsBalancing() || reaction->Limps())
		&& (taskState.HasToLockPosition || taskState.TaskStage.empty());

	const bool doing = DoingTask && isStunned() == false && pushedOff == false;

	if (doing == false)
	{
		// The body is taken: the animation and the lock are off. The point stays the NPC's, which comes back to it.
		if (taskState.TaskStage.empty() == false)
			point->NpcInterrupted(this);
	}
	else
	{
		if (controller != nullptr && taskState.HasToLockPosition)
		{
			controller->SetPosition(taskState.LockPosition);
			Position = taskState.LockPosition;
		}

		if (taskArrived)
		{
			taskArrived = false;

			if (taskState.HasToMoveToTarget)
			{
				taskState.HasToMoveToTarget = false;
				point->TargetReached(this);
			}
		}

		if (taskState.TaskStage.empty())
		{
			// Not being done (interrupted, or the NPC is back from a stun): start over at the point, unless the brain is giving the body up.
			if (taskWrapUp == false)
				point->NpcEntered(this);
		}
		else
		{
			if (taskWrapUp || taskState.TaskName != DesiredTask)
				point->NpcTryInterrupt(this);

			point->NpcUpdate(this);
		}
	}

	// A task that hands over to the next one (a patrol point) changes the desired task itself.
	if (DesiredTask.empty() == false && taskState.DoingJob == false && taskState.TaskName != DesiredTask)
		StartTask(DesiredTask);
}

void NpcBase::PlayActionAnimation(const std::string& name, bool loop,
	float blendIn, float blendOut)
{
	if (animator)
		animator->PlayActionAnimation(name, loop, blendIn, blendOut);
}

void NpcBase::StopActionAnimation()
{
	if (animator)
		animator->StopActionAnimation();
}

bool NpcBase::IsPlayingActionAnimation() const
{
	return animator && animator->IsPlayingActionAnimation();
}

const AnimationData* NpcBase::ActionClipData() const
{
	return animator && animator->actionAnimation ? animator->actionAnimation->currentAnimationData : nullptr;
}

float NpcBase::GetActionAnimationRemainingTime() const
{
	return animator ? animator->GetActionAnimationRemainingTime() : 0.0f;
}
