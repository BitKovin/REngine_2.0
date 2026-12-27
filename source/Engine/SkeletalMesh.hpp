#pragma once


#include <vector>
#include <span>
#include <unordered_set>
#include <string>

#include "ShaderManager.h"

#include "IDrawMesh.h"

#include "VertexData.h"

#include "MathHelper.hpp"

#include "skinned_model.hpp"

#include "glm.h"

#include "model_animator.hpp"

#include "StaticMesh.h"

#include "Time.hpp"

#include "json.hpp"
#include "Helpers/JsonHelper.hpp"

#include "Physics.h"

#include "Cloth/BoneClothData.h"

#include "AnimStudio/ClipData.h"

#include <atomic>
#include <memory>
#include <shared_mutex>

using namespace std;

class BoneCloth;

struct AnimationPose 
{
	std::unordered_map<hashed_string, mat4> boneTransforms;

	roj::BoneNode* boneTreeRoot = nullptr;

	static AnimationPose Lerp(const AnimationPose& a,
		const AnimationPose& b, float progress);

	// Blends startBoneName's subtree from poseA toward poseB by progress. UseWorldSpaceRotation chooses the space the
	// start bone's rotation blends in, independent of progress: 0 = local (relative to poseA's parent chain),
	// 1 = world / mesh space (the start bone keeps poseB's model-space orientation at progress 1), between = a mix.
	static AnimationPose LayeredLerp(const hashed_string& startBoneName,
		roj::BoneNode* rootNode,
		const AnimationPose& poseA,
		const AnimationPose& poseB,
		float UseWorldSpaceRotation,
		float progress);

	// In-place forms of Lerp / LayeredLerp: the first pose becomes the result. They reuse its storage (no allocation
	// once it has the other pose's bones); the value forms build a new pose per call. A chain of blends into one pose
	// should use these.
	static void LerpInPlace(AnimationPose& a, const AnimationPose& b, float progress);
	static void LayeredLerpInPlace(const hashed_string& startBoneName,
		roj::BoneNode* rootNode,
		AnimationPose& poseA,
		const AnimationPose& poseB,
		float UseWorldSpaceRotation,
		float progress);

	// Additive poses (like Unreal's additive animations). MakeAdditive stores how `target` differs from `reference`;
	// ApplyAdditiveInPlace adds such a difference onto another pose.
	//   Local: each bone's local rotation turns by the clip's local turn (in its parent's space), translation and
	//          scale change by the clip's local change.
	//   Mesh:  rotations are added in mesh (model) space - a bone gets the model-space turn the clip gives it whatever
	//          the pose underneath does with its parents (an aim offset pitches the chest about the model's side axis
	//          even when the base pose leans; children the clip keeps still in mesh space stay still). Translation
	//          and scale stay local.
	// Bones that the target or the reference lacks get no difference: in Local space they keep their local values, in
	// Mesh space their model-space rotation (like every other bone without a turn of its own). Bones the pose lacks are
	// not added.
	enum class AdditiveSpace : uint8_t { Local, Mesh };

	// A bone transform split into translation, rotation and scale (no shear), and put back together - the form the
	// additive differences are made and applied in.
	struct BoneTRS
	{
		glm::vec3 translation = glm::vec3(0.0f);
		glm::vec3 scale = glm::vec3(1.0f);
		glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	};
	static BoneTRS DecomposeBone(const glm::mat4& m);
	static glm::mat4 ComposeBone(const BoneTRS& bone);

	// out = target relative to reference (written over out's storage).
	static void MakeAdditive(AnimationPose& out, roj::BoneNode* rootNode, const AnimationPose& reference,
		const AnimationPose& target, AdditiveSpace space);

	// Adds `additive` (from MakeAdditive with the same space) to the subtree of startBoneName - the start bone included,
	// the rest of the pose untouched - by weight (0 = nothing, 1 = the full difference).
	static void ApplyAdditiveInPlace(const hashed_string& startBoneName, roj::BoneNode* rootNode, AnimationPose& pose,
		const AnimationPose& additive, AdditiveSpace space, float weight);

	static AnimationPose ApplyFABRIK(
		const hashed_string& chainRootName,
		const hashed_string& endEffectorName,
		roj::BoneNode* rootNode,
		const AnimationPose& inputPose,
		const glm::vec3& targetPosition, // model space position
		const glm::quat& targetRotation, // model space rotation
		bool snapRotation = true,
		int maxIterations = 15,
		float tolerance = 0.001f);

	static glm::mat4 GetModelSpaceTransform(
		const hashed_string& boneName,
		roj::BoneNode* rootNode,
		const AnimationPose& pose);

	// Model-space matrix of every bone of the pose (bones the pose lacks use the identity, like GetModelSpaceTransform).
	static void GetModelSpaceTransforms(roj::BoneNode* rootNode, const AnimationPose& pose,
		std::unordered_map<hashed_string, glm::mat4>& out);

	// Turns upper (e.g. thigh) and middle (calf) so that end (foot) reaches targetPosition (model space), bending in the plane
	// the input pose bends in. End keeps its model-space rotation (a planted foot keeps its angle) unless endModelRotation is
	// given. weight 0..1. Does nothing when middle is not the skeleton child of upper or end not the child of middle.
	static void ApplyTwoBoneIKInPlace(roj::BoneNode* rootNode, AnimationPose& pose,
		const hashed_string& upper, const hashed_string& middle, const hashed_string& end,
		const glm::vec3& targetPosition, float weight, const glm::quat* endModelRotation = nullptr);

	// Sets the model-space rotation of the listed bones (slerped from the current one by weights[bone], 1 when missing),
	// keeping every bone's local translation and scale, so no bone gets longer. When rootBone is not empty, that bone gets
	// rootModelTransform as its whole model transform instead. Bones not listed keep their local transform and follow.
	static void SetModelRotationsInPlace(roj::BoneNode* rootNode, AnimationPose& pose,
		const std::unordered_map<hashed_string, glm::quat>& modelRotations,
		const std::unordered_map<hashed_string, float>& weights,
		const hashed_string& rootBone, const glm::mat4& rootModelTransform);

	void SetBoneTransform(hashed_string bone, mat4 transform)
	{
		boneTransforms[bone] = transform;
	}

	void SetBoneTransform(hashed_string bone, MathHelper::Transform transform)
	{
		boneTransforms[bone] = transform.ToMatrix();
	}

	void SetBoneTransformEuler(hashed_string bone, MathHelper::Transform transform)
	{
		boneTransforms[bone] = transform.ToMatrixEuler();
	}

	MathHelper::Transform GetBoneTransform(std::string bone)
	{
		auto res = boneTransforms.find(bone);
		if (res != boneTransforms.end())
		{
			return MathHelper::DecomposeMatrix(res->second);
		}

		return MathHelper::Transform();
	}


	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(AnimationPose, boneTransforms)

};

struct AnimationState
{
	bool playing = false;
	string animationName = "";
	float animationTime = 0;
	float oldAnimationEventTime = 0;
	bool looping = false;


	bool inRagdoll = false;
	std::unordered_map<string, vec3> ragdollHitboxPositions = {};
	std::unordered_map<string, quat> ragdollHitboxRotations = {};

	std::unordered_map<string, vec3> ragdollHitboxLinearVelocty = {};
	std::unordered_map<string, vec3> ragdollHitboxAngularVelocty = {};

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(AnimationState, playing, animationName, animationTime, oldAnimationEventTime,looping, 
		inRagdoll, ragdollHitboxPositions, ragdollHitboxRotations, ragdollHitboxLinearVelocty, ragdollHitboxAngularVelocty)

};

struct AnimationEvent
{
	string eventName;
	float time;
	string userData1;
	string userData2;
	string userData3;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(AnimationEvent, eventName, time, userData1, userData2, userData3)
};

struct AnimationData
{
	string animationName;
	vector<AnimationEvent> animationEvents;

	// Optional in the .skmm (AnimStudio/ClipData.h).
	vector<ClipRange> ranges;
	vector<FloatCurve> curves;
	vector<FootContact> contacts;
	ClipAdditive additive;

	// The lists that may be absent are written only when they hold something, so that saving does not add them.
	friend void to_json(nlohmann::json& j, const AnimationData& data)
	{
		j = { { "animationName", data.animationName }, { "animationEvents", data.animationEvents } };

		if (data.ranges.empty() == false) j["ranges"] = data.ranges;
		if (data.curves.empty() == false) j["curves"] = data.curves;
		if (data.contacts.empty() == false) j["contacts"] = data.contacts;
		if (data.additive.space.empty() == false) j["additive"] = data.additive;
	}

	friend void from_json(const nlohmann::json& j, AnimationData& data)
	{
		data.animationName = j.value("animationName", string());
		data.animationEvents = j.value("animationEvents", vector<AnimationEvent>());
		data.ranges = j.value("ranges", vector<ClipRange>());
		data.curves = j.value("curves", vector<FloatCurve>());
		data.contacts = j.value("contacts", vector<FootContact>());
		data.additive = j.value("additive", ClipAdditive());
	}
};

struct HitboxData
{
	string boneName = "";
	vec3 size = vec3(0.2);
	vec3 rotation = vec3(0);
	vec3 position = vec3(0);
	float damageMultiplier = 1;

	string parentBone = "";

	vec3 twistParameters = vec3();
	vec3 constraintRotation = vec3();

	float mass = 5;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(HitboxData, boneName, size, rotation, position, damageMultiplier, parentBone, twistParameters, constraintRotation, mass)
};

// Keeps a ragdoll in one piece and on its own side of the walls (SkeletalMesh::CorrectRagdollBodies). Off until a game
// turns it on.
struct RagdollCorrectionSettings
{
	bool enabled = false;
	float jointGapTolerance = 0.02f;   // m of joint separation that is left alone
	float gapPatience = 0.0f;          // s a gap under twice the tolerance may last before it is corrected
	float wallMargin = 0.03f;          // m kept between a corrected body and the wall
	bool fixTunnelling = true;         // a chain root went through a wall since its last good position
	bool fixLimbsThroughWalls = true;  // a body is on the other side of a wall from its joint
	bool fixStretch = true;            // a joint came apart
	bool renderWithoutStretch = true;  // the drawn ragdoll takes rotations from the bodies, lengths from the skeleton
	// A root that comes to rest this high over the ground is propped on its limbs (face down on its knees), which floor
	// grip alone can hold for good; it is pushed along the ground, away from the rest of the body, until it lies. 0: never.
	float proppedHeight = 0.0f;        // m
	float proppedPushSpeed = 1.0f;     // m/s
	// Folded legs can hold a knee up for good in a body lying on its back. The foot of such a leg is slid along the floor
	// down the body until the knee is below raisedKneeTarget, for 1.5 s at most and once in a fall. When both knees
	// are up the second foot starts 0.2 s after the first. 0: never.
	float raisedKneeHeight = 0.0f;     // m over the ground
	float raisedKneeTarget = 0.2f;     // m
	float raisedKneeSpeed = 0.75f;     // m/s
	// The hitboxes it looks at: the feet (left, right; their parents are the calves) and one high on the trunk.
	std::string leftFootBone = "foot_l";
	std::string rightFootBone = "foot_r";
	std::string chestBone = "spine_02";
};

// How a hitbox body of a standing mesh moves. Kinematic: with the animation. Powered: simulated, its joint motor pulls it
// towards a target pose. Limp: simulated, motor off.
enum class HitboxMode : uint8_t { Kinematic, Powered, Limp };

struct SkeletalMeshMetaData
{
	vector<HitboxData> hitboxes;
	vector<AnimationData> animations;
	vector<BoneClothData> cloth;   // simulated by PasteAnimationPoseWithCloth

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(SkeletalMeshMetaData, hitboxes, animations, cloth)


};

class Entity;

// Soft shadows of the mesh, a patch for every hitbox (Particle/SoftShadowSystem.h). The light volumes give their direction and
// their colour. They come on top of the shadows the mesh casts otherwise. Off unless a game switches them on for a mesh.
struct SoftShadowSettings
{
	bool enabled = false;

	float strength = 1.0f;
	float radiusScale = 1.0f;   // of a patch, 1 = one and a half times the half width of its hitbox
	float reach = 4.0f;         // metres along the light from a hitbox to the ground or the wall at which its patch is gone

	float detailDistance = 14.0f;   // metres from the camera up to which every hitbox has its patch; one for the whole mesh behind that
	float maxDistance = 40.0f;      // and where that one is gone
};

// The box of a hitbox where the pose has it, in the world.
struct HitboxShape
{
	vec3 center = vec3(0.0f);
	mat3 halfAxes = mat3(0.0f);   // from the center to the middle of three faces
};

class SkeletalMesh : public StaticMesh
{
private:

	roj::Animator animator;

	std::vector<mat4> boneTransforms;

	std::vector<mat4> finalizedBoneTransforms;

	// Per hitbox body (parallel to hitboxBodies): what UpdateHitboxes needs every frame, resolved once - the bone's
	// index and inverse offset, the constraint - and the body's last kinematic velocities (StartRagdoll hands them
	// over). Rebuilt when the hitboxes or the model change (RefreshHitboxBindings).
	struct HitboxBinding
	{
		Body* body = nullptr;
		int boneId = -1;                          // -1: the model lacks the bone (GetBoneMatrix's fallback)
		mat4 inverseOffset = mat4(1.0f);
		TwoBodyConstraint* constraint = nullptr;
		vec3 linearVelocity = vec3(0.0f);
		vec3 angularVelocity = vec3(0.0f);
		bool active = true;              // false: the body is out of the physics world (SetHitboxesActive)
		bool constraintInWorld = true;   // false: the constraint is out of the physics world
		int parent = -1;                  // the binding of the parent hitbox
		float halfThickness = 0.0f;       // the smallest half size of the box
		float apartFor = 0.0f;            // s its joint has stayed open past the gap tolerance
		float proppedFor = 0.0f;          // s a root has stayed propped up (RagdollCorrectionSettings::proppedHeight)
		float kneeUpFor = 0.0f;           // s a foot's knee has stayed up (RagdollCorrectionSettings::raisedKneeHeight)
		float kneeSlidFor = 0.0f;         // s since the foot began to be slid to bring it down; 0: not yet
		bool kneeSlideOver = false;       // its slide is done for this fall
		float kneePush = 0.0f;            // m/s given to it, raised while the joints let it move slower than asked
		float heldFriction = -1.0f;       // the floor friction taken from this leg part while it is slid
		quat restRelative = quat(1.0f, 0.0f, 0.0f, 0.0f);   // rotation relative to the parent in the rest pose
		vec3 lastGoodPosition = vec3(0.0f);   // the centre of mass of a root body when it last moved through no wall
		bool hasLastGood = false;
		HitboxMode mode = HitboxMode::Kinematic;
		quat motorTarget = quat(1.0f, 0.0f, 0.0f, 0.0f);   // the last SetHitboxMotor values
		float motorTorque = 0.0f;                          // N*m
		float motorFrequency = 20.0f;                      // Hz
		vec3 jointLimits = vec3(0.0f);                     // the .skmm twistParameters: twist min, max, swing cone (degrees)
	};
	std::vector<HitboxBinding> hitboxBindings;
	std::vector<int> bindingOrder;        // indices into hitboxBindings, every parent before its children
	// The bodies joined to each other on the two sides of the joint of hitboxBindings[joint] (the child).
	void SplitAtJoint(int joint, std::vector<Body*>& parentSide, std::vector<Body*>& childSide) const;
	double hitboxesPlacedAt = 0.0;        // game time of the last kinematic placement (UpdateHitboxes)

	// The velocities noted at a placement are news for the next frame only: a mesh nobody sees may have been placed
	// seconds ago, and what it did then says nothing about what it does now.
	bool HitboxVelocitiesAreOld() const;
	bool hitboxBindingsDirty = true;
	const roj::SkinnedModel* bindingModel = nullptr;
	uint64_t bindingModelGeneration = 0;

	void RefreshHitboxBindings();

	// Pulls the simulated bodies back through walls and back onto their joints (RagdollCorrection).
	void CorrectRagdollBodies();
	void PushProppedRoot(int index);
	void SlideRaisedKnees(float deltaTime);
	static void GiveBackFriction(HitboxBinding& binding);

	HitboxBinding* FindHitboxBinding(const hashed_string& bone);
	void ApplyHitboxMotor(const HitboxBinding& binding);

	// What GetHitboxShapes needs of every metaData.hitboxes entry whose bone the model has, resolved once.
	struct HitboxShapeBinding
	{
		hashed_string bone;
		int boneId = -1;
		mat4 inverseOffset = mat4(1.0f);
		vec3 center = vec3(0.0f);       // from the bone
		mat3 halfAxes = mat3(0.0f);
	};
	std::vector<HitboxShapeBinding> hitboxShapeBindings;
	bool hitboxShapeBindingsDirty = true;
	size_t hitboxShapeSourceCount = 0;
	const roj::SkinnedModel* hitboxShapeModel = nullptr;
	uint64_t hitboxShapeModelGeneration = 0;

	void RefreshHitboxShapeBindings();

	double blendStartTime = 0;
	double blendEndTime = 0;

	bool firstAnimation = true;

	vec3 oldRootMotionPos = vec3();
	vec3 oldRootMotionRot = vec3();

	float oldAnimTime = 0;

	quat rootMotionBasisQuat;

	float oldAnimationEventTime = 0;

	
	AnimationPose blendStartPose;


	std::unordered_map<hashed_string, TwoBodyConstraint*> hitboxConstraints;

	// Bones whose hitbox is turned off by SetHitboxesActive. Guarded by hitboxMutex.
	std::unordered_set<hashed_string> inactiveHitboxes;
	std::unordered_map<hashed_string, vec3> defaultBoneScale;

	std::recursive_mutex hitboxMutex;

	std::vector<AnimationEvent> pendingAnimationEvents;

	std::recursive_mutex animationsMutex;

	size_t m_lastSkeletonBoneCount = 0;

	// Bone cloth (metaData.cloth): built once the model's geometry is in, rebuilt when the model or the settings change.
	std::vector<std::unique_ptr<BoneCloth>> cloths;
	const roj::SkinnedModel* clothModel = nullptr;
	uint64_t clothModelGeneration = 0;
	uint64_t clothReloadSeen = 0;
	AnimationPose clothPose;   // the pose pasted with the strips simulated; its storage is kept between frames
	size_t clothPoseSourceSize = 0;   // bones of the pose clothPose was last started from

	static inline std::atomic<uint64_t> clothReloadGeneration{ 0 };

	void RefreshCloth();

protected:

	// Bones are now applied by SkeletalMeshDrawCommand::ApplyAdditionalShaderParams - not here anymore. Override StaticMesh::ApplyAdditionalShaderParams for custom (non-bone) params.

	static inline unordered_map<string, SkeletalMeshMetaData> loaded_metas;
	static inline set<string> invalid_meta_files;

	bool dirtyPose = true;

	AnimationPose lastPose;

	// Makes RebuildDrawCommands() produce SkeletalMeshDrawCommand instead of StaticMeshDrawCommand.
	std::shared_ptr<StaticMeshDrawCommand> CreateDrawCommand() override
	{
		return std::make_unique<SkeletalMeshDrawCommand>();
	}

	// (Re)builds boneTransforms/animator once bones are available, and
	// re-points every draw command's BoneMatrices - see StaticMesh::PreFinalize()
	// / RewireForCurrentModel() and the .cpp for why this needs to be idempotent.
	void OnAssetsReloaded() override;

	// The palette the draw commands read. Default: the finalized gameplay palette. Override to render with a modified one.
	virtual const std::vector<mat4>* GetRenderPalette() const { return &finalizedBoneTransforms; }

	// Finalized gameplay palette (FinalizeFrameData copy), for subclasses building their own render palette.
	const std::vector<mat4>& GetFinalizedSkinPalette() const { return finalizedBoneTransforms; }

public:

	// Skin palette (bind space -> model space), indexed by skin index. Game thread; valid after Update/PasteAnimationPose.
	const std::vector<mat4>& GetSkinPalette() const { return boneTransforms; }

	// Skin index (palette slot) of a bone, -1 if missing.
	int GetSkinIndex(const hashed_string& bone) const;

	// Skeleton index (position in model->skeleton, DFS pre-order) of a bone, INVALID_BONE_IDX if missing.
	uint16_t GetSkeletonIndex(const hashed_string& bone) const;

	const roj::SkinnedModel* GetSkinnedModel() const { return model; }

	// Turns the hitboxes of these bones off (out of the physics world, so they are neither hit nor simulated; their
	// constraints too) or back on. Works while animating and in ragdoll.
	void SetHitboxesActive(std::span<const hashed_string> bones, bool active);
	bool IsHitboxActive(const hashed_string& bone) const;

	string filePath = "";

	SkeletalMeshMetaData metaData;

	SoftShadowSettings softShadowSettings;

	AnimationData* currentAnimationData = nullptr;

	bool UpdatePose = true;
	bool UpdatePoseOnlyWhenRendered = false;

	bool InRagdoll = false;
	float RagdollPoseFollowStrength = 0;
	int CountJointMotorsOn();   // joints whose motor is driving them (the tests read it)

	RagdollCorrectionSettings RagdollCorrection;

	// Single hitboxes of a standing mesh turned into simulated bodies and back. Not saved: after a load all are kinematic.
	void SetHitboxMode(const hashed_string& bone, HitboxMode mode);   // ignored while InRagdoll
	HitboxMode GetHitboxMode(const hashed_string& bone) const;
	bool HasSimulatedHitboxes() const;
	// Motor of the joint where `bone` is the child: target = rotation relative to its hitbox parent's bone, max torque in N*m,
	// frequency of its spring in Hz (what hangs on the child makes the real one several times slower). In a ragdoll it works
	// on every joint; no torque turns it off.
	void SetHitboxMotor(const hashed_string& bone, const quat& targetRelative, float maxTorque, float frequency = 20.0f);

	// How a ragdoll of this mesh moves, set by StartRagdoll. The defaults leave the bodies and joints as they are made.
	float RagdollAngularDamping = -1.0f;   // of every body; negative: the hitbox bodies' own (Physics::HitBoxAngularDamping)
	// Friction of the joints, what stops a loose limb swinging: a share of the largest torque the weight hanging below the
	// joint can put on it, so it never holds a posture up.
	float RagdollJointFriction = 0.0f;
	// Damping of the joints of dead, knocked-down and limp bodies (per second; 0: none): each physics step takes the
	// share 1 - exp(-damping * dt) of the turning of a part relative to its parent, with equal and opposite impulses on
	// the two. The pair keeps its momentum and a body at rest is not touched.
	float RagdollJointDamping = 0.0f;

	// Applies RagdollJointDamping and RagdollCorrection.raisedKneeHeight of every mesh. Once before each physics step, on
	// the game thread.
	static void StepRagdolls(float deltaTime);
	// A knee is being brought down (RagdollCorrectionSettings::raisedKneeHeight), or is about to be.
	bool RaisedKneeSlidePending();

	// Solver iterations of the hitbox bodies and their joints. 0: the physics default. Set before CreateHitboxes.
	int RagdollVelocitySteps = 0;
	int RagdollPositionSteps = 0;

	bool UpdateRagdollPose = false;

	bool UsePrecomputedFrames = false;

	static inline int skelMeshes = 0;

	std::vector<Body*> hitboxBodies;

	// Both in the .cpp, where BoneCloth (owned through cloths) is a complete type.
	SkeletalMesh(Entity* owner);
	~SkeletalMesh();

	SkeletalMesh* AsSkeletalMesh() override { return this; }

	AnimationPose GetAnimationPose();
	const AnimationPose& GetAnimationPoseRef();

	void PasteAnimationPose(const AnimationPose& pose)
	{

		if (model == nullptr)
		{

			cerr << "model is null" << endl;

			return;
		}

		dirtyPose = true;

		animator.ApplyBonePoseArray(pose.boneTransforms);
		boneTransforms = animator.getBoneMatrices();
	}

	// Pastes `pose` with the bone cloth (metaData.cloth, see Cloth/BoneCloth.h) simulated on it. Call once a frame,
	// after this frame's Position/Rotation are set - the strips feel the mesh's movement from them - with the owner's
	// delta time (0 holds the strips, for hitstop). Without cloth it is PasteAnimationPose.
	void PasteAnimationPoseWithCloth(const AnimationPose& pose, float deltaTime);

	bool HasCloth() const { return !metaData.cloth.empty(); }

	// The cloth strips snap to the pose on the next paste (after a teleport or a cut).
	void ResetCloth();

	// Every skeletal mesh re-reads the cloth settings of its .skmm on its next PasteAnimationPoseWithCloth. Main thread.
	static void ReloadClothData();

	void ApplyWorldSpaceBoneTransforms(std::unordered_map<hashed_string, mat4>& pose);

	void PlayAnimation(std::string name, bool Loop = false, float interpIn = 0.12);
	void StopAnimation();

	std::string GetAnimationName();

	void SetAnimationPaused(bool value);

	bool GetAnimationPaused();

	bool IsCameraVisible();

	BoundingBox GetBoundingBox();

	bool IsInFrustrum(Frustum frustrum);

	LightVolPointData GetLightVolData();

	void FinalizeFrameData()
	{
		StaticMesh::FinalizeFrameData();
		finalizedBoneTransforms = boneTransforms;
	}

	MathHelper::Transform PullRootMotion();

	float GetBlendInProgress()
	{
		double currentTime = Time::GameTime;

		if (blendEndTime <= blendStartTime)
			return 1.0f; // Avoid division by zero or invalid range

		if (currentTime <= blendStartTime)
			return 0.0f;

		if (currentTime >= blendEndTime)
			return 1.0f;

		double progress = (currentTime - blendStartTime) / (blendEndTime - blendStartTime);
		return static_cast<float>(progress);
	}

	void PlayAnimation(float interpIn = 0.12)
	{

		if (model == nullptr) return;

		if (firstAnimation || animator.m_currAnim == nullptr)
		{
			interpIn = 0;
			blendStartTime = -1;
			blendEndTime = 0;
			firstAnimation = false;
		}

		if (interpIn > 0.01)
		{
			blendStartPose = GetAnimationPose();
			blendStartTime = Time::GameTime;
			blendEndTime = Time::GameTime + interpIn;
		}
		else
		{
			blendStartPose = GetAnimationPose();
			blendStartTime = Time::GameTime;
			blendEndTime = Time::GameTime - 1;
		}

		if (animator.m_currAnim == nullptr)
		{

			if (model->animations.size() > 0)
			{
				hashed_string name = model->animations.begin()->first;

				animator.set(name);
			}

		}

		animator.play();
	}

	bool IsAnimationPlaying();

	void Update(float timeScale = 1);

	void SetLooped(bool looped)
	{
		animator.Loop = looped;
	}

	bool GetLooped()
	{
		return animator.Loop;
	}

	float GetAnimationDuration();
	float GetAnimationTime();
	void SetAnimationTime(float time);

	roj::BoneNode* GetNodeFromName(const hashed_string& name);
	roj::BoneNode* GetRootNode();
	std::unordered_map<hashed_string, hashed_string>* GetNodeParentMap();

	void StartedRendering();

	// Lazy by default outside a level load - see StaticMesh::LoadFromFile().
	// Bones/animations ARE available when this returns for any requestedTier
	// != AssetLoadTier::None - AssetRegistry loads that part synchronously,
	// on this thread (see EnsureTierLazy/LoadLogicTierNow). Only geometry
	// (meshes/GPU buffers) is still missing unless requestedTier ==
	// AssetLoadTier::Visual/VisualImmediately (or we're inside a level
	// load); OnAssetsReloaded() runs from PreFinalize() once geometry lands.
	void LoadFromFile(string path, AssetLoadTier requestedTier = AssetLoadTier::Logic)
	{
		
		if (TexturesLocation == "")
		{
			TexturesLocation = path + "/";
		}

		// Also runs OnAssetsReloaded() below (via RewireForCurrentModel).
		StaticMesh::LoadFromFile(path, requestedTier);
		filePath = path;

		animator = roj::Animator(model);//double work sometimes, but fixes problem of changing model

		LoadMetaFromFile();
	}

	mat4 GetWorldMatrixNoOffsets();

	mat4 GetBoneMatrix(const string& boneName);

	mat4 GetBoneMatrixWorld(const string& boneName);

	float GetHitboxDamageMultiplier(string boneName);

	// The bone with a hitbox that is closest to a world point (empty when the mesh has no hitboxes), and where that bone is.
	string GetNearestHitboxBone(const vec3& worldPoint, vec3& outBonePosition);

	void StartRagdoll();
	void StopRagdoll();

	void ClearHitboxes();

	void CreateHitbox(Entity* owner, HitboxData data);

	void CreateHitboxes(Entity* owner);

	void ApplyImpulseToAllHitboxes(vec3 impulse, bool scaleWithMass = false);

	Constraint* GetConstraintByHitboxName(string name);

	Body* FindHitboxByName(string name);

	void UpdateHitboxes();

	// Replaces `out` with the boxes of the active hitboxes as the current pose (animated or ragdoll) has them. Works from the bones,
	// so the mesh needs no physics bodies. Game thread.
	void GetHitboxShapes(std::vector<HitboxShape>& out);

	void UpdateAnimationEvents();
	vector<AnimationEvent> PullAnimationEvents();

	void SaveMetaToFile();
	void LoadMetaFromFile();
	void LoadMetaFromFile(const std::string& path);

	static void ClearMetaDataCache();

	AnimationData* GetAnimationDataFromName(std::string name);

	void SetAnimationState(const AnimationState& animationState);



	AnimationState GetAnimationState();



};
