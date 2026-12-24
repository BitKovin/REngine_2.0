#pragma once

#include "Nodes.h"

// Nodes that change a few bones of a pose, beside Turn Chain (Nodes.h), and Mirror, which changes all of them.

ANIM_ENUM(BoneChange, Keep, Add, Replace);
ANIM_ENUM(BoneSpace, Character, Parent, Bone, World);

struct ModifyBoneNode : BoneControlNode
{
	ANIM_NODE(ModifyBoneNode, "Modify Bone", "Bones", "Moves, turns or scales one bone");

	ANIM_SETTING(BoneRef, bone, "Which bone", Group{ "Bone" });
	ANIM_SETTING(BoneSpace, space, "Whose axes the values are counted in", Group{ "Bone" }) = BoneSpace::Character;
	ANIM_PIN(glm::vec3, position, "x, y, z in metres", Group{ "Position" }) = glm::vec3(0.0f);
	ANIM_SETTING(BoneChange, move, "Keep: the position is not changed. Add: moved by this much. Replace: put there", Label{ "Change" }, Group{ "Position" }) = BoneChange::Keep;
	ANIM_PIN(glm::vec3, rotation, "Yaw, pitch, roll", Group{ "Rotation" }, Unit{ "deg" }) = glm::vec3(0.0f);
	ANIM_SETTING(BoneChange, turn, "Keep: the rotation is not changed. Add: turned by this much. Replace: turned to this", Label{ "Change" }, Group{ "Rotation" }) = BoneChange::Add;
	ANIM_PIN(glm::vec3, scale, "Along the bone's own axes", Group{ "Scale" }, InPanel{}) = glm::vec3(1.0f);
	ANIM_SETTING(BoneChange, grow, "Keep: the scale is not changed. Add: this many times larger. Replace: this large", Label{ "Change" }, Group{ "Scale" }) = BoneChange::Keep;

	void Solve(Pose& changed, const AnimFrame& frame) override;
};

ANIM_ENUM(PointSpace, Character, World);

struct LookAtNode : BoneControlNode
{
	ANIM_NODE(LookAtNode, "Look At", "Bones", "Turns a few bones toward a point, each by its share: the head to a noise");

	ANIM_PIN(glm::vec3, target, "The point", Group{ "Target" }) = glm::vec3(0.0f, 1.6f, 2.0f);
	ANIM_SETTING(PointSpace, space, "Whether the point is counted from the character or from the world", Label{ "Counted from" }, Group{ "Target" }) = PointSpace::World;
	ANIM_SETTING(std::vector<TurnBone>, bones, "The last one looks from where it is. The shares together are 1", Group{ "Bones" });
	ANIM_SETTING(float, yawLimit, "The most it turns to a side", Label{ "Yaw" }, Group{ "Limits" }, Unit{ "deg" }) = 80.0f;
	ANIM_SETTING(float, pitchLimit, "The most it turns up or down", Label{ "Pitch" }, Group{ "Limits" }, Unit{ "deg" }) = 50.0f;
	ANIM_PIN(float, speed, "How fast it may turn. 0: at once", Group{ "Limits" }, Unit{ "deg/s" }, InPanel{}) = 240.0f;

	void Solve(Pose& changed, const AnimFrame& frame) override;
	void Describe(nlohmann::json& now) const override;

private:

	glm::vec3 turned = glm::vec3(0.0f);
};

ANIM_ENUM(LimbTarget, Character, World, Bone);
ANIM_ENUM(LimbBend, AsItIs, TowardPoint);
ANIM_ENUM(LimbEnd, KeepsRotation, FollowsLimb, AsTarget);

struct TwoBoneIkNode : BoneControlNode
{
	ANIM_NODE(TwoBoneIkNode, "Two Bone IK", "Bones", "Puts a hand or a foot on a point; the two bones above it bend to reach it");

	ANIM_SETTING(BoneRef, bone, "The hand or foot. The two bones above it bend", Group{ "Limb" });
	ANIM_SETTING(LimbEnd, end, "Keeps rotation: the hand points where it did. Follows limb: it turns with the arm. As target: like the target bone, turned by Rotation", Label{ "Hand" }, Group{ "Limb" }) = LimbEnd::KeepsRotation;
	ANIM_SETTING(LimbTarget, space, "What the point is counted from. Bone: from another bone, the left hand on the weapon", Label{ "Counted from" }, Group{ "Target" }) = LimbTarget::Character;
	ANIM_SETTING(BoneRef, targetBone, "The bone it is counted from", Label{ "Bone" }, Group{ "Target" }, ShowIf{ "space", "Bone" });
	ANIM_PIN(glm::vec3, target, "The point", Group{ "Target" }) = glm::vec3(0.0f);
	ANIM_PIN(glm::vec3, rotation, "Yaw, pitch, roll of the hand", Group{ "Target" }, Unit{ "deg" }, InPanel{}, ShowIf{ "end", "AsTarget" }) = glm::vec3(0.0f);
	ANIM_SETTING(LimbBend, bend, "As it is: the elbow stays on the side it is on", Group{ "Elbow" }) = LimbBend::AsItIs;
	ANIM_PIN(glm::vec3, toward, "The point the elbow or knee points to, from the character", Group{ "Elbow" }, InPanel{}, ShowIf{ "bend", "TowardPoint" }) = glm::vec3(0.0f);

	void Bind(AnimLoader& load) override;
	void Solve(Pose& changed, const AnimFrame& frame) override;
	void Describe(nlohmann::json& now) const override;

private:

	float missing = 0.0f;    // metres it could not reach
};

// A bone the model does not have, as in Unreal: it is put where a bone is now, and from here on it goes along with another one.
// Every clip has it already, placed the same way (VirtualBone in Pose.h).
struct MakeVirtualBoneNode : AnimNode
{
	ANIM_NODE(MakeVirtualBoneNode, "Make Virtual Bone", "Bones", "A new bone where one is now, that moves with another: where the left hand holds the weapon in the right one");

	ANIM_POSE_IN(pose, "The pose", Whole{});
	ANIM_SETTING(std::string, name, "What other nodes call it", Group{ "Virtual bone" });
	ANIM_SETTING(BoneRef, bone, "It is put where this bone is: the left hand", Label{ "Starts at" }, Group{ "Virtual bone" });
	ANIM_SETTING(BoneRef, parent, "It moves with this bone from here on: the right hand", Label{ "Moves with" }, Group{ "Virtual bone" });

	void Bind(AnimLoader& load) override;
	void Update(const AnimUpdate& u) override { pose.Update(u); }
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return pose.TimeLeft(); }

private:

	BoneRef made;
};

ANIM_ENUM(CopySpace, Character, Parent);

struct CopyBoneNode : BoneControlNode
{
	ANIM_NODE(CopyBoneNode, "Copy Bone", "Bones", "Puts a bone where another one is, a virtual one too");

	ANIM_SETTING(BoneRef, from, "The bone that is copied", Label{ "From" }, Group{ "Copy" });
	ANIM_SETTING(BoneRef, bone, "The bone that changes", Label{ "To" }, Group{ "Copy" });
	ANIM_SETTING(CopySpace, space, "Character: it gets to the same place. Parent: it lies on its parent as the other one on its own", Label{ "Counted from" }, Group{ "Copy" }) = CopySpace::Character;
	ANIM_SETTING(bool, position, "Copy the position", Group{ "Copy" }) = true;
	ANIM_SETTING(bool, rotation, "Copy the rotation", Group{ "Copy" }) = true;
	ANIM_SETTING(bool, scale, "Copy the scale", Group{ "Copy" }) = false;

	void Bind(AnimLoader& load) override;
	void Solve(Pose& changed, const AnimFrame& frame) override;
};

struct FabrikNode : BoneControlNode
{
	ANIM_NODE(FabrikNode, "FABRIK", "Bones", "Bends a chain of any length so that its tip reaches a bone or a point: an arm to a virtual bone");

	ANIM_SETTING(BoneRef, tip, "The last bone, that gets to the target: the hand", Group{ "Chain" });
	ANIM_SETTING(BoneRef, root, "The first bone that turns: the upper arm. All between the two bend", Group{ "Chain" });
	ANIM_SETTING(LimbEnd, end, "As target: the tip turns like the target. Keeps rotation: it points where it did. Follows limb: it turns with the chain", Label{ "Tip rotation" }, Group{ "Chain" }) = LimbEnd::AsTarget;
	ANIM_SETTING(LimbTarget, space, "What the point is counted from. Bone: from a bone, a virtual one too", Label{ "Counted from" }, Group{ "Target" }) = LimbTarget::Bone;
	ANIM_SETTING(BoneRef, targetBone, "The bone it reaches for", Label{ "Bone" }, Group{ "Target" }, ShowIf{ "space", "Bone" });
	ANIM_PIN(glm::vec3, target, "The point, from the bone when there is one", Label{ "Offset" }, Group{ "Target" }, InPanel{}) = glm::vec3(0.0f);
	ANIM_PIN(glm::vec3, rotation, "Yaw, pitch, roll of the tip, from the target", Group{ "Target" }, Unit{ "deg" }, InPanel{}, ShowIf{ "end", "AsTarget" }) = glm::vec3(0.0f);
	ANIM_SETTING(float, precision, "It is near enough then", Group{ "Solver" }, Unit{ "m" }) = 0.001f;
	ANIM_SETTING(int, steps, "It stops after this many tries", Label{ "Most steps" }, Group{ "Solver" }) = 20;

	void Bind(AnimLoader& load) override;
	void Solve(Pose& changed, const AnimFrame& frame) override;
	void Describe(nlohmann::json& now) const override;

private:

	float missing = 0.0f;    // metres it could not reach
};

struct KeptBone
{
	ANIM_STRUCT(KeptBone);

	ANIM_SETTING(BoneRef, bone, "Stays as it is on its parent");
};

struct MirrorNode : AnimNode
{
	ANIM_NODE(MirrorNode, "Mirror", "Bones", "Left and right swapped. The two sides are found by the names of the bones");

	ANIM_POSE_IN(pose, "The pose", Whole{});
	ANIM_PIN(bool, on, "Whether it is mirrored", Label{ "Mirror" }, Group{ "Mirror" }) = true;
	ANIM_SETTING(float, change, "How long it takes to change over", Label{ "Change" }, Group{ "Mirror" }, Unit{ "s" }) = 0.2f;
	ANIM_SETTING(std::vector<KeptBone>, keep, "Bones that stay as they are on their parent: a weapon in the hand", Label{ "Keep" }, Group{ "Bones" });

	ANIM_STATE(int, shown) = -1;
	PoseSmoother smoother;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return pose.TimeLeft(); }
	void Describe(nlohmann::json& now) const override;

private:

	const AnimSkeleton* of = nullptr;    // whose sides these are
	std::vector<int> others;
	std::vector<bool> kept;
};
