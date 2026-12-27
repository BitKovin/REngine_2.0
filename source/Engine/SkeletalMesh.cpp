#include "SkeletalMesh.hpp"
#include <shared_mutex>
#include <algorithm>
#include "Level.hpp"
#include "EngineMain.h"
#include "Logger.hpp"
#include "Cloth/BoneCloth.h"

namespace
{
	// The meshes that have hitbox bodies.
	std::mutex jointDampingMutex;
	std::vector<SkeletalMesh*> meshesWithHitboxes;
}

SkeletalMesh::SkeletalMesh(Entity* owner) : StaticMesh(owner)
{
	CastDetailShadows = true;
	skelMeshes++;
}

SkeletalMesh::~SkeletalMesh()
{
	ClearHitboxes();
	skelMeshes--;
}

// Called once, from RewireForCurrentModel(), whenever model->loadState.generation
// has changed since we last looked - see StaticMesh::PreFinalize(). Fires
// once for the Logic tier landing (bones/animations - meshes still empty)
// and again for the Visual tier (meshes now populated), same generation
// counter driving both, so it only guards against redoing work, not against
// running at all.
void SkeletalMesh::OnAssetsReloaded()
{
	// Bones/animations become available once model reaches (at least) the
	// Logic tier. Only (re)build the animator against them when the
	// skeleton actually changed - otherwise this fires again when the
	// Visual tier lands afterwards and would reset any animation already
	// playing, for no reason (geometry arriving doesn't change the bones).
	//
	// Key off the model's own bone count, NOT boneTransforms.size().
	// After the first Update/PlayAnimation boneTransforms is overwritten
	// with the full MAX_SKINNED_BONES palette, so a size comparison would
	// spuriously fire on the Visual-tier generation bump and destroy the
	// running animation.
	const size_t skeletonBones = model->boneInfoMap.size();
	if (m_lastSkeletonBoneCount != skeletonBones)
	{
		m_lastSkeletonBoneCount = skeletonBones;
		boneTransforms.assign(skeletonBones, glm::identity<mat4>());
		animator = roj::Animator(model);
	}

	// RebuildDrawCommands() (called just before this, from RewireForCurrentModel())
	// recreates drawCommands from scratch every time, wiping any BoneMatrices
	// pointer that was set before - re-point them here. Naturally a no-op
	// while the Visual tier hasn't landed yet (GetSubMeshCount() == 0).
	for (size_t i = 0; i < GetSubMeshCount(); i++)
	{
		static_cast<SkeletalMeshDrawCommand&>(GetDrawCommandAt(i)).BoneMatrices = GetRenderPalette();
	}
}

int SkeletalMesh::GetSkinIndex(const hashed_string& bone) const
{
	if (model == nullptr) return -1;
	auto it = model->boneInfoMap.find(bone);
	return it != model->boneInfoMap.end() ? it->second.id : -1;
}

uint16_t SkeletalMesh::GetSkeletonIndex(const hashed_string& bone) const
{
	if (model == nullptr) return INVALID_BONE_IDX;
	return model->skeleton.findBone(bone);
}



// Zero-copy read access. Rebuilds lastPose only when dirty (one unavoidable
// deep copy of the animator's bone map into lastPose, since lastPose has to
// be an independent, frozen snapshot the animator can't invalidate next
// frame). Callers that only need to read the pose - not own an independent
// copy - should call this instead of GetAnimationPose() to skip the extra
// copy of returning an AnimationPose by value.
const AnimationPose& SkeletalMesh::GetAnimationPoseRef()
{
	static const AnimationPose s_emptyPose;
	if (model == nullptr) return s_emptyPose;

	if (dirtyPose)
	{
		std::lock_guard<std::recursive_mutex> lock(animationsMutex);
		lastPose.boneTreeRoot = &model->defaultRoot;
		lastPose.boneTransforms = animator.GetBonePoseArray();
		dirtyPose = false;
	}

	return lastPose;
}

AnimationPose SkeletalMesh::GetAnimationPose()
{
	if (model == nullptr) return AnimationPose();

	// One copy here, paid only by callers that actually need to own a
	// snapshot (e.g. to survive across later mutating calls).
	return GetAnimationPoseRef();
}

void SkeletalMesh::PasteAnimationPoseWithCloth(const AnimationPose& pose, float deltaTime)
{
	if (model == nullptr)
		return;

	RefreshCloth();
	if (cloths.empty())
	{
		PasteAnimationPose(pose);
		return;
	}

	// clothPose keeps its storage: no allocation once it has the pose's bones (plus the strip bones the cloth writes
	// when the pose lacks them). A pose with another bone set starts it over.
	if (clothPoseSourceSize != pose.boneTransforms.size())
	{
		clothPose.boneTransforms = pose.boneTransforms;
		clothPoseSourceSize = pose.boneTransforms.size();
	}
	else
	{
		for (const auto& [bone, transform] : pose.boneTransforms)
			clothPose.boneTransforms.insert_or_assign(bone, transform);
	}
	clothPose.boneTreeRoot = pose.boneTreeRoot;

	const mat4 world = GetWorldMatrix();
	for (auto& cloth : cloths)
		cloth->Step(clothPose, world, deltaTime);

	PasteAnimationPose(clothPose);
}

void SkeletalMesh::ResetCloth()
{
	for (auto& cloth : cloths)
		cloth->Reset();
}

void SkeletalMesh::ReloadClothData()
{
	ClearMetaDataCache();
	invalid_meta_files.clear();
	clothReloadGeneration.fetch_add(1, std::memory_order_release);
}

void SkeletalMesh::RefreshCloth()
{
	// cloth_reload: this mesh reads its own .skmm, touching no shared cache - meshes paste on worker threads.
	bool settingsChanged = false;
	const uint64_t reload = clothReloadGeneration.load(std::memory_order_acquire);
	if (clothReloadSeen != reload)
	{
		clothReloadSeen = reload;
		const string file = AssetRegistry::ReadFileToString(filePath + ".skmm");
		if (file.size() >= 3)
		{
			try
			{
				metaData.cloth = json::parse(file).get<SkeletalMeshMetaData>().cloth;
			}
			catch (const std::exception& e)
			{
				Logger::Warning("%s.skmm: %s", filePath.c_str(), e.what());
			}
		}
		settingsChanged = true;
	}

	const uint64_t generation = model->loadState.generation.load(std::memory_order_acquire);
	if (!settingsChanged && clothModel == model && clothModelGeneration == generation)
		return;

	// The strips need the geometry (it picks them and fits the colliders): until it is in, clothModel stays unset and
	// this runs again next frame.
	cloths.clear();
	clothModel = nullptr;
	const bool hasGeometry = std::any_of(model->meshes.begin(), model->meshes.end(),
		[](const roj::SkinnedMesh& mesh) { return !mesh.vertices.empty(); });
	if (!hasGeometry)
		return;

	clothModel = model;
	clothModelGeneration = generation;
	for (const BoneClothData& data : metaData.cloth)
	{
		auto cloth = std::make_unique<BoneCloth>();
		if (cloth->Build(data, *model))
			cloths.push_back(std::move(cloth));
	}
}

void SkeletalMesh::ApplyWorldSpaceBoneTransforms(std::unordered_map<hashed_string, mat4>& pose)
{
	std::lock_guard<std::recursive_mutex> lock(animationsMutex);
	mat4 invWorld = inverse(GetWorldMatrix()); // hoisted - was being inverted once per bone

	for (auto& bonePose : pose)
	{
		bonePose.second = invWorld * bonePose.second; // was pose[bonePose.first], a redundant second hash lookup per bone
	}

	animator.ApplyLocalSpacePoseArray(GetAnimationPoseRef().boneTransforms, pose);
	boneTransforms = animator.getBoneMatrices();

	dirtyPose = true;

}

void SkeletalMesh::PlayAnimation(std::string name, bool Loop, float interpIn)
{
	if (model == nullptr) return;

	std::lock_guard<std::recursive_mutex> lock(animationsMutex);

	SetLooped(Loop);
	animator.set(name);
	PlayAnimation(interpIn);
	animator.totalRootMotionPosition = vec3();
	animator.totalRootMotionRotation = vec3();
	animator.oldRootBoneTransform = MathHelper::Transform();
	rootMotionBasisQuat = quat();
	currentAnimationData = GetAnimationDataFromName(name);
	oldAnimationEventTime = -1;
	Update(0.0001f);

	positionOffset = vec3();
	rotationOffset = vec3();

	// Sync AFTER Update — absorbs the first-frame root bone starting offset
	// into oldRootMotionPos so PullRootMotion() doesn't emit it as phantom delta
	oldRootMotionPos = animator.totalRootMotionPosition;
	oldRootMotionRot = animator.totalRootMotionRotation;

	boneTransforms = animator.getBoneMatrices();
}

void SkeletalMesh::StopAnimation()
{
	SetLooped(false);
	animator.set("");
	animator.m_playing = false;
	currentAnimationData = nullptr;
}

std::string SkeletalMesh::GetAnimationName()
{

	if (currentAnimationData == nullptr) return "";

	return currentAnimationData->animationName;

}

void SkeletalMesh::SetAnimationPaused(bool value)
{

	animator.m_playing = !value;

}

bool SkeletalMesh::GetAnimationPaused()
{
	return !animator.m_playing;
}

bool SkeletalMesh::IsCameraVisible()
{
	if (InRagdoll == false)
	{
		return StaticMesh::IsCameraVisible();
	}

	mat4 world = GetWorldMatrix();

	vector<vec3> bonePositions;
	bonePositions.reserve(hitboxBodies.size());

	for (auto hitboxBody : hitboxBodies)
	{
		if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(Physics::GetBodyData(hitboxBody)->hitboxName)) continue;
		bonePositions.push_back(FromPhysics(hitboxBody->GetPosition()));
	}

	auto box = BoundingBox::FromPoints(bonePositions);

	box.Max += vec3(1);
	box.Min -= vec3(1);

	if (Level::Current->BspData.m_numOfVerts)
	{
		int cameraC = Level::Current->BspData.FindClusterAtPosition(Camera::finalizedPosition);

		vec3 min = box.Min;
		vec3 max = box.Max;

		vec3 points[8] =
		{
			{min.x, min.y, min.z},
			{max.x, min.y, min.z},
			{min.x, max.y, min.z},
			{max.x, max.y, min.z},

			{min.x, min.y, max.z},
			{max.x, min.y, max.z},
			{min.x, max.y, max.z},
			{max.x, max.y, max.z}
		};

		bool visible = false;

		for (int i = 0; i < 8; i++)
		{
			int targetC = Level::Current->BspData.FindClusterAtPosition(points[i]);

			if (Level::Current->BspData.IsClusterVisible(cameraC, targetC))
			{
				visible = true;
				break;
			}
		}

		if (!visible)
			return false;
	}

	return IsInFrustrum(Camera::frustum) && isVisible();
}

BoundingBox SkeletalMesh::GetBoundingBox()
{

	if (model == nullptr) return BoundingBox();

	mat4 world = GetWorldMatrix();


	if (InRagdoll == false)
	{
		return model->ComputeAnimatedBounds(world, boneTransforms);
	}


	vector<vec3> bonePositions;
	bonePositions.reserve(hitboxBodies.size());

	for (auto hitboxBody : hitboxBodies)
	{
		if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(Physics::GetBodyData(hitboxBody)->hitboxName)) continue;

		bonePositions.push_back(FromPhysics(hitboxBody->GetPosition()));

	}

	auto box = BoundingBox::FromPoints(bonePositions);

	box.Min -= vec3(1);
	box.Max += vec3(1);


	return box;
}

bool SkeletalMesh::IsInFrustrum(Frustum frustrum)
{

	if (InRagdoll == false)
	{
		return StaticMesh::IsInFrustrum(frustrum);
	}

	mat4 world = GetWorldMatrix();

	vector<vec3> bonePositions;
	bonePositions.reserve(hitboxBodies.size());
	
	for (auto hitboxBody : hitboxBodies)
	{
		if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(Physics::GetBodyData(hitboxBody)->hitboxName)) continue;

		bonePositions.push_back(FromPhysics(hitboxBody->GetPosition()));

	}

	auto box = BoundingBox::FromPoints(bonePositions);

	box.Min -= vec3(1);
	box.Max += vec3(1);

	//DebugDraw::Bounds(box.Min, box.Max, 0.01f);


	return frustrum.IsBoxVisible(box.Min, box.Max);

}

LightVolPointData SkeletalMesh::GetLightVolData()
{
	if (InRagdoll == false)
		return StaticMesh::GetLightVolData();

	mat4 world = GetWorldMatrix();

	vector<vec3> bonePositions;
	bonePositions.reserve(model->boneInfoMap.size());

	for (auto hitboxBody : hitboxBodies)
	{
		if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(Physics::GetBodyData(hitboxBody)->hitboxName)) continue;

		bonePositions.push_back(FromPhysics(hitboxBody->GetPosition()));

	}

	auto box = BoundingBox::FromPoints(bonePositions);

	if (model == nullptr) return LightVolPointData{ vec3(0),vec3(1),vec3(0) };

	vec3 samplePos = box.Center() + vec3(0, 0.5, 0);


	auto light = Level::Current->BspData.GetLightvolColorPoint(samplePos * MAP_SCALE, IsViewmodel);
	return light;
}

// In your SkeletalMesh:
MathHelper::Transform SkeletalMesh::PullRootMotion()
{

	std::lock_guard<std::recursive_mutex> lock(animationsMutex);

	// 1) grab the raw deltas from the animator
	glm::vec3 deltaPos = animator.totalRootMotionPosition - oldRootMotionPos;
	glm::vec3 deltaRot = animator.totalRootMotionRotation - oldRootMotionRot;

	// 2) stash totals for next frame:
	oldRootMotionPos = animator.totalRootMotionPosition;
	oldRootMotionRot = animator.totalRootMotionRotation;

	// 3) apply the offsets back to the skeleton (unchanged)
	positionOffset = -animator.totalRootMotionPosition;
	rotationOffset = -animator.totalRootMotionRotation ;

	// 4) build the output transform:
	MathHelper::Transform t;

	rootMotionBasisQuat = MathHelper::GetRotationQuaternion(Rotation + rotationOffset);

	// — USE the fixed “basis” quat for _all_ translation:
	//   this freezes the walk-direction in world-space
	glm::quat basis = true
		? rootMotionBasisQuat
		: MathHelper::GetRotationQuaternion(Rotation);

	t.Position = MathHelper::TransformVector(deltaPos, basis);

	// — but still spin each frame by whatever the animator gave you:
	t.Rotation = deltaRot;

	return t;
}

bool SkeletalMesh::IsAnimationPlaying()
{

	if (model == nullptr) return false;

	return animator.m_playing;
}

void SkeletalMesh::Update(float timeScale)
{

	if (model == nullptr) return;

	std::lock_guard<std::recursive_mutex> lock(animationsMutex);

	animator.UpdatePose = UpdatePose;

	animator.UsePrecomputedFrames = UsePrecomputedFrames;

	if (UpdatePoseOnlyWhenRendered)
	{
		animator.UpdatePose = WasRended;
	}

	animator.update(Time::DeltaTimeF * timeScale);
	UpdateAnimationEvents();

	if (animator.m_currTime != oldAnimTime)
	{
		if (animator.UpdatePose)
		{
			dirtyPose = true;
		}
	}

	oldAnimTime = animator.m_currTime;

	if (UpdatePose == false) return;

	float blendProgress = GetBlendInProgress();

	if (blendProgress < 0.99)
	{
		// NOTE: assumes AnimationPose::Lerp takes its pose arguments by
		// const&, matching LayeredLerp's signature elsewhere in this file.
		// If Lerp takes AnimationPose by value, this reference gets copied
		// there instead - still fine, just double check the signature.
		const AnimationPose& currentPose = GetAnimationPoseRef();

		AnimationPose newPose = AnimationPose::Lerp(blendStartPose, currentPose, blendProgress);

		PasteAnimationPose(newPose);

	}

	boneTransforms = animator.getBoneMatrices();

}

float SkeletalMesh::GetAnimationDuration()
{
	if (model == nullptr) return 0;

	if (animator.m_currAnim == nullptr) return 0;


	return animator.m_currAnim->duration / animator.m_currAnim->ticksPerSec;

}

float SkeletalMesh::GetAnimationTime()
{
	if (model == nullptr) return 0;

	if (animator.m_currAnim == nullptr) return 0;

	return animator.m_currTime / animator.m_currAnim->ticksPerSec;
}

void SkeletalMesh::SetAnimationTime(float time)
{
	if (model == nullptr) return;

	if (animator.m_currAnim == nullptr) return;

	animator.m_currTime = time * animator.m_currAnim->ticksPerSec;

}

roj::BoneNode* SkeletalMesh::GetNodeFromName(const hashed_string& name)
{

	if (model == nullptr) return nullptr;

	auto nodeResult = model->boneNodesMap.find(name);

	if (nodeResult != model->boneNodesMap.end())
	{
		return &nodeResult->second;
	}

	return nullptr;
}

roj::BoneNode* SkeletalMesh::GetRootNode()
{
	if (model == nullptr) return nullptr;

	return & model->defaultRoot;

}

std::unordered_map<hashed_string, hashed_string>* SkeletalMesh::GetNodeParentMap()
{
	if (model == nullptr) return nullptr;

	return &model->parentMap;
}

void SkeletalMesh::StartedRendering()
{

	if (model == nullptr) return;

	if (InRagdoll) return;

	if (IsAnimationPlaying() == false)return;

	Update(0);

	boneTransforms = animator.getBoneMatrices();

}

mat4 SkeletalMesh::GetWorldMatrixNoOffsets()
{
	return translate(Position) * MathHelper::GetRotationMatrix(Rotation) * scale(Scale);
}

mat4 SkeletalMesh::GetBoneMatrix(const string& boneName)
{
	if (model == nullptr) return glm::identity<mat4>();

	auto res = model->boneInfoMap.find(boneName);

	if(res == model->boneInfoMap.end()) return glm::identity<mat4>();

	int id = res->second.id;

	mat4 invOffset = inverse(res->second.offset);

	return boneTransforms[id] * invOffset;

}

mat4 SkeletalMesh::GetBoneMatrixWorld(const string& boneName)
{
	return GetWorldMatrix() * GetBoneMatrix(boneName);
}

string SkeletalMesh::GetNearestHitboxBone(const vec3& worldPoint, vec3& outBonePosition)
{
	string nearest;
	float nearestDistance = FLT_MAX;

	for (auto& hitbox : metaData.hitboxes)
	{
		const vec3 bonePosition = vec3(GetBoneMatrixWorld(hitbox.boneName)[3]);
		const float distance = glm::distance(bonePosition, worldPoint);

		if (distance < nearestDistance)
		{
			nearestDistance = distance;
			nearest = hitbox.boneName;
			outBonePosition = bonePosition;
		}
	}

	return nearest;
}

float SkeletalMesh::GetHitboxDamageMultiplier(string boneName)
{
	for (auto& hitbox : metaData.hitboxes)
	{
		if (hitbox.boneName == boneName)
			return hitbox.damageMultiplier;
	}

	return 1.0f;
}

void SkeletalMesh::StepRagdolls(float deltaTime)
{
	std::lock_guard<std::mutex> list(jointDampingMutex);
	std::vector<Body*> parentSide, childSide;

	for (SkeletalMesh* mesh : meshesWithHitboxes)
	{
		const bool damped = mesh->RagdollJointDamping > 0.0f;
		const bool knees = mesh->InRagdoll && mesh->RagdollCorrection.enabled && mesh->RagdollCorrection.raisedKneeHeight > 0.0f
			&& !EngineMain::MainInstance->SimulatingGameTicks;
		if (!damped && !knees) continue;

		std::lock_guard<std::recursive_mutex> lock(mesh->hitboxMutex);
		mesh->RefreshHitboxBindings();

		if (knees)
			mesh->SlideRaisedKnees(deltaTime);
		if (!damped) continue;

		const float share = 1.0f - std::exp(-mesh->RagdollJointDamping * deltaTime);

		for (const int index : mesh->bindingOrder)
		{
			const HitboxBinding& binding = mesh->hitboxBindings[index];
			if (binding.parent < 0 || !binding.active || binding.constraint == nullptr || !binding.constraintInWorld) continue;
			if (!mesh->InRagdoll && binding.mode != HitboxMode::Limp) continue;

			const HitboxBinding& parent = mesh->hitboxBindings[binding.parent];
			if (!parent.active || (!parent.body->IsActive() && !binding.body->IsActive())) continue;

			mesh->SplitAtJoint(index, parentSide, childSide);
			Physics::DampJoint(parent.body, binding.body, binding.constraint, parentSide, childSide, share);
		}
	}
}

void SkeletalMesh::SplitAtJoint(int joint, std::vector<Body*>& parentSide, std::vector<Body*>& childSide) const
{
	parentSide.clear();
	childSide.clear();

	const auto held = [this](const HitboxBinding& binding)
	{
		return binding.active && binding.parent >= 0 && binding.constraint != nullptr && binding.constraintInWorld
			&& hitboxBindings[binding.parent].active;
	};

	int top = joint;
	while (held(hitboxBindings[top]))
		top = hitboxBindings[top].parent;

	// The parents come before their children.
	std::vector<char> side(hitboxBindings.size(), 0);   // 1: the parent's, 2: the child's
	for (const int index : bindingOrder)
	{
		const HitboxBinding& binding = hitboxBindings[index];
		if (index == joint) side[index] = 2;
		else if (index == top) side[index] = 1;
		else if (held(binding)) side[index] = side[binding.parent];

		if (side[index] == 1) parentSide.push_back(binding.body);
		if (side[index] == 2) childSide.push_back(binding.body);
	}
}

void SkeletalMesh::StartRagdoll()
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);
	RefreshHitboxBindings();

	// A mesh nobody sees is placed only now and then. Bodies placed frames ago are first put where the pose is now; what
	// they moved with is old news.
	const bool velocitiesAreOld = HitboxVelocitiesAreOld();
	if (velocitiesAreOld && !InRagdoll)
		UpdateHitboxes();

	InRagdoll = true;

	for (HitboxBinding& binding : hitboxBindings)
	{
		binding.hasLastGood = false;   // where it was in an earlier fall says nothing about this one
		binding.proppedFor = 0.0f;
		binding.kneeUpFor = 0.0f;
		binding.kneeSlidFor = 0.0f;
		binding.kneeSlideOver = false;
		binding.kneePush = 0.0f;
		GiveBackFriction(binding);

		if (!binding.active) continue;

		Body* hitbox = binding.body;

		Physics::SetObjectLayer(hitbox, Layers::MOVING);   // simulated: collides with the world
		Physics::SetMotionType(hitbox, JPH::EMotionType::Dynamic);
		hitbox->SetMotionType(JPH::EMotionType::Dynamic);

		Physics::SetCollisionMask(hitbox,
			(BodyType::GroupCollisionTest | BodyType::HitBox) & ~BodyType::CharacterCapsule
		);

		Physics::SetGravityFactor(hitbox, 1.0f);   // a powered part may have been held against its weight

		const vec3 linearVel = velocitiesAreOld ? vec3(0.0f) : binding.linearVelocity;
		const vec3 angularVel = velocitiesAreOld ? vec3(0.0f) : binding.angularVelocity;
		const bool wasSimulated = binding.mode != HitboxMode::Kinematic;   // it has its own velocity already

		if (binding.constraint != nullptr && binding.constraintInWorld)
		{
			binding.constraint->SetEnabled(true);
		}

		// A powered joint goes into the ragdoll with the ragdoll's motor spring.
		if (wasSimulated && binding.constraint != nullptr)
			Physics::UpdateSwingTwistMotor(binding.constraint, binding.motorTarget, binding.motorTorque, false, binding.jointLimits);

		if (EngineMain::MainInstance->SimulatingGameTicks == false)
		{

			if (JPH::isfinite(ToPhysics(linearVel).LengthSq()) && JPH::isfinite(ToPhysics(angularVel).LengthSq()))
			{
				Physics::Activate(hitbox);
				if (!wasSimulated)
				{
					Physics::SetLinearVelocity(hitbox, linearVel);
					Physics::SetAngularVelocity(hitbox, angularVel);
				}
			}

		}


	}

	// Loose ragdolls: little damping, and joints that are braked by friction rather than held by springs.
	if (RagdollAngularDamping >= 0.0f)
	{
		for (const HitboxBinding& binding : hitboxBindings)
			Physics::SetAngularDamping(binding.body, RagdollAngularDamping);
	}

	if (RagdollJointFriction > 0.0f)
	{
		// The mass below each joint and where it lies: a hip holds a leg, a wrist a hand.
		std::vector<float> mass(hitboxBindings.size(), 0.0f);
		std::vector<vec3> moment(hitboxBindings.size(), vec3(0.0f));
		for (auto index = bindingOrder.rbegin(); index != bindingOrder.rend(); ++index)
		{
			const HitboxBinding& binding = hitboxBindings[*index];
			const float own = Physics::BodyMass(binding.body);
			mass[*index] += own;
			moment[*index] += own * FromPhysics(binding.body->GetCenterOfMassPosition());
			if (binding.parent >= 0)
			{
				mass[binding.parent] += mass[*index];
				moment[binding.parent] += moment[*index];
			}

			if (binding.constraint == nullptr || binding.constraint->GetSubType() != JPH::EConstraintSubType::SwingTwist || mass[*index] <= 0.0f)
				continue;
			const auto* joint = static_cast<const JPH::SwingTwistConstraint*>(binding.constraint);
			const vec3 pivot = FromPhysics(binding.body->GetCenterOfMassTransform() * joint->GetLocalSpacePosition2());
			const float lever = length(moment[*index] / mass[*index] - pivot);
			Physics::SetJointFriction(binding.constraint, RagdollJointFriction * mass[*index] * 9.81f * lever);
		}
	}
}

int SkeletalMesh::CountJointMotorsOn()
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	int on = 0;
	for (const auto& [bone, constraint] : hitboxConstraints)
		on += Physics::HasMotorOn(constraint) ? 1 : 0;
	return on;
}

void SkeletalMesh::StopRagdoll()
{
	InRagdoll = false;

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);
	RefreshHitboxBindings();

	for (HitboxBinding& binding : hitboxBindings)
		GiveBackFriction(binding);

	// Inactive hitboxes get this state when they are turned back on (SetHitboxesActive).
	for (HitboxBinding& binding : hitboxBindings)
	{
		binding.mode = HitboxMode::Kinematic;

		// Also the inactive ones: a powered part later counts on the values the body and joint were made with.
		if (RagdollAngularDamping >= 0.0f)
			Physics::SetAngularDamping(binding.body, Physics::HitBoxAngularDamping);
		if (RagdollJointFriction > 0.0f)
			Physics::SetJointFriction(binding.constraint, 0.0f);

		if (!binding.active) continue;

		Physics::SetMotionType(binding.body, JPH::EMotionType::Kinematic);

		Physics::SetCollisionMask(binding.body, BodyType::None);
		Physics::SetObjectLayer(binding.body, Layers::TRACE_ONLY);
	}

	for (const HitboxBinding& binding : hitboxBindings)
	{
		if (binding.constraint != nullptr && binding.constraintInWorld)
			binding.constraint->SetEnabled(false);
	}

}

void SkeletalMesh::ClearHitboxes()
{
	{
		std::lock_guard<std::mutex> list(jointDampingMutex);
		std::erase(meshesWithHitboxes, this);
	}

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	// Constraints that are out of the physics world must go back in before they are destroyed.
	if (!inactiveHitboxes.empty())
	{
		std::vector<hashed_string> inactive(inactiveHitboxes.begin(), inactiveHitboxes.end());
		SetHitboxesActive(inactive, true);
	}

	for (Body* body : hitboxBodies)
	{
		Physics::DestroyBody(body);
	}

	for (auto constraint : hitboxConstraints)
	{
		Physics::DestroyConstraint(constraint.second);
	}

	defaultBoneScale.clear();

	hitboxBodies.clear();
	hitboxConstraints.clear();
	inactiveHitboxes.clear();
	hitboxBindingsDirty = true;
	hitboxShapeBindingsDirty = true;
}

void SkeletalMesh::CreateHitbox(Entity* owner,HitboxData data)
{
	{
		std::lock_guard<std::mutex> list(jointDampingMutex);
		if (std::find(meshesWithHitboxes.begin(), meshesWithHitboxes.end(), this) == meshesWithHitboxes.end())
			meshesWithHitboxes.push_back(this);
	}

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	Body* body = Physics::CreateHitBoxBody(owner, this, data.boneName, data.position, MathHelper::GetRotationQuaternion(data.rotation), data.size, data.mass);

	defaultBoneScale[data.boneName] = MathHelper::DecomposeMatrix(GetBoneMatrixWorld(data.boneName)).Scale;

	hitboxBodies.push_back(body);
	hitboxBindingsDirty = true;

}

void SkeletalMesh::CreateHitboxes(Entity* owner)
{

	auto oldPose = GetAnimationPose();

	animator.ApplyBonePoseArray(std::unordered_map<hashed_string, mat4>{}); //applying rest pose without visual update

	ClearHitboxes();


	for (auto hitbox : metaData.hitboxes)
	{
		CreateHitbox(owner, hitbox);

	}

	UpdateHitboxes();

	for (auto hitbox : metaData.hitboxes)
	{

		if (hitbox.parentBone == "") continue;
		
		Body* parentBody = FindHitboxByName(hitbox.parentBone);
		Body* currentBody = FindHitboxByName(hitbox.boneName);

		if (parentBody == nullptr || currentBody == nullptr) continue;

		auto constraint = Physics::CreateRagdollConstraint(parentBody, currentBody, hitbox.twistParameters.x, hitbox.twistParameters.y, hitbox.twistParameters.z, ToPhysics(MathHelper::GetRotationQuaternion(hitbox.constraintRotation)));
		
		Physics::ConfigureSwingTwistMotor(constraint);

		constraint->SetEnabled(false);


		hitboxConstraints[hitbox.boneName] = constraint;

		for (auto h : metaData.hitboxes)
		{
			if (h.parentBone == hitbox.parentBone)
			{
				
				auto SiblingBody = FindHitboxByName(h.boneName);

				Physics::AddIgnorePair(currentBody->GetID(), SiblingBody->GetID());

			}
		}


	}

	// Ragdoll joints hold better with more solver iterations than the rest of the world needs.
	if (RagdollVelocitySteps > 0 || RagdollPositionSteps > 0)
	{
		for (auto& constraint : hitboxConstraints)
		{
			if (RagdollVelocitySteps > 0) constraint.second->SetNumVelocityStepsOverride(RagdollVelocitySteps);
			if (RagdollPositionSteps > 0) constraint.second->SetNumPositionStepsOverride(RagdollPositionSteps);
		}

		for (Body* body : hitboxBodies)
		{
			if (RagdollVelocitySteps > 0) body->GetMotionProperties()->SetNumVelocityStepsOverride(RagdollVelocitySteps);
			if (RagdollPositionSteps > 0) body->GetMotionProperties()->SetNumPositionStepsOverride(RagdollPositionSteps);
		}
	}

	animator.ApplyBonePoseArray(oldPose.boneTransforms); //restoring old pose just in case

	std::lock_guard<std::recursive_mutex> bindingsLock(hitboxMutex);

	hitboxBindingsDirty = true;   // the constraints exist now
	RefreshHitboxBindings();

	// The bodies still lie in the rest pose: what a joint folds back to when a limb is caught behind a corner.
	for (HitboxBinding& binding : hitboxBindings)
	{
		if (binding.parent < 0) continue;

		const quat parentRotation = FromPhysics(hitboxBindings[binding.parent].body->GetRotation());
		binding.restRelative = inverse(parentRotation) * FromPhysics(binding.body->GetRotation());
	}
}

void SkeletalMesh::ApplyImpulseToAllHitboxes(vec3 impulse, bool scaleWithMass)
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	if (scaleWithMass)
	{
		for (Body* body : hitboxBodies)
		{
			if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(Physics::GetBodyData(body)->hitboxName)) continue;

			float invMass = body->GetMotionProperties()->GetInverseMass();
			float mass = (invMass > 0.0f) ? 1.0f / invMass : FLT_MAX;

			Physics::AddImpulse(body, impulse * mass);
		}
	}
	else
	{
		for (Body* body : hitboxBodies)
		{
			if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(Physics::GetBodyData(body)->hitboxName)) continue;
			Physics::AddImpulse(body, impulse);
		}
	}

}

Constraint* SkeletalMesh::GetConstraintByHitboxName(string name)
{

	auto res = hitboxConstraints.find(name);

	if (res != hitboxConstraints.end())
	{
		return res->second;
	}

	return nullptr;
}

Body* SkeletalMesh::FindHitboxByName(string name)
{
	for (auto hitbox : hitboxBodies)
	{

		if (Physics::GetBodyData(hitbox)->hitboxName == name)
		{
			return hitbox;
		}

	}

	return nullptr;
}

void SkeletalMesh::RefreshHitboxBindings()
{
	const uint64_t generation = model ? model->loadState.generation.load(std::memory_order_acquire) : 0;
	bool valid = !hitboxBindingsDirty && bindingModel == model && bindingModelGeneration == generation
		&& hitboxBindings.size() == hitboxBodies.size();
	for (size_t i = 0; valid && i < hitboxBodies.size(); ++i)
		valid = hitboxBindings[i].body == hitboxBodies[i];   // hitboxBodies is public
	if (valid)
		return;

	std::vector<HitboxBinding> bindings(hitboxBodies.size());
	for (size_t i = 0; i < hitboxBodies.size(); ++i)
	{
		HitboxBinding& binding = bindings[i];
		binding.body = hitboxBodies[i];
		const hashed_string boneName(Physics::GetBodyData(binding.body)->hitboxName);

		if (model != nullptr)
		{
			auto bone = model->boneInfoMap.find(boneName);
			if (bone != model->boneInfoMap.end())
			{
				binding.boneId = bone->second.id;
				binding.inverseOffset = inverse(bone->second.offset);
			}
		}

		auto constraint = hitboxConstraints.find(boneName);
		if (constraint != hitboxConstraints.end())
			binding.constraint = constraint->second;

		for (const HitboxBinding& previous : hitboxBindings)   // keep the velocities of rebuilt bindings
		{
			if (previous.boneId >= 0 && previous.boneId == binding.boneId)
			{
				binding.linearVelocity = previous.linearVelocity;
				binding.angularVelocity = previous.angularVelocity;
			}
			if (previous.body == binding.body)   // keep SetHitboxesActive's state
			{
				binding.active = previous.active;
				binding.constraintInWorld = previous.constraintInWorld;
				binding.restRelative = previous.restRelative;
				binding.lastGoodPosition = previous.lastGoodPosition;
				binding.hasLastGood = previous.hasLastGood;
				binding.mode = previous.mode;
				binding.motorTarget = previous.motorTarget;
				binding.motorTorque = previous.motorTorque;
			}
		}
		binding.active = binding.active && !inactiveHitboxes.contains(boneName);

		for (const HitboxData& data : metaData.hitboxes)
		{
			if (hashed_string(data.boneName) != boneName) continue;

			binding.halfThickness = 0.5f * std::min(data.size.x, std::min(data.size.y, data.size.z));
			binding.jointLimits = data.twistParameters;

			for (size_t j = 0; !data.parentBone.empty() && j < hitboxBodies.size(); ++j)
			{
				if (Physics::GetBodyData(hitboxBodies[j])->hitboxName == data.parentBone)
					binding.parent = static_cast<int>(j);
			}
			break;
		}
	}

	// Roots first, then the children of what is already listed.
	bindingOrder.clear();
	for (size_t i = 0; i < bindings.size(); ++i)
	{
		if (bindings[i].parent < 0)
			bindingOrder.push_back(static_cast<int>(i));
	}
	for (size_t listed = 0; listed < bindingOrder.size(); ++listed)
	{
		for (size_t i = 0; i < bindings.size(); ++i)
		{
			if (bindings[i].parent == bindingOrder[listed])
				bindingOrder.push_back(static_cast<int>(i));
		}
	}

	hitboxBindings = std::move(bindings);
	hitboxBindingsDirty = false;
	bindingModel = model;
	bindingModelGeneration = generation;
}

namespace
{
	// What is left of a velocity after the part that goes into a surface with this normal is taken out.
	vec3 WithoutIntoSurface(const vec3& velocity, const vec3& normal)
	{
		const float into = dot(velocity, normal);
		return into < 0.0f ? velocity - into * normal : velocity;
	}

	void MoveBody(Body* body, const vec3& offset)
	{
		Physics::SetBodyPositionAndRotation(body, FromPhysics(body->GetPosition()) + offset, FromPhysics(body->GetRotation()));
	}

	// Turns a body about a point of the world, its velocities with it.
	void TurnBody(Body* body, const vec3& pivot, const quat& turn, const vec3& surfaceNormal)
	{
		const vec3 position = FromPhysics(body->GetPosition());
		const quat rotation = FromPhysics(body->GetRotation());
		const vec3 velocity = turn * FromPhysics(body->GetLinearVelocity());
		const vec3 angularVelocity = turn * FromPhysics(body->GetAngularVelocity());

		Physics::SetBodyPositionAndRotation(body, pivot + turn * (position - pivot), normalize(turn * rotation));
		Physics::SetLinearVelocity(body, WithoutIntoSurface(velocity, surfaceNormal));
		Physics::SetAngularVelocity(body, angularVelocity);
	}
}

void SkeletalMesh::GiveBackFriction(HitboxBinding& binding)
{
	if (binding.heldFriction < 0.0f) return;

	Physics::SetFriction(binding.body, binding.heldFriction);
	binding.heldFriction = -1.0f;
}

bool SkeletalMesh::RaisedKneeSlidePending()
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	for (const HitboxBinding& binding : hitboxBindings)
	{
		if (!binding.kneeSlideOver && (binding.kneeSlidFor > 0.0f || binding.kneeUpFor > 0.0f))
			return true;
	}
	return false;
}

void SkeletalMesh::SlideRaisedKnees(float deltaTime)
{
	const auto find = [this](const std::string& name) -> int
	{
		const hashed_string wanted(name);
		for (size_t i = 0; i < hitboxBindings.size(); ++i)
		{
			if (hitboxBindings[i].active && hashed_string(Physics::GetBodyData(hitboxBindings[i].body)->hitboxName) == wanted)
				return static_cast<int>(i);
		}
		return -1;
	};
	// Where the joint of a binding with its parent is.
	const auto pivot = [](const HitboxBinding& binding)
	{
		const auto* joint = static_cast<const JPH::SwingTwistConstraint*>(binding.constraint);
		return FromPhysics(JPH::Vec3(binding.body->GetCenterOfMassTransform() * joint->GetLocalSpacePosition2()));
	};
	const auto jointed = [this](int index)
	{
		if (index < 0) return false;
		const HitboxBinding& binding = hitboxBindings[index];
		return binding.parent >= 0 && binding.constraintInWorld && binding.constraint != nullptr
			&& binding.constraint->GetSubType() == JPH::EConstraintSubType::SwingTwist && !binding.body->IsKinematic()
			&& hitboxBindings[binding.parent].active;
	};
	const auto heightOver = [](const vec3& point)
	{
		const auto floor = Physics::LineTrace(point, point - vec3(0.0f, 2.0f, 0.0f), BodyType::World | BodyType::MainBody);
		return floor.hasHit ? point.y - floor.position.y : 2.0f;
	};

	const int chest = find(RagdollCorrection.chestBone);
	const int feet[2] = { find(RagdollCorrection.leftFootBone), find(RagdollCorrection.rightFootBone) };
	int calves[2], thighs[2];
	for (int side = 0; side < 2; ++side)
	{
		calves[side] = jointed(feet[side]) ? hitboxBindings[feet[side]].parent : -1;
		thighs[side] = jointed(calves[side]) ? hitboxBindings[calves[side]].parent : -1;
		if (!jointed(thighs[side])) return;
	}
	if (chest < 0) return;

	const Body* root = hitboxBindings[hitboxBindings[thighs[0]].parent].body;
	if (!root->IsActive()) return;
	const vec3 middle = FromPhysics(root->GetCenterOfMassPosition());
	const vec3 up = FromPhysics(hitboxBindings[chest].body->GetCenterOfMassPosition()) - middle;
	const vec3 right = pivot(hitboxBindings[thighs[1]]) - pivot(hitboxBindings[thighs[0]]);
	const vec3 front = cross(up, right);

	// Lying still on its back.
	const bool lying = dot(front, front) > 0.0f && normalize(front).y > 0.5f
		&& length(FromPhysics(root->GetLinearVelocity())) < 0.5f && heightOver(middle) < 0.4f;

	vec3 down(-up.x, 0.0f, -up.z);
	if (dot(down, down) < 0.0001f) return;
	down = normalize(down);
	const float speed = RagdollCorrection.raisedKneeSpeed;

	for (int side = 0; side < 2; ++side)
	{
		HitboxBinding& foot = hitboxBindings[feet[side]];
		if (foot.kneeSlidFor > 0.0f) foot.kneeSlidFor += deltaTime;
		if (foot.kneeSlideOver) continue;

		const float knee = heightOver(pivot(hitboxBindings[calves[side]]));
		if (foot.kneeSlidFor == 0.0f)
		{
			// Given a moment to come down by itself.
			foot.kneeUpFor = lying && knee > RagdollCorrection.raisedKneeHeight ? foot.kneeUpFor + deltaTime : 0.0f;
			if (foot.kneeUpFor < 0.1f) continue;

			// The legs do not move as one: the second starts a little after the first.
			const float other = hitboxBindings[feet[1 - side]].kneeSlidFor;
			if (other > 0.0f && other < 0.2f) continue;
			foot.kneeSlidFor = deltaTime;
		}

		const bool done = knee < RagdollCorrection.raisedKneeTarget || foot.kneeSlidFor >= 1.5f;
		if (done) foot.kneeSlideOver = true;

		// The joints take from a speed that is set: a foot that moves slower than asked is given more.
		const float moving = dot(FromPhysics(foot.body->GetLinearVelocity()), down);
		foot.kneePush = glm::clamp(foot.kneePush + glm::min(15.0f * deltaTime, 1.0f) * (speed - moving), speed, speed * 3.0f);

		// The lower leg swings about its knee, the foot at the speed set and the calf, half way up, at half of it: a calf
		// moved as fast as the foot drags the knee, and the whole body after it. Neither grips the floor meanwhile: a
		// gripping foot holds the knee up.
		const vec3 push = done ? vec3(0.0f) : down * foot.kneePush;
		for (const int part : { feet[side], calves[side] })
		{
			HitboxBinding& leg = hitboxBindings[part];
			if (done)
			{
				GiveBackFriction(leg);
			}
			else if (leg.heldFriction < 0.0f)
			{
				leg.heldFriction = leg.body->GetFriction();
				Physics::SetFriction(leg.body, 0.0f);
			}

			Physics::Activate(leg.body);
			const float part_of_push = part == feet[side] ? 1.0f : 0.5f;
			Physics::SetLinearVelocity(leg.body, vec3(push.x * part_of_push, FromPhysics(leg.body->GetLinearVelocity()).y, push.z * part_of_push));
		}
	}
}

void SkeletalMesh::CorrectRagdollBodies()
{
	RefreshHitboxBindings();

	const auto simulated = [](const HitboxBinding& binding)
	{
		return binding.active && (binding.constraint == nullptr || binding.constraintInWorld) && !binding.body->IsKinematic();
	};

	bool awake = false;
	for (const HitboxBinding& binding : hitboxBindings)
		awake = awake || (simulated(binding) && binding.body->IsActive());
	if (!awake) return;

	// A body and every simulated body that hangs below it.
	thread_local std::vector<int> subtree;
	thread_local std::vector<bool> below;
	const auto collectSubtree = [&](int top)
	{
		below.assign(hitboxBindings.size(), false);
		subtree.clear();

		for (int index : bindingOrder)
		{
			const int parent = hitboxBindings[index].parent;
			below[index] = index == top || (parent >= 0 && below[parent]);

			if (below[index] && simulated(hitboxBindings[index]))
				subtree.push_back(index);
		}
	};

	for (int index : bindingOrder)
	{
		HitboxBinding& binding = hitboxBindings[index];
		if (!simulated(binding)) continue;

		Body* body = binding.body;

		if (binding.parent < 0)
		{
			if (RagdollCorrection.proppedHeight > 0.0f)
				PushProppedRoot(index);

			if (!RagdollCorrection.fixTunnelling) continue;

			const vec3 center = FromPhysics(body->GetCenterOfMassPosition());

			if (binding.hasLastGood)
			{
				const auto hit = Physics::LineTrace(binding.lastGoodPosition, center, BodyType::World);
				if (hit.hasHit)
				{
					// The root went through a wall: the whole ragdoll goes back to the side it came from.
					const vec3 offset = hit.position + hit.normal * (RagdollCorrection.wallMargin + binding.halfThickness) - center;

					collectSubtree(index);
					for (int moved : subtree)
					{
						Body* other = hitboxBindings[moved].body;
						const vec3 velocity = FromPhysics(other->GetLinearVelocity());

						MoveBody(other, offset);
						Physics::SetLinearVelocity(other, WithoutIntoSurface(velocity, hit.normal));

						if (hitboxBindings[moved].constraint)
							hitboxBindings[moved].constraint->ResetWarmStart();
					}
					continue;
				}
			}

			binding.lastGoodPosition = center;
			binding.hasLastGood = true;
			continue;
		}

		const HitboxBinding& parentBinding = hitboxBindings[binding.parent];
		if (!parentBinding.active || binding.constraint == nullptr) continue;
		if (binding.constraint->GetSubType() != JPH::EConstraintSubType::SwingTwist) continue;

		const auto* joint = static_cast<const JPH::SwingTwistConstraint*>(binding.constraint);
		Body* parent = parentBinding.body;

		// Where the joint is on the parent: the side of the wall the limb belongs on.
		const vec3 pivot = FromPhysics(parent->GetCenterOfMassTransform() * joint->GetLocalSpacePosition1());
		bool changed = false;

		if (RagdollCorrection.fixLimbsThroughWalls)
		{
			const vec3 center = FromPhysics(body->GetCenterOfMassPosition());
			const auto hit = Physics::LineTrace(pivot, center, BodyType::World);
			const vec3 toBody = center - pivot;

			if (hit.hasHit && dot(toBody, hit.normal) < 0.0f)
			{
				// Mirror the limb to the joint's side of the wall.
				const vec3 mirrored = toBody - 2.0f * dot(toBody, hit.normal) * hit.normal;
				const quat turn = glm::rotation(normalize(toBody), normalize(mirrored));

				collectSubtree(index);
				for (int moved : subtree)
					TurnBody(hitboxBindings[moved].body, pivot, turn, hit.normal);

				// Still through (a corner): fold it back to how it lies in the rest pose.
				if (Physics::LineTrace(pivot, FromPhysics(body->GetCenterOfMassPosition()), BodyType::World).hasHit)
				{
					const quat target = FromPhysics(parent->GetRotation()) * binding.restRelative;
					const quat fold = normalize(target * inverse(FromPhysics(body->GetRotation())));

					for (int moved : subtree)
						TurnBody(hitboxBindings[moved].body, pivot, fold, hit.normal);
				}

				changed = true;
			}
		}

		if (RagdollCorrection.fixStretch)
		{
			const vec3 onChild = FromPhysics(body->GetCenterOfMassTransform() * joint->GetLocalSpacePosition2());
			const vec3 gap = onChild - pivot;
			const float distance = length(gap);

			// A small gap that only passes is left to the joint solver: correcting it at once can set a loose limb on the
			// floor against its own joint. One that stays, or a wide one, is corrected.
			const float tolerance = RagdollCorrection.jointGapTolerance;
			if (distance < 0.8f * tolerance)
				binding.apartFor = 0.0f;
			else if (distance > tolerance)
				binding.apartFor += Time::DeltaTimeF;
			const bool due = binding.apartFor >= RagdollCorrection.gapPatience || distance > 2.0f * tolerance;

			if (distance > tolerance && distance > 0.0001f && due)
			{
				// Brought a little inside the tolerance: a wedged limb is pushed out again by the next step, and ends at it.
				const vec3 correction = -gap * (1.0f - 0.85f * tolerance / distance);
				const vec3 center = FromPhysics(body->GetCenterOfMassPosition());

				// A body is not carried down into the floor it lies on, where nothing would push it out again.
				const auto overFloor = [&](const HitboxBinding& moved, const vec3& from)
				{
					vec3 shift = correction;
					if (shift.y < 0.0f && Physics::LineTrace(from, from + vec3(0.0f, shift.y - moved.halfThickness, 0.0f), BodyType::World).hasHit)
						shift.y = 0.0f;
					return shift;
				};

				// Not through a wall: the wall check of a later frame folds such a limb.
				if (Physics::LineTrace(center, center + overFloor(binding, center), BodyType::World).hasHit == false)
				{
					const vec3 gapDirection = gap / distance;
					const vec3 parentVelocity = FromPhysics(parent->GetPointVelocity(ToPhysics(pivot)));

					collectSubtree(index);
					for (int moved : subtree)
					{
						Body* other = hitboxBindings[moved].body;
						vec3 velocity = FromPhysics(other->GetLinearVelocity());

						const vec3 shift = overFloor(hitboxBindings[moved], FromPhysics(other->GetCenterOfMassPosition()));

						const float away = dot(velocity - parentVelocity, gapDirection);
						if (away > 0.0f)
							velocity -= away * gapDirection;

						MoveBody(other, shift);
						Physics::SetLinearVelocity(other, velocity);
					}

					// What the floor keeps the child from coming down, the parent comes up: a limb lying on the floor
					// would otherwise stay apart from the one above it.
					const float held = overFloor(binding, center).y - correction.y;
					if (held > 0.0f && simulated(parentBinding))
						MoveBody(parent, vec3(0.0f, held, 0.0f));

					changed = true;
				}
			}
		}

		if (changed)
			binding.constraint->ResetWarmStart();
	}
}

void SkeletalMesh::PushProppedRoot(int index)
{
	HitboxBinding& binding = hitboxBindings[index];
	Body* body = binding.body;

	const vec3 center = FromPhysics(body->GetCenterOfMassPosition());
	// A prop counts as ground: a body slumped on one is resting on it, not propped on its own knees.
	const auto floor = Physics::LineTrace(center, center - vec3(0.0f, 2.0f, 0.0f), BodyType::World | BodyType::MainBody);
	const float height = floor.hasHit ? center.y - floor.position.y : 0.0f;

	// Much higher than that it is not resting on its own limbs: it hangs, or it is still on the way down.
	if (height <= RagdollCorrection.proppedHeight || height > 2.5f * RagdollCorrection.proppedHeight)
	{
		binding.proppedFor = 0.0f;
		return;
	}

	const vec3 velocity = FromPhysics(body->GetLinearVelocity());
	if (binding.proppedFor > 0.0f || length(velocity) < 0.4f)
		binding.proppedFor += Time::DeltaTimeF;

	// Given a moment to come down by itself, and given up on if pushing does not help.
	if (binding.proppedFor < 0.25f || binding.proppedFor > 1.5f) return;

	float total = 0.0f;
	vec3 weighted(0.0f);
	for (const HitboxBinding& other : hitboxBindings)
	{
		if (!other.active || other.body->IsKinematic()) continue;

		const float mass = Physics::BodyMass(other.body);
		total += mass;
		weighted += mass * FromPhysics(other.body->GetCenterOfMassPosition());
	}
	if (total <= 0.0f) return;

	vec3 away = center - weighted / total;
	away.y = 0.0f;
	if (dot(away, away) < 0.0001f) return;

	const vec3 push = normalize(away) * RagdollCorrection.proppedPushSpeed;
	Physics::SetLinearVelocity(body, vec3(push.x, velocity.y, push.z));
}

SkeletalMesh::HitboxBinding* SkeletalMesh::FindHitboxBinding(const hashed_string& bone)
{
	for (HitboxBinding& binding : hitboxBindings)
	{
		if (hashed_string(Physics::GetBodyData(binding.body)->hitboxName) == bone)
			return &binding;
	}

	return nullptr;
}

void SkeletalMesh::ApplyHitboxMotor(const HitboxBinding& binding)
{
	if (binding.constraint == nullptr) return;

	const bool on = binding.mode == HitboxMode::Powered;
	Physics::UpdateSwingTwistMotor(binding.constraint, binding.motorTarget, binding.motorTorque, on, binding.jointLimits, binding.motorFrequency);

	if (on && binding.motorTorque > 0.0f)
		Physics::Activate(binding.body);   // a sleeping body would not follow a new target
}

void SkeletalMesh::SetHitboxMode(const hashed_string& bone, HitboxMode mode)
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	if (InRagdoll) return;

	RefreshHitboxBindings();

	HitboxBinding* binding = FindHitboxBinding(bone);
	if (binding == nullptr || !binding->active || binding->mode == mode) return;

	Body* body = binding->body;
	const HitboxMode previous = binding->mode;
	binding->mode = mode;

	if (mode == HitboxMode::Kinematic)
	{
		Physics::SetMotionType(body, JPH::EMotionType::Kinematic);
		Physics::SetCollisionMask(body, BodyType::None);
		Physics::SetObjectLayer(body, Layers::TRACE_ONLY);
		Physics::SetLinearVelocity(body, vec3(0.0f));
		Physics::SetAngularVelocity(body, vec3(0.0f));

		if (binding->constraint != nullptr && binding->constraintInWorld)
			binding->constraint->SetEnabled(false);
		ApplyHitboxMotor(*binding);   // motor off, the ragdoll's joint limits again
		Physics::SetGravityFactor(body, 1.0f);

		// With nothing simulated left the kinematic bodies are teleported again: none may keep the velocity that moved it.
		if (!HasSimulatedHitboxes())
		{
			for (const HitboxBinding& other : hitboxBindings)
			{
				if (!other.active) continue;

				Physics::SetLinearVelocity(other.body, vec3(0.0f));
				Physics::SetAngularVelocity(other.body, vec3(0.0f));
			}
		}
		return;
	}

	if (previous == HitboxMode::Kinematic)
	{
		Physics::SetObjectLayer(body, Layers::MOVING);
		Physics::SetMotionType(body, JPH::EMotionType::Dynamic);
		body->SetMotionType(JPH::EMotionType::Dynamic);
		Physics::SetCollisionMask(body, (BodyType::GroupCollisionTest | BodyType::HitBox) & ~BodyType::CharacterCapsule);
		Physics::Activate(body);

		// It goes on as the animation moved it.
		const bool velocitiesAreOld = HitboxVelocitiesAreOld();
		const vec3 linearVelocity = velocitiesAreOld ? vec3(0.0f) : binding->linearVelocity;
		const vec3 angularVelocity = velocitiesAreOld ? vec3(0.0f) : binding->angularVelocity;
		if (JPH::isfinite(ToPhysics(linearVelocity).LengthSq()) && JPH::isfinite(ToPhysics(angularVelocity).LengthSq()))
		{
			Physics::SetLinearVelocity(body, linearVelocity);
			Physics::SetAngularVelocity(body, angularVelocity);
		}

		if (binding->constraint != nullptr && binding->constraintInWorld)
			binding->constraint->SetEnabled(true);
	}

	ApplyHitboxMotor(*binding);
}

HitboxMode SkeletalMesh::GetHitboxMode(const hashed_string& bone) const
{
	std::lock_guard<std::recursive_mutex> lock(const_cast<std::recursive_mutex&>(hitboxMutex));

	const HitboxBinding* binding = const_cast<SkeletalMesh*>(this)->FindHitboxBinding(bone);
	return binding != nullptr ? binding->mode : HitboxMode::Kinematic;
}

bool SkeletalMesh::HasSimulatedHitboxes() const
{
	std::lock_guard<std::recursive_mutex> lock(const_cast<std::recursive_mutex&>(hitboxMutex));

	for (const HitboxBinding& binding : hitboxBindings)
	{
		if (binding.active && binding.mode != HitboxMode::Kinematic)
			return true;
	}

	return false;
}

void SkeletalMesh::SetHitboxMotor(const hashed_string& bone, const quat& targetRelative, float maxTorque, float frequency)
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	RefreshHitboxBindings();

	HitboxBinding* binding = FindHitboxBinding(bone);
	if (binding == nullptr) return;

	binding->motorTarget = targetRelative;
	binding->motorTorque = maxTorque;
	binding->motorFrequency = frequency;

	if (!binding->active) return;

	if (InRagdoll)
	{
		Physics::UpdateSwingTwistMotor(binding->constraint, targetRelative, maxTorque, maxTorque > 0.0f, binding->jointLimits, frequency);
		if (maxTorque > 0.0f)
			Physics::Activate(binding->body);
	}
	else if (binding->mode != HitboxMode::Kinematic)
		ApplyHitboxMotor(*binding);
}

void SkeletalMesh::RefreshHitboxShapeBindings()
{
	const uint64_t generation = model ? model->loadState.generation.load(std::memory_order_acquire) : 0;
	if (!hitboxShapeBindingsDirty && hitboxShapeModel == model && hitboxShapeModelGeneration == generation
		&& hitboxShapeSourceCount == metaData.hitboxes.size())   // metaData is public
		return;

	hitboxShapeBindings.clear();
	hitboxShapeBindingsDirty = false;
	hitboxShapeModel = model;
	hitboxShapeModelGeneration = generation;
	hitboxShapeSourceCount = metaData.hitboxes.size();

	if (model == nullptr) return;

	for (const HitboxData& data : metaData.hitboxes)
	{
		HitboxShapeBinding binding;
		binding.bone = hashed_string(data.boneName);

		auto bone = model->boneInfoMap.find(binding.bone);
		if (bone == model->boneInfoMap.end()) continue;

		binding.boneId = bone->second.id;
		binding.inverseOffset = inverse(bone->second.offset);
		binding.center = data.position;
		binding.halfAxes = glm::mat3_cast(MathHelper::GetRotationQuaternion(data.rotation));
		for (int axis = 0; axis < 3; ++axis)
			binding.halfAxes[axis] *= data.size[axis] * 0.5f;

		hitboxShapeBindings.push_back(binding);
	}
}

void SkeletalMesh::GetHitboxShapes(std::vector<HitboxShape>& out)
{
	out.clear();

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);
	RefreshHitboxShapeBindings();
	if (hitboxShapeBindings.empty()) return;

	const mat4 world = GetWorldMatrix();

	for (const HitboxShapeBinding& binding : hitboxShapeBindings)
	{
		if (binding.boneId < 0 || binding.boneId >= static_cast<int>(boneTransforms.size())) continue;
		if (!inactiveHitboxes.empty() && inactiveHitboxes.contains(binding.bone)) continue;

		const mat4 bone = world * boneTransforms[binding.boneId] * binding.inverseOffset;

		// Without the scale, like the bodies that UpdateHitboxes places: hitboxes are given in metres.
		mat3 rotation = mat3(bone);
		bool valid = true;
		for (int axis = 0; axis < 3; ++axis)
		{
			const float length = glm::length(rotation[axis]);
			if (!(length > 1e-8f) || !std::isfinite(length)) { valid = false; break; }
			rotation[axis] /= length;
		}
		if (!valid) continue;
		if (glm::determinant(rotation) < 0.0f) rotation = -rotation;

		HitboxShape& shape = out.emplace_back();
		shape.center = vec3(bone[3]) + rotation * binding.center;
		shape.halfAxes = rotation * binding.halfAxes;
	}
}

bool SkeletalMesh::IsHitboxActive(const hashed_string& bone) const
{
	std::lock_guard<std::recursive_mutex> lock(const_cast<std::recursive_mutex&>(hitboxMutex));
	return !inactiveHitboxes.contains(bone);
}

void SkeletalMesh::SetHitboxesActive(std::span<const hashed_string> bones, bool active)
{
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	RefreshHitboxBindings();

	const mat4 world = GetWorldMatrix();

	// 1. Bodies.
	for (HitboxBinding& binding : hitboxBindings)
	{
		const hashed_string name(Physics::GetBodyData(binding.body)->hitboxName);

		if (binding.active == active) continue;
		if (std::find(bones.begin(), bones.end(), name) == bones.end()) continue;

		if (!active)
		{
			Physics::RemoveBodyFromWorld(binding.body);
			binding.active = false;
			binding.mode = HitboxMode::Kinematic;
			inactiveHitboxes.insert(name);
			continue;
		}

		// On: put the body where the bone is now, then bring it back in the mode the mesh is in.
		const mat4 boneMatrix = binding.boneId >= 0 ? boneTransforms[binding.boneId] * binding.inverseOffset : mat4();
		vec3 decomposedScale, decomposedTranslation, decomposedSkew;
		quat decomposedRotation;
		vec4 decomposedPerspective;
		MathHelper::Transform boneTrans;
		if (glm::detail::decomposeMod(world * boneMatrix, decomposedScale, decomposedRotation, decomposedTranslation, decomposedSkew, decomposedPerspective))
		{
			boneTrans.Position = decomposedTranslation;
			boneTrans.RotationQuaternion = decomposedRotation;
		}

		Physics::SetBodyPositionAndRotationNoActivation(binding.body, boneTrans.Position, boneTrans.RotationQuaternion);
		Physics::AddBodyToWorld(binding.body, InRagdoll);

		if (InRagdoll)
		{
			Physics::SetObjectLayer(binding.body, Layers::MOVING);
			Physics::SetMotionType(binding.body, JPH::EMotionType::Dynamic);
			binding.body->SetMotionType(JPH::EMotionType::Dynamic);
			Physics::SetCollisionMask(binding.body, (BodyType::GroupCollisionTest | BodyType::HitBox) & ~BodyType::CharacterCapsule);
		}
		else
		{
			Physics::SetMotionType(binding.body, JPH::EMotionType::Kinematic);
			Physics::SetCollisionMask(binding.body, BodyType::None);
			Physics::SetObjectLayer(binding.body, Layers::TRACE_ONLY);
		}

		binding.active = true;
		inactiveHitboxes.erase(name);
	}

	// 2. Constraints: in the world only while both of their bodies are.
	for (HitboxBinding& binding : hitboxBindings)
	{
		if (binding.constraint == nullptr) continue;

		const std::string& name = Physics::GetBodyData(binding.body)->hitboxName;

		bool parentActive = true;
		for (const HitboxData& data : metaData.hitboxes)
		{
			if (data.boneName == name)
			{
				parentActive = data.parentBone.empty() || !inactiveHitboxes.contains(data.parentBone);
				break;
			}
		}

		const bool shouldBeInWorld = binding.active && parentActive;

		if (binding.constraintInWorld && !shouldBeInWorld)
		{
			binding.constraint->SetEnabled(false);
			Physics::RemoveConstraintFromWorld(binding.constraint);
			binding.constraintInWorld = false;
		}
		else if (!binding.constraintInWorld && shouldBeInWorld)
		{
			Physics::AddConstraintToWorld(binding.constraint);
			binding.constraint->SetEnabled(InRagdoll || binding.mode != HitboxMode::Kinematic);
			binding.constraintInWorld = true;
		}
	}
}

bool SkeletalMesh::HitboxVelocitiesAreOld() const
{
	// Half a frame of slack: the game time of the last frame's placement is one frame behind, give or take rounding.
	return Time::GameTime - hitboxesPlacedAt > Time::DeltaTimeF * 1.5f;
}

void SkeletalMesh::UpdateHitboxes()
{

	if (InRagdoll)
	{

		// hitboxMutex before animationsMutex, like CreateHitbox.
		std::lock_guard<std::recursive_mutex> hitboxLock(hitboxMutex);
		std::lock_guard<std::recursive_mutex> lock(animationsMutex);

		if (RagdollCorrection.enabled && Time::DeltaTimeF > 0.0f && !EngineMain::MainInstance->SimulatingGameTicks)
			CorrectRagdollBodies();

		if (hitboxConstraints.size() > 0)
		{



			std::unordered_map<hashed_string, mat4> animationPose;

			std::unordered_map<hashed_string, quat> hitboxRelativePose;

			bool hasInvalidTransform = false;

			for (const HitboxData& data : metaData.hitboxes)
			{

				if (data.parentBone == "") continue;

				const auto& boneName = data.boneName;

				auto constraintIt = hitboxConstraints.find(boneName);
				if (constraintIt == hitboxConstraints.end() || constraintIt->second == nullptr) continue;

				// A constraint to a body that is not in the world must never be enabled.
				if (inactiveHitboxes.contains(boneName) || inactiveHitboxes.contains(data.parentBone)) continue;

				constraintIt->second->SetEnabled(true);

				mat4 relativeTransform = mat4();

				if (RagdollPoseFollowStrength > 0)
				{
					mat4 parentBone = GetBoneMatrix(data.parentBone);
					mat4 childBone = GetBoneMatrix(data.boneName);

					relativeTransform = inverse(parentBone) * childBone;
				}

				quat resultQuat = normalize(quat_cast(relativeTransform));
				
				// 1) Ensure no NaNs / infinities
				if (!std::isfinite(resultQuat.x) || !std::isfinite(resultQuat.y) ||
					!std::isfinite(resultQuat.z) || !std::isfinite(resultQuat.w))
				{
					hasInvalidTransform = true;
				}

				hitboxRelativePose[boneName] = resultQuat;

			}

			if (hasInvalidTransform == false)
			{
				for (auto relHitboxPos : hitboxRelativePose)
				{

					auto constraintIt = hitboxConstraints.find(relHitboxPos.first);
					if (constraintIt == hitboxConstraints.end() || constraintIt->second == nullptr) continue;

					Physics::UpdateSwingTwistMotor(constraintIt->second, relHitboxPos.second, RagdollPoseFollowStrength);
				}
			}


		}
		

		std::unordered_map<hashed_string, mat4> pose;

		

		for (Body* body : hitboxBodies)
		{

			const auto& boneName = Physics::GetBodyData(body)->hitboxName;

			if (inactiveHitboxes.contains(boneName)) continue;

			vec3 pos = FromPhysics(body->GetPosition());
			quat rot = FromPhysics(body->GetRotation());

			if (RagdollPoseFollowStrength > 0)
			{
				//Physics::Activate(body);
			}

			if (EngineMain::MainInstance->SimulatingGameTicks)
			{
				Physics::Deactivate(body);

				if (EngineMain::MainInstance->SimulatingPreciseGameTicks)
				{
					Physics::Activate(body);

				}

			}

			

			auto res = animator.currentPose.find(boneName);

			vec3 scale = defaultBoneScale[boneName];



			MathHelper::Transform boneTrans;

			boneTrans.Position = pos;
			boneTrans.RotationQuaternion = rot;
			boneTrans.Scale = scale;

			pose[boneName] = boneTrans.ToMatrix();


		}

		if (RagdollCorrection.enabled && RagdollCorrection.renderWithoutStretch && model != nullptr)
		{
			// Only the rotations come from the bodies (the root body gives its whole transform): a joint the physics pulled
			// apart does not stretch the drawn body.
			RefreshHitboxBindings();

			hashed_string rootBone;
			for (int index : bindingOrder)
			{
				const HitboxBinding& binding = hitboxBindings[index];
				if (binding.active && binding.parent < 0)
				{
					rootBone = hashed_string(Physics::GetBodyData(binding.body)->hitboxName);
					break;
				}
			}

			const mat4 toModel = inverse(GetWorldMatrix());
			std::unordered_map<hashed_string, quat> modelRotations;
			mat4 rootModel = mat4(1.0f);

			for (const auto& [bone, worldMatrix] : pose)
			{
				if (bone == rootBone)
					rootModel = toModel * worldMatrix;
				else
					modelRotations[bone] = AnimationPose::DecomposeBone(toModel * worldMatrix).rotation;
			}

			AnimationPose current = GetAnimationPoseRef();
			AnimationPose::SetModelRotationsInPlace(GetRootNode(), current, modelRotations, {}, rootBone, rootModel);
			PasteAnimationPose(current);
		}
		else
		{
			ApplyWorldSpaceBoneTransforms(pose);
		}

		return;
	}

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	RefreshHitboxBindings();

	// Simulated bodies are left to the physics; the kinematic ones then move with a velocity, which the joints of the
	// simulated ones feel.
	const bool simulated = HasSimulatedHitboxes();

	if (simulated && RagdollCorrection.enabled && Time::DeltaTimeF > 0.0f && !EngineMain::MainInstance->SimulatingGameTicks)
		CorrectRagdollBodies();

	mat4 world = GetWorldMatrix();

	// A mesh nobody sees may be placed only every few seconds: the move made since then took that long, not the one
	// frame just run.
	const float sincePlaced = static_cast<float>(Time::GameTime - hitboxesPlacedAt);
	const bool old = HitboxVelocitiesAreOld();
	const float moveTime = old ? sincePlaced : Time::DeltaTimeF;
	hitboxesPlacedAt = Time::GameTime;

	for (HitboxBinding& binding : hitboxBindings)
	{
		if (!binding.active || binding.mode != HitboxMode::Kinematic) continue;

		Body* body = binding.body;

		if (binding.constraint && binding.constraintInWorld)
			binding.constraint->SetEnabled(false);

		// GetBoneMatrix with the bone resolved; the decomposition of MathHelper::DecomposeMatrix without its Euler
		// angles (unused here).
		const mat4 boneMatrix = binding.boneId >= 0 ? boneTransforms[binding.boneId] * binding.inverseOffset : mat4();
		vec3 decomposedScale, decomposedTranslation, decomposedSkew;
		quat decomposedRotation;
		vec4 decomposedPerspective;
		MathHelper::Transform boneTrans;
		if (glm::detail::decomposeMod(world * boneMatrix, decomposedScale, decomposedRotation, decomposedTranslation, decomposedSkew, decomposedPerspective))
		{
			boneTrans.Position = decomposedTranslation;
			boneTrans.RotationQuaternion = decomposedRotation;
		}

		vec3 oldPos = FromPhysics(body->GetPosition());
		vec3 newPos = boneTrans.Position;

		quat oldRot = FromPhysics(body->GetRotation());
		quat newRot = boneTrans.RotationQuaternion;

		vec3 linearVelocity = (newPos - oldPos) / moveTime;

		quat deltaRot = newRot * glm::inverse(oldRot);
		deltaRot = glm::normalize(deltaRot);

		vec3 angularVelocity = (2.0f / moveTime) * vec3(deltaRot.x, deltaRot.y, deltaRot.z);

		binding.linearVelocity = linearVelocity;
		binding.angularVelocity = angularVelocity;

		// Placed frames ago it is put there at once: a move over one step would throw what hangs on it.
		if (simulated && !old && Time::DeltaTimeF > 0.0f)
			Physics::MoveKinematic(body, boneTrans.Position, boneTrans.RotationQuaternion);
		else
			Physics::SetBodyPositionAndRotationNoActivation(body, boneTrans.Position, boneTrans.RotationQuaternion);
	}

}

void SkeletalMesh::UpdateAnimationEvents()
{
	if (currentAnimationData == nullptr) return;

	float currentAnimationTime = GetAnimationTime();

	if (currentAnimationTime == oldAnimationEventTime) return;

	if (oldAnimationEventTime > currentAnimationTime)
	{
		oldAnimationEventTime = 0;
	}

	vector<AnimationEvent> pendingEvents;

	for (const auto& event : currentAnimationData->animationEvents)
	{
		if (event.time > oldAnimationEventTime && event.time <= currentAnimationTime)
		{
			pendingEvents.push_back(event);
		}
	}

	// Sort events from earliest to latest by time
	std::sort(pendingEvents.begin(), pendingEvents.end(), [](const AnimationEvent& a, const AnimationEvent& b) {
		return a.time < b.time;
		});

	// Push sorted events to the queue
	for (const auto& event : pendingEvents)
	{
		pendingAnimationEvents.push_back(event);
	}

	oldAnimationEventTime = currentAnimationTime;
}

vector<AnimationEvent> SkeletalMesh::PullAnimationEvents()
{
	vector<AnimationEvent> result = pendingAnimationEvents;
	pendingAnimationEvents.clear();
	return result;

}



void SkeletalMesh::ClearMetaDataCache()
{
	loaded_metas.clear();
}

void SkeletalMesh::SaveMetaToFile()
{
	if (model == nullptr) return;

	string metaFilePath = filePath + ".skmm";

	json jsonData = json(metaData);

	// Slots and montages are edited in Anim Studio; the mesh does not have them, so they stay as the file has them.
	{
		std::ifstream before(metaFilePath, std::ios::in | std::ios::binary);
		const json old = before ? json::parse(before, nullptr, false) : json();
		if (old.is_object())
			for (const char* key : { "slots", "montages" })
				if (old.contains(key)) jsonData[key] = old[key];
	}

	string content = jsonData.dump(4);

	try {
		auto parent = std::filesystem::path(metaFilePath).parent_path();
		if (!parent.empty() && !std::filesystem::exists(parent)) {
			std::filesystem::create_directories(parent);
		}
	}
	catch (const std::exception& e) {
		// log or throw
	}
	std::ofstream ofs(metaFilePath, std::ios::out 
		| std::ios::binary 
		| std::ios::trunc);
	if (!ofs) return;
	ofs.write(content.data(), content.size());

}

void SkeletalMesh::LoadMetaFromFile()
{
	if (model == nullptr) return;

	string metaFilePath = filePath + ".skmm";

	
	LoadMetaFromFile(metaFilePath);

}

void SkeletalMesh::LoadMetaFromFile(const std::string& path)
{

	if (invalid_meta_files.find(path) != invalid_meta_files.end())
	{
		return;
	}

	auto foundData = loaded_metas.find(path);

	SkeletalMeshMetaData data;

	if (foundData != loaded_metas.end())
	{
		data = foundData->second;
	}
	else
	{
		string file = AssetRegistry::ReadFileToString(path);

		if (file.size() < 3)
		{

			invalid_meta_files.insert(path);
			return;
		}


		json jsonData = json::parse(file);

		data = jsonData.get<SkeletalMeshMetaData>();

		loaded_metas[path] = data;

	}

	metaData = data;
	hitboxShapeBindingsDirty = true;
}

AnimationData* SkeletalMesh::GetAnimationDataFromName(std::string name)
{
	for (AnimationData& data : metaData.animations)
	{
		if (data.animationName == name)
		{
			return &data;
		}
	}

	metaData.animations.push_back(AnimationData{ name});
	return GetAnimationDataFromName(name);
}

void SkeletalMesh::SetAnimationState(const AnimationState& animationState)
{

	if (animationState.animationName != "")
	{
		PlayAnimation(animationState.animationName, animationState.looping, 0);
	}
	else
	{
		PasteAnimationPose(AnimationPose()); //setting to rest pose
	}

	animator.m_currTime = animationState.animationTime;


	if (animationState.looping == false && GetAnimationTime() >= GetAnimationDuration())
	{
		SetAnimationTime(GetAnimationDuration() - 0.0001f);
	}

	animator.UpdateAnimationPose();
	oldAnimationEventTime = animationState.oldAnimationEventTime;
	Update(0.0001);
	animator.m_playing = animationState.playing;

	PullAnimationEvents();

	InRagdoll = animationState.inRagdoll;

	if (InRagdoll)
	{

		StartRagdoll();
		for (auto hitboxBody : hitboxBodies)
		{


			Physics::SetLinearVelocity(hitboxBody, vec3());
			Physics::SetAngularVelocity(hitboxBody, vec3());

			string hitboxName = Physics::GetBodyData(hitboxBody)->hitboxName;

			auto posRes = animationState.ragdollHitboxPositions.find(hitboxName);
			auto rotRes = animationState.ragdollHitboxRotations.find(hitboxName);

			auto posVelRes = animationState.ragdollHitboxLinearVelocty.find(hitboxName);
			auto rotVelRes = animationState.ragdollHitboxAngularVelocty.find(hitboxName);

			if (posRes != animationState.ragdollHitboxPositions.end())
			{
				Physics::SetBodyPosition(hitboxBody, posRes->second);
			}

			if (rotRes != animationState.ragdollHitboxRotations.end())
			{
				Physics::SetBodyRotation(hitboxBody, rotRes->second);
			}

			if (posVelRes != animationState.ragdollHitboxLinearVelocty.end())
			{
				//Physics::SetLinearVelocity(hitboxBody, posVelRes->second);
			}

			if (rotVelRes != animationState.ragdollHitboxAngularVelocty.end())
			{
				//Physics::SetAngularVelocity(hitboxBody, rotVelRes->second);
			}


		}
	}

}

AnimationState SkeletalMesh::GetAnimationState()
{
	AnimationState animationState;

	animationState.looping = animator.Loop;
	animationState.animationName = animator.currentAnimationName;
	animationState.animationTime = animator.m_currTime;
	animationState.playing = animator.m_playing;
	animationState.oldAnimationEventTime = oldAnimationEventTime;

	unordered_map<string, vec3> hitboxPositions;
	unordered_map<string, quat> hitboxRotations;

	unordered_map<string, vec3> hitboxPositionsVel;
	unordered_map<string, vec3> hitboxRotationsVel;

	if (InRagdoll)
	{
		for (auto hitboxBody : hitboxBodies)
		{

			string hitboxName = Physics::GetBodyData(hitboxBody)->hitboxName;

			hitboxPositions[hitboxName] = FromPhysics(hitboxBody->GetPosition());
			hitboxRotations[hitboxName] = FromPhysics(hitboxBody->GetRotation());

			hitboxPositionsVel[hitboxName] = FromPhysics(hitboxBody->GetLinearVelocity());
			hitboxRotationsVel[hitboxName] = FromPhysics(hitboxBody->GetAngularVelocity());

		}
	}

	animationState.inRagdoll = InRagdoll;
	animationState.ragdollHitboxPositions = hitboxPositions;
	animationState.ragdollHitboxRotations = hitboxRotations;

	animationState.ragdollHitboxLinearVelocty = hitboxPositionsVel;
	animationState.ragdollHitboxAngularVelocty = hitboxRotationsVel;

	return animationState;
}
