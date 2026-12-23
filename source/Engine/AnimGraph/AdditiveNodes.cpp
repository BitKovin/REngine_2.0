#include "AdditiveNodes.h"

#include <algorithm>
#include <cmath>

#include "AnimInstance.h"

Pose MakeAdditiveNode::Evaluate(const AnimFrame& frame)
{
	return Anim::MakeAdditive(pose.Evaluate(frame), base.Evaluate(frame), space == AdditiveSpace::Mesh ? PoseKind::Mesh : PoseKind::Local);
}

void ApplyAdditiveNode::Update(const AnimUpdate& u)
{
	const float asked = std::clamp(weight, 0.0f, 1.0f);
	shown = shown < 0.0f ? asked : Anim::Fade(shown, asked, fade, u.deltaTime);
	base.Update(u);
	if (shown > 0.0f) additive.Update(u.Weighted(shown));
}

Pose ApplyAdditiveNode::Evaluate(const AnimFrame& frame)
{
	Pose result = base.Evaluate(frame);
	if (shown <= 0.0f || additive.node == nullptr)
	{
		cover.Forget();
		return result;
	}

	const Pose change = additive.Evaluate(frame);
	added = change.kind;
	if (mask.index < 0 && branches.empty() && cover.Covers().empty()) return Anim::ApplyAdditive(std::move(result), change, shown);

	const std::vector<float>& shares = cover.Get(result, branches, mask.index, 1.0f, fade, frame);
	return Anim::ApplyAdditive(std::move(result), change, shown, &shares);
}

void ApplyAdditiveNode::Describe(nlohmann::json& now) const
{
	now["Added"] = std::round(std::max(0.0f, shown) * 1000.0f) / 1000.0f;
	if (added != PoseKind::Whole) now["Space"] = added == PoseKind::Mesh ? "Mesh" : "Local";
}
