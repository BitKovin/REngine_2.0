#include "SkeletalMesh.hpp"
#include <shared_mutex>
#include <algorithm>
#include "Level.hpp"
#include "EngineMain.h"
#include "Logger.hpp"
#include "Cloth/BoneCloth.h"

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

void SkeletalMesh::StartRagdoll()
{

	InRagdoll = true;

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);
	RefreshHitboxBindings();

	for (const HitboxBinding& binding : hitboxBindings)
	{
		if (!binding.active) continue;

		Body* hitbox = binding.body;

		Physics::SetObjectLayer(hitbox, Layers::MOVING);   // simulated: collides with the world
		Physics::SetMotionType(hitbox, JPH::EMotionType::Dynamic);
		hitbox->SetMotionType(JPH::EMotionType::Dynamic);

		Physics::SetCollisionMask(hitbox,
			(BodyType::GroupCollisionTest | BodyType::HitBox) & ~BodyType::CharacterCapsule
		);

		const vec3 linearVel = binding.linearVelocity;
		const vec3 angularVel = binding.angularVelocity;

		if (binding.constraint != nullptr && binding.constraintInWorld)
		{
			binding.constraint->SetEnabled(true);
		}

		if (EngineMain::MainInstance->SimulatingGameTicks == false)
		{

			if (JPH::isfinite(ToPhysics(linearVel).LengthSq()) && JPH::isfinite(ToPhysics(angularVel).LengthSq()))
			{
				Physics::Activate(hitbox);
				Physics::SetLinearVelocity(hitbox, linearVel);
				Physics::SetAngularVelocity(hitbox, angularVel);
			}

		}


	}

}

void SkeletalMesh::StopRagdoll()
{
	InRagdoll = false;

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);
	RefreshHitboxBindings();

	// Inactive hitboxes get this state when they are turned back on (SetHitboxesActive).
	for (const HitboxBinding& binding : hitboxBindings)
	{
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
	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	Body* body = Physics::CreateHitBoxBody(owner, this, data.boneName, data.position, MathHelper::GetRotationQuaternion(data.rotation), data.size);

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

	animator.ApplyBonePoseArray(oldPose.boneTransforms); //restoring old pose just in case

	hitboxBindingsDirty = true;   // the constraints exist now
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
			}
		}
		binding.active = binding.active && !inactiveHitboxes.contains(boneName);
	}

	hitboxBindings = std::move(bindings);
	hitboxBindingsDirty = false;
	bindingModel = model;
	bindingModelGeneration = generation;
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
			binding.constraint->SetEnabled(InRagdoll);
			binding.constraintInWorld = true;
		}
	}
}

void SkeletalMesh::UpdateHitboxes()
{

	if (InRagdoll)
	{

		// hitboxMutex before animationsMutex, like CreateHitbox.
		std::lock_guard<std::recursive_mutex> hitboxLock(hitboxMutex);
		std::lock_guard<std::recursive_mutex> lock(animationsMutex);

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

		ApplyWorldSpaceBoneTransforms(pose);

		return;
	}

	std::lock_guard<std::recursive_mutex> lock(hitboxMutex);

	RefreshHitboxBindings();

	mat4 world = GetWorldMatrix();

	for (HitboxBinding& binding : hitboxBindings)
	{
		if (!binding.active) continue;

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

		vec3 linearVelocity = (newPos - oldPos) / Time::DeltaTimeF;

		quat deltaRot = newRot * glm::inverse(oldRot);
		deltaRot = glm::normalize(deltaRot);

		vec3 angularVelocity = (2.0f / Time::DeltaTimeF) * vec3(deltaRot.x, deltaRot.y, deltaRot.z);

		binding.linearVelocity = linearVelocity;
		binding.angularVelocity = angularVelocity;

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
