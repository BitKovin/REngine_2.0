#pragma once

#include <algorithm>

#include "Pose.h"

struct AnimFrame;

// Owned by a node that switches poses. Start() on the switch, Apply() on every result: the old motion runs on and dies out
// like a damped spring while the new pose takes over. Only the new pose has to be evaluated.
class PoseSmoother
{
public:

	// `boneSpeeds`: how much faster (above 1) or slower than `blendTime` each bone changes over; null = all the same.
	void Start(float blendTime, const std::vector<float>* boneSpeeds = nullptr);

	Pose Apply(Pose pose, const AnimFrame& frame);

	bool IsBlending() const { return step != Step::Idle; }
	float Progress() const { return IsBlending() && seconds > 0.0f ? std::min(1.0f, time / seconds) : 1.0f; }

private:

	enum class Step { Idle, Switched, FirstBlend, Blending };

	struct Gap
	{
		glm::vec3 turn{ 0.0f }, turnSpeed{ 0.0f };   // rotation vectors, radians
		glm::vec3 move{ 0.0f }, moveSpeed{ 0.0f };
		glm::vec3 grow{ 0.0f };
	};

	void ContinueOldMotion(Pose& pose, float dt);
	void CloseGap(Pose& pose, float dt);

	std::vector<BoneTransform> last, before, firstNew;
	std::vector<Gap> gaps;
	std::vector<float> speeds;
	float lastDelta = 0.0f;   // the time between `before` and `last`
	float seconds = 0.0f, time = 0.0f, longest = 0.0f;
	Step step = Step::Idle;
	PoseKind kind = PoseKind::Whole;
};
