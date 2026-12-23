#pragma once

#include "Nodes.h"

// Additive poses: how far one pose is from another, taken apart and put onto something else. The clip nodes give one by
// themselves when the clip is additive (the .skmm of its model says so, with what it is compared with).

ANIM_ENUM(AdditiveSpace, Local, Mesh);

struct MakeAdditiveNode : AnimNode
{
	ANIM_NODE(MakeAdditiveNode, "Make Additive", "Additive", "How far a pose is from a base pose, to be added to another one");

	ANIM_POSE_IN(pose, "The pose", Whole{});
	ANIM_POSE_IN(base, "What it is compared with: one moment of the same clip or of another one (Evaluate Clip), an idle, the rest pose", Label{ "Base pose" }, Whole{});
	ANIM_SETTING(AdditiveSpace, space, "Local: turns are counted from the parent bone, right for breathing or a recoil. Mesh: from the character, so an aim points where it should whatever the body does", Group{ "Additive" }) = AdditiveSpace::Local;

	void Update(const AnimUpdate& u) override { pose.Update(u); base.Update(u); }
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds&) const override { return space == AdditiveSpace::Mesh ? PoseKind::Mesh : PoseKind::Local; }
	float TimeLeft() const override { return pose.TimeLeft(); }
};

struct ApplyAdditiveNode : AnimNode
{
	ANIM_NODE(ApplyAdditiveNode, "Apply Additive", "Additive", "Adds an additive pose to a pose, in the space it was made in");

	ANIM_POSE_IN(base, "What it is added to", Label{ "Base" }, Whole{});
	ANIM_POSE_IN(additive, "From Make Additive, or an additive clip or blend space", Additive{});
	ANIM_PIN(float, weight, "How much of it is added. A yes or no fits too", Group{ "Additive" }, Range{ 0.0f, 1.0f }) = 1.0f;
	ANIM_SETTING(float, fade, "How long weight and mask take to change", Group{ "Additive" }, Unit{ "s" }) = 0.2f;
	ANIM_PIN(MaskRef, mask, "Only on the bones of this mask of the skeleton's file", Group{ "Bones" }, InPanel{});
	ANIM_SETTING(std::vector<BoneBranch>, branches, "Bones it is added to, each with all that hangs on it. With neither these nor a mask it is every bone", Label{ "Branches" }, Group{ "Bones" });

	float shown = -1.0f;
	BoneCover cover;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds&) const override { return PoseKind::Whole; }
	float TimeLeft() const override { return base.TimeLeft(); }
	void Describe(nlohmann::json& now) const override;

private:

	PoseKind added = PoseKind::Whole;
};
