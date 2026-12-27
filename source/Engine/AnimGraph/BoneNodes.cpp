#include "BoneNodes.h"

#include <algorithm>
#include <cmath>

#include "../MathHelper.hpp"
#include "AnimInstance.h"

namespace
{
	double Rounded(float value) { return std::isfinite(value) ? std::round(value * 1000.0) / 1000.0 : 0.0; }

	// The turn that takes one direction to another, the short way.
	glm::quat Between(glm::vec3 from, glm::vec3 to)
	{
		const float a = glm::length(from), b = glm::length(to);
		if (a < 1e-6f || b < 1e-6f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		from /= a;
		to /= b;
		const float along = glm::dot(from, to);
		if (along < -0.99999f)
		{
			const glm::vec3 side = std::abs(from.x) < 0.9f ? glm::cross(from, glm::vec3(1, 0, 0)) : glm::cross(from, glm::vec3(0, 1, 0));
			return glm::angleAxis(glm::pi<float>(), glm::normalize(side));
		}
		const glm::vec3 axis = glm::cross(from, to);
		return glm::normalize(glm::quat(1.0f + along, axis.x, axis.y, axis.z));
	}

	BoneTransform WorldToCharacter(const AnimFrame& frame) { return BoneTransform::FromMatrix(glm::inverse(frame.world)); }
	glm::vec3 PointIn(const BoneTransform& space, const glm::vec3& point) { return space.position + space.rotation * (space.scale * point); }
}

// ---------------------------------------------------------------------------------------------------------------------
// Modify Bone

void ModifyBoneNode::Solve(Pose& changed, const AnimFrame& frame)
{
	const int number = bone.In(changed);
	if (number < 0) return;

	if (grow != BoneChange::Keep) changed.local[number].scale = grow == BoneChange::Add ? changed.local[number].scale * scale : scale;
	if (move == BoneChange::Keep && turn == BoneChange::Keep) return;

	BoneTransform own = changed.GetModel(number), of;      // of: whose axes these are, toward the character
	if (space == BoneSpace::Parent) of = changed.skeleton->parents[number] >= 0 ? changed.GetModel(changed.skeleton->parents[number]) : BoneTransform();
	else if (space == BoneSpace::Bone) of = own;
	else if (space == BoneSpace::World) of = WorldToCharacter(frame);

	if (move == BoneChange::Add) own.position += of.rotation * (of.scale * position);
	else if (move == BoneChange::Replace) own.position = PointIn(of, position);

	const glm::quat by = Anim::Turn(rotation.x, rotation.y, rotation.z);
	if (turn == BoneChange::Add) own.rotation = glm::normalize(of.rotation * by * glm::inverse(of.rotation) * own.rotation);
	else if (turn == BoneChange::Replace) own.rotation = glm::normalize(of.rotation * by);

	changed.SetModel(number, own);
}

// ---------------------------------------------------------------------------------------------------------------------
// Look At

void LookAtNode::Solve(Pose& changed, const AnimFrame& frame)
{
	const int eyes = bones.empty() ? -1 : bones.back().bone.In(changed);
	if (eyes < 0) return;

	const glm::vec3 point = space == PointSpace::World ? PointIn(WorldToCharacter(frame), target) : target;
	const glm::vec3 to = point - changed.GetModel(eyes).position;
	if (glm::length(to) > 0.01f)
	{
		const glm::vec3 ahead = MathHelper::GetForwardVector(glm::vec3(0.0f)), left = -MathHelper::GetRightVector(glm::vec3(0.0f));
		const float yaw = glm::degrees(std::atan2(glm::dot(to, left), glm::dot(to, ahead)));
		const float pitch = -glm::degrees(std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z)));
		const glm::vec3 wanted(std::clamp(yaw, -yawLimit, yawLimit), std::clamp(pitch, -pitchLimit, pitchLimit), 0.0f);
		const float step = speed * frame.deltaTime;
		turned = frame.restarted || speed <= 0.0f ? wanted : turned + glm::clamp(wanted - turned, glm::vec3(-step), glm::vec3(step));
	}
	TurnBones(changed, bones, turned, TurnAround::Character);
}

void LookAtNode::Describe(nlohmann::json& now) const
{
	BoneControlNode::Describe(now);
	now["Turned"] = { Rounded(turned.x), Rounded(turned.y) };
}

// ---------------------------------------------------------------------------------------------------------------------
// Two Bone IK

void TwoBoneIkNode::Bind(AnimLoader& load)
{
	const AnimSkeleton& skeleton = load.Skeleton();
	const int hand = skeleton.FindBone(bone.name), middle = hand >= 0 ? skeleton.parents[hand] : -1;
	if (hand >= 0 && (middle < 0 || skeleton.parents[middle] < 0)) load.Mistake("bone", "there are no two bones above \"" + bone.name + "\"");
	if (space == LimbTarget::Bone && targetBone.name.empty()) load.Mistake("targetBone", "it needs the bone that the point is counted from");
}

void TwoBoneIkNode::Solve(Pose& changed, const AnimFrame& frame)
{
	const std::vector<int>& parents = changed.skeleton->parents;
	const int hand = bone.In(changed), middle = hand >= 0 ? parents[hand] : -1, upper = middle >= 0 ? parents[middle] : -1;
	if (upper < 0) return;

	BoneTransform of;
	if (space == LimbTarget::World) of = WorldToCharacter(frame);
	else if (space == LimbTarget::Bone)
	{
		const int other = targetBone.In(changed);
		if (other < 0) return;
		of = changed.GetModel(other);
	}
	const glm::vec3 to = PointIn(of, target);

	BoneTransform a = changed.GetModel(upper), b = changed.GetModel(middle), c = changed.GetModel(hand);
	const glm::quat handBefore = c.rotation;
	const float first = glm::length(b.position - a.position), second = glm::length(c.position - b.position);
	if (first < 1e-5f || second < 1e-5f) return;

	// As far as the two bones reach. A little is left, so that the elbow keeps its side.
	const glm::vec3 way = to - a.position;
	const float asked = glm::length(way), far = std::clamp(asked, std::abs(first - second) + 1e-4f, (first + second) * 0.9995f);
	missing = std::max(0.0f, asked - (first + second));
	const glm::vec3 along = asked > 1e-5f ? way / asked : glm::normalize(c.position - a.position);

	// Which way the elbow goes: across the line from the shoulder to the hand.
	const glm::vec3 lineNow = glm::length(c.position - a.position) > 1e-5f ? glm::normalize(c.position - a.position) : along;
	glm::vec3 side = bend == LimbBend::TowardPoint ? toward - a.position : Between(lineNow, along) * (b.position - a.position);
	side -= along * glm::dot(side, along);
	if (glm::length(side) < 1e-4f)
	{
		side = b.rotation * glm::vec3(0, 0, 1);
		side -= along * glm::dot(side, along);
		if (glm::length(side) < 1e-4f) side = glm::cross(along, std::abs(along.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0));
	}
	side = glm::normalize(side);

	const float cosine = std::clamp((first * first + far * far - second * second) / (2.0f * first * far), -1.0f, 1.0f);
	const glm::vec3 elbow = a.position + (along * cosine + side * std::sqrt(1.0f - cosine * cosine)) * first;

	a.rotation = glm::normalize(Between(b.position - a.position, elbow - a.position) * a.rotation);
	changed.SetModel(upper, a);
	b = changed.GetModel(middle);
	c = changed.GetModel(hand);
	b.rotation = glm::normalize(Between(c.position - b.position, a.position + along * far - b.position) * b.rotation);
	changed.SetModel(middle, b);

	if (end == LimbEnd::FollowsLimb) return;
	c = changed.GetModel(hand);
	c.rotation = end == LimbEnd::KeepsRotation ? handBefore : glm::normalize(of.rotation * Anim::Turn(rotation.x, rotation.y, rotation.z));
	changed.SetModel(hand, c);
}

void TwoBoneIkNode::Describe(nlohmann::json& now) const
{
	BoneControlNode::Describe(now);
	now["Out of reach"] = Rounded(missing);
}

// ---------------------------------------------------------------------------------------------------------------------
// Virtual bones, Copy Bone

void MakeVirtualBoneNode::Bind(AnimLoader& load)
{
	const AnimSkeleton& skeleton = load.Skeleton();
	made.name.clear();
	if (bone.name.empty()) load.Mistake("bone", "it needs the bone that it is put on");
	if (parent.name.empty()) load.Mistake("parent", "it needs the bone that it moves with");
	if (name.empty()) return load.Mistake("name", "the virtual bone has no name");

	const int number = skeleton.FindBone(name), first = skeleton.RealCount();
	if (number >= 0 && number < first) return load.Mistake("name", "the model already has a bone \"" + name + "\"");
	if (number < 0) return;    // one of its bones is missing, which is told there
	const VirtualBone& known = skeleton.virtuals[number - first];
	if (known.parent != parent.name) return load.Mistake("parent", "\"" + name + "\" is made in another place too and moves with \"" + known.parent + "\" there");
	made.name = name;
}

Pose MakeVirtualBoneNode::Evaluate(const AnimFrame& frame)
{
	Pose changed = pose.Evaluate(frame);
	const int number = made.In(changed), at = bone.In(changed);
	if (number >= 0 && at >= 0) changed.SetModel(number, changed.GetModel(at));
	return changed;
}

void CopyBoneNode::Bind(AnimLoader& load)
{
	if (from.name.empty()) load.Mistake("from", "it needs the bone that is copied");
	if (bone.name.empty()) load.Mistake("bone", "it needs the bone that changes");
}

void CopyBoneNode::Solve(Pose& changed, const AnimFrame& frame)
{
	const int source = from.In(changed), number = bone.In(changed);
	if (source < 0 || number < 0) return;

	const bool inCharacter = space == CopySpace::Character;
	const BoneTransform other = inCharacter ? changed.GetModel(source) : changed.local[source];
	BoneTransform own = inCharacter ? changed.GetModel(number) : changed.local[number];
	if (position) own.position = other.position;
	if (rotation) own.rotation = other.rotation;
	if (scale) own.scale = other.scale;
	if (inCharacter) changed.SetModel(number, own);
	else changed.local[number] = own;
}

// ---------------------------------------------------------------------------------------------------------------------
// FABRIK: the joints are first pulled to the target from the tip on, then back to where the chain begins, until both fit.

void FabrikNode::Bind(AnimLoader& load)
{
	const AnimSkeleton& skeleton = load.Skeleton();
	if (tip.name.empty()) load.Mistake("tip", "it needs the bone that gets to the target");
	if (root.name.empty()) load.Mistake("root", "it needs the bone that the chain begins with");
	const int first = skeleton.FindBone(root.name), last = skeleton.FindBone(tip.name);
	if (first >= 0 && last >= 0 && skeleton.StepsBetween(last, first) < 1) load.Mistake("root", "\"" + root.name + "\" is not above \"" + tip.name + "\"");
	if (space != LimbTarget::Bone) return;

	const int other = skeleton.FindBone(targetBone.name);
	if (targetBone.name.empty()) load.Mistake("targetBone", "it needs the bone that the tip reaches for");
	else if (other >= 0 && first >= 0 && skeleton.StepsBetween(other, first) >= 1) load.Mistake("targetBone", "\"" + targetBone.name + "\" moves with the chain itself");
}

void FabrikNode::Solve(Pose& changed, const AnimFrame& frame)
{
	const std::vector<int>& parents = changed.skeleton->parents;
	const int first = root.In(changed), last = tip.In(changed);
	if (first < 0 || last < 0 || changed.skeleton->StepsBetween(last, first) < 1) return;

	BoneTransform of;
	if (space == LimbTarget::World) of = WorldToCharacter(frame);
	else if (space == LimbTarget::Bone)
	{
		const int other = targetBone.In(changed);
		if (other < 0) return;
		of = changed.GetModel(other);
	}
	const glm::vec3 to = PointIn(of, target);
	const glm::quat tipBefore = changed.GetModel(last).rotation;

	thread_local std::vector<int> chain;
	thread_local std::vector<glm::vec3> joints;
	thread_local std::vector<float> lengths;         // from a joint to the next one
	chain.clear();
	joints.clear();
	lengths.clear();
	for (int i = last; i != first; i = parents[i]) chain.push_back(i);
	chain.push_back(first);
	std::reverse(chain.begin(), chain.end());
	float whole = 0.0f;
	for (const int number : chain)
	{
		joints.push_back(changed.GetModel(number).position);
		if (joints.size() > 1) whole += lengths.emplace_back(glm::distance(joints[joints.size() - 2], joints.back()));
	}
	const size_t end = joints.size() - 1;
	if (whole < 1e-5f) return;

	const auto toward = [](const glm::vec3& from, const glm::vec3& at, float length)
	{
		const glm::vec3 way = at - from;
		const float now = glm::length(way);
		return now > 1e-6f ? from + way * (length / now) : from + glm::vec3(0.0f, length, 0.0f);
	};

	const glm::vec3 begin = joints[0];
	const float asked = glm::distance(begin, to);
	missing = std::max(0.0f, asked - whole);
	if (asked >= whole)
		for (size_t i = 0; i < end; ++i) joints[i + 1] = toward(joints[i], to, lengths[i]);
	else
	{
		// A chain that is straight toward the target would never bend.
		const glm::vec3 along = asked > 1e-5f ? (to - begin) / asked : glm::normalize(joints[end] - begin + glm::vec3(0.0f, 1e-5f, 0.0f));
		float bent = 0.0f;
		for (size_t i = 1; i <= end; ++i) bent = std::max(bent, glm::length((joints[i] - begin) - along * glm::dot(joints[i] - begin, along)));
		if (bent < whole * 1e-3f)
		{
			const glm::vec3 side = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
			for (size_t i = 1; i < end; ++i) joints[i] += side * (whole * 0.02f);
		}

		for (int step = 0; step < std::clamp(steps, 1, 200) && glm::distance(joints[end], to) > std::max(precision, 1e-5f); ++step)
		{
			joints[end] = to;
			for (size_t i = end; i-- > 0;) joints[i] = toward(joints[i + 1], joints[i], lengths[i]);
			joints[0] = begin;
			for (size_t i = 0; i < end; ++i) joints[i + 1] = toward(joints[i], joints[i + 1], lengths[i]);
		}
	}

	for (size_t i = 0; i < end; ++i)
	{
		BoneTransform bone = changed.GetModel(chain[i]);
		bone.rotation = glm::normalize(Between(changed.GetModel(chain[i + 1]).position - bone.position, joints[i + 1] - bone.position) * bone.rotation);
		changed.SetModel(chain[i], bone);
	}

	if (this->end == LimbEnd::FollowsLimb) return;
	BoneTransform hand = changed.GetModel(last);
	hand.rotation = this->end == LimbEnd::KeepsRotation ? tipBefore : glm::normalize(of.rotation * Anim::Turn(rotation.x, rotation.y, rotation.z));
	changed.SetModel(last, hand);
}

void FabrikNode::Describe(nlohmann::json& now) const
{
	BoneControlNode::Describe(now);
	now["Out of reach"] = Rounded(missing);
}

// ---------------------------------------------------------------------------------------------------------------------
// Mirror

void MirrorNode::Update(const AnimUpdate& u)
{
	const int wanted = on ? 1 : 0;
	if (shown >= 0 && shown != wanted) smoother.Start(change);
	shown = wanted;
	pose.Update(u.Mirrored(on));
}

Pose MirrorNode::Evaluate(const AnimFrame& frame)
{
	Pose result = pose.Evaluate(frame);
	if (shown == 1)
	{
		if (of != result.skeleton.get())
		{
			of = result.skeleton.get();
			others = Anim::OtherSides(*of);
			kept.assign(of->names.size(), false);
			for (const KeptBone& each : keep)
				if (const int number = each.bone.In(result); number >= 0) kept[number] = true;
		}
		result = Anim::Mirror(result, others, kept);
	}
	return smoother.Apply(std::move(result), frame);
}

void MirrorNode::Describe(nlohmann::json& now) const
{
	now["Mirrored"] = shown == 1;
}
