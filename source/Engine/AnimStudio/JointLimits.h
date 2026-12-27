#pragma once

#include "AnimModel.h"
#include "MetaDocument.h"

// The joint of a part in the terms the physics constraint has (Physics::CreateRagdollConstraint): a twist about the
// axis the constraint turns the child's +Y into, between two limits, and a swing of that axis inside a cone, both
// measured from the rest pose.

namespace AnimStudio
{
	// The constraint's own frame in the child bone's space: X is the twist axis, Z the plane axis.
	glm::quat ConstraintFrame(const glm::vec3& constraintRotation);

	// The axes in model space with the model at rest.
	void GetJointAxes(const ModelBone& bone, const BodyPart& part, glm::vec3& twist, glm::vec3& plane);
	void SetJointAxes(const ModelBone& bone, BodyPart& part, const glm::vec3& twist, const glm::vec3& plane);

	struct SwingTwist
	{
		float twist = 0.0f;   // degrees, -180..180
		float swing = 0.0f;   // degrees, 0..180
	};

	// A rotation in constraint space split as the constraint does it: swing after twist.
	SwingTwist SplitSwingTwist(glm::quat rotation);

	struct JointRange
	{
		std::string bone;
		float twistMin = 0.0f;
		float twistMax = 0.0f;
		float swing = 0.0f;
		std::string twistClip;   // the clip that goes farthest from rest, for messages
		std::string swingClip;
	};

	// For every part with a parent the range that the clips turn its joint through.
	std::vector<JointRange> MeasureJointRanges(AnimModel& model, const std::vector<BodyPart>& parts,
		const std::vector<std::string>& clips, float samplesPerSecond = 30.0f);

	// Takes the measured ranges plus a margin as the limits. The rest pose stays inside them. A hinge stays a hinge:
	// its swing is what the clips use and at least HingeSwing.
	void ApplyLimitsFromClips(std::vector<BodyPart>& parts, const std::vector<JointRange>& ranges, float margin = 5.0f);
}
