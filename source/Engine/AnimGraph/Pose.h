#pragma once

#include <compare>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../glm.h"
#include "../json.hpp"
#include "../SkeletalMesh.hpp"
#include "Notifies.h"

// The pose the anim graph works with, and the skeleton it belongs to. A pose is a flat array: one place per bone, relative
// to the parent bone, parents before children.

struct BoneTransform
{
	glm::vec3 position = glm::vec3(0.0f);
	glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	glm::vec3 scale = glm::vec3(1.0f);

	glm::mat4 ToMatrix() const;
	static BoneTransform FromMatrix(const glm::mat4& matrix);

	// `child` is relative to this one; the result is relative to what this one is relative to.
	BoneTransform operator*(const BoneTransform& child) const;
};

struct Pose;
class AnimSkeleton;

// How far the character moves and turns in a frame, counted from where it stands and faces before: what the bone "root"
// does in a montage. It goes along with a pose instead of that bone, which stays where the model was made with it, and
// whatever mixes the root bones of two poses mixes their motion by the same share.
struct RootMotion
{
	glm::vec3 move = glm::vec3(0.0f);                      // relative to the character
	glm::quat turn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	RootMotion operator*(const RootMotion& then) const;    // this one, and then the other
	RootMotion Times(float by) const;                      // the same pace for so many times as long
	RootMotion Mirrored() const;
	bool IsNone() const;

	static RootMotion Mix(const RootMotion& a, const RootMotion& b, float weight);   // 0 = a, 1 = b
};

// A whole pose, or an additive one: only how far a pose is from another. In Local its turns are counted from the parent
// bone, in Mesh from the character: what is added then points the same way whatever the pose below does. The space goes
// along with the pose, so whoever adds it cannot take the wrong one.
enum class PoseKind { Whole, Local, Mesh };

// What an additive clip is compared with.
enum class ClipBase { OwnFrame, OtherFrame, OtherClip, RestPose };

// How a clip of another model fits the bones of this one. They are matched by name. A bone keeps its own place and takes how
// far the clip moves it from the rest pose, as much larger or smaller as the bone itself is.
struct AnimClipFit
{
	struct Bone
	{
		int inModel = -1;                    // its number in the other model; -1 = that has none, it stays at rest
		glm::vec3 rest = glm::vec3(0.0f);    // its place there
		float size = 1.0f;
	};
	std::vector<Bone> bones;
	std::shared_ptr<const AnimSkeleton> of;  // the other model
};

// A clip the graph can use.
struct AnimClip
{
	std::string name;
	float length = 0.0f;   // seconds
	const roj::EvaluatableClip* source = nullptr;
	std::string from;                                // the model it is taken from; empty = the character's own
	std::shared_ptr<const AnimClipFit> fit;          // null = its own
	int there = -1;                                  // its number in the other model

	std::shared_ptr<const AnimMarks> marks;          // its events and ranges; null = it has none

	PoseKind kind = PoseKind::Whole;                 // set in the .skmm of its model
	ClipBase base = ClipBase::OwnFrame;
	int baseClip = -1;
	float baseTime = 0.0f;
	std::vector<BoneTransform> basePose;             // the frame it is compared with; empty = `baseClip` is played along
};

// A bone the model does not have. It hangs on `parent`, and every clip places it where `bone` is: what moves the bones after
// that no longer changes how it lies on its parent. Make Virtual Bone places it anew. An additive pose does not move it.
struct VirtualBone
{
	std::string name, parent, bone;
	auto operator<=>(const VirtualBone&) const = default;
};

// The bones of a model and the clips for it, by number. All characters with the same ones share it; it never changes.
class AnimSkeleton : public std::enable_shared_from_this<AnimSkeleton>
{
public:

	// Null when the model has no bones.
	static std::shared_ptr<const AnimSkeleton> Of(const std::string& modelPath);

	// With the clips of other models too. The model's own clip has the name when both have one; the other one is then called
	// after its file as well: "idle_mobster". That longer name always works.
	static std::shared_ptr<const AnimSkeleton> Of(const std::string& modelPath, const std::vector<std::string>& clipsFrom);

	// With virtual bones behind those of the model. One that hangs on a bone that is not there is left out, and so is a second one
	// of the same name.
	static std::shared_ptr<const AnimSkeleton> With(const std::shared_ptr<const AnimSkeleton>& skeleton, const std::vector<VirtualBone>& bones);

	std::string model;
	std::vector<std::string> names;
	std::vector<int> parents;           // -1 = no parent
	std::vector<int> inModel;           // the number of the bone in the model, which may have a second one of the same name
	std::vector<BoneTransform> rest;    // the model as it was made
	std::vector<VirtualBone> virtuals;  // the last ones of `names`
	int rootBone = -1;                  // "root", whose motion a montage gives to the character; -1 = there is none
	std::vector<AnimClip> clips;        // its own sorted by name, then those of the other models
	roj::BoneNode* tree = nullptr;      // for AnimationPose
	std::map<std::string, std::vector<FootContact>> contacts;   // by clip, those set by hand in the .skmm
	std::vector<std::string> slots;     // that montages can be played in, from the .skmm; those of the other models as well
	std::map<std::string, nlohmann::json> montages;             // by name, from there too; see Montage.h. The nearest model counts
	std::vector<std::string> mistakes;  // in what the .skmm says

	// What the .skmm would say, before it is saved. The next Of() has it; graphs that are loaded keep what they have.
	static void UseMeta(const std::string& modelPath, const nlohmann::json& meta);

	int FindBone(const std::string& name) const;   // -1 = there is none
	int FindClip(std::string_view name) const;
	int BoneCount() const { return static_cast<int>(names.size()); }
	int RealCount() const { return static_cast<int>(names.size() - virtuals.size()); }   // the bones of the model
	void PlaceVirtuals(Pose& pose) const;          // where a clip has them
	Pose Taken(const Pose& other) const;           // a pose of the same model that has other virtual bones
	int StepsBetween(int bone, int above) const;   // down the tree: 0 = the same bone, -1 = `bone` does not hang on `above`

	Pose RestPose() const;
	Pose NoDifference(PoseKind kind) const;               // an additive pose that changes nothing
	Pose Sample(int clip, float time, bool loop) const;   // as it was made: the same bones as SkeletalMesh::PlayAnimation shows
	Pose Play(int clip, float time, bool loop) const;     // as a graph gets it: the root stays at rest, and an additive clip gives an additive pose
	Pose From(const AnimationPose& pose) const;           // bones it lacks are at rest

	RootMotion RootMoved(int clip, float from, float to) const;   // between two times of a clip; backwards when `to` is earlier
	bool MovesRoot(int clip) const;

private:

	std::vector<hashed_string> keys;
	std::vector<int> startAt;                              // of every virtual bone, the number of its `bone`
	std::map<std::string, int, std::less<>> clipNumbers;   // by every name it can be called
	void FindBases();                                      // of the additive clips
	BoneTransform SampleBone(const AnimClip& clip, int bone, float time, float length, bool loop) const;   // in ticks of the clip
	void LockRoot(Pose& pose) const;
	friend struct Pose;
};

// Every pose brings the skeleton it is for: its bones by name and number, the tree they form, the rest pose. A node that
// gets a pose reads all of that from the pose, not from the graph.
struct Pose
{
	std::shared_ptr<const AnimSkeleton> skeleton;
	std::vector<BoneTransform> local;    // of an additive pose: how far each bone moves and turns, and how many times larger it gets
	PoseKind kind = PoseKind::Whole;
	RootMotion rootMotion;               // of this frame; an additive pose has none

	Pose() = default;
	explicit Pose(const AnimSkeleton& of);   // the bones are not set yet
	Pose(const Pose& other);
	Pose(Pose&& other) noexcept;
	Pose& operator=(const Pose& other);
	Pose& operator=(Pose&& other) noexcept;
	~Pose();   // hands its memory on to the next pose of this thread

	bool Empty() const { return local.empty(); }

	// A bone relative to the character. The bones below follow a change.
	BoneTransform GetModel(int bone) const;
	void SetModel(int bone, const BoneTransform& transform);

	void AllModel(std::vector<BoneTransform>& out) const;   // every bone relative to the character

	AnimationPose ToAnimationPose() const;
};

namespace Anim
{
	// 0 = a, 1 = b.
	Pose Blend(Pose a, const Pose& b, float weight);

	// Moves a pose towards another by a share for every bone.
	Pose BlendBones(Pose a, const Pose& b, const std::vector<float>& weights);

	// The same, but the rotations toward the character are blended, not those toward the parent bone: what a bone of `b`
	// points at stays, whatever the bones of `a` below it do.
	Pose BlendBonesInModel(Pose a, const Pose& b, const std::vector<float>& weights);

	// How far `pose` is from `base`; added to `base` it gives `pose` again.
	Pose MakeAdditive(Pose pose, const Pose& base, PoseKind space);

	// Adds an additive pose, `weight` of it. `shares`: how much of it each bone takes; null = all of it. A whole pose adds nothing.
	Pose ApplyAdditive(Pose pose, const Pose& additive, float weight = 1.0f, const std::vector<float>* shares = nullptr);

	// Left and right swapped. `others`: the bone on the other side for every bone, itself when there is none. The bones of
	// `keep` stay where they are on their parent.
	Pose Mirror(const Pose& pose, const std::vector<int>& others, const std::vector<bool>& keep);
	std::vector<int> OtherSides(const AnimSkeleton& skeleton);   // by the names: hand_l and hand_r, LeftHand and RightHand

	glm::quat Turn(float yaw, float pitch, float roll);   // degrees, as MathHelper::GetRotationQuaternion
}
