#include "JointLimits.h"

#include <algorithm>
#include <cmath>

#include "../MathHelper.hpp"
#include "BodyBuilder.h"

namespace AnimStudio
{
	glm::quat ConstraintFrame(const glm::vec3& constraintRotation)
	{
		// Physics::CreateRagdollConstraint: the twist axis is the rotated +Y, the plane axis the rotated +X.
		const glm::mat3 axes(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(1.0f, 0.0f, 0.0f));

		return MathHelper::GetRotationQuaternion(constraintRotation) * glm::quat_cast(axes);
	}

	void GetJointAxes(const ModelBone& bone, const BodyPart& part, glm::vec3& twist, glm::vec3& plane)
	{
		const glm::quat rotation = bone.rest.rotation * MathHelper::GetRotationQuaternion(part.data.constraintRotation);

		twist = rotation * glm::vec3(0.0f, 1.0f, 0.0f);
		plane = rotation * glm::vec3(1.0f, 0.0f, 0.0f);
	}

	void SetJointAxes(const ModelBone& bone, BodyPart& part, const glm::vec3& twist, const glm::vec3& plane)
	{
		const glm::quat toBone = glm::inverse(bone.rest.rotation);
		const glm::vec3 y = glm::normalize(toBone * twist);
		glm::vec3 x = toBone * plane;
		x = glm::normalize(x - y * glm::dot(x, y));

		const glm::vec3 angles = MathHelper::ToYawPitchRoll(glm::quat_cast(glm::mat3(x, y, glm::cross(x, y))));

		for (int i = 0; i < 3; ++i)
		{
			const float rounded = std::round(angles[i] * 1000.0f) / 1000.0f;
			part.data.constraintRotation[i] = rounded == 0.0f ? 0.0f : rounded;
		}
	}

	SwingTwist SplitSwingTwist(glm::quat rotation)
	{
		if (rotation.w < 0.0f) rotation = -rotation;

		SwingTwist result;
		glm::quat twist(1.0f, 0.0f, 0.0f, 0.0f);

		const float length = std::sqrt(rotation.w * rotation.w + rotation.x * rotation.x);
		if (length > 0.000001f)
		{
			twist = glm::quat(rotation.w / length, rotation.x / length, 0.0f, 0.0f);
			result.twist = glm::degrees(2.0f * std::atan2(twist.x, twist.w));
		}

		const glm::quat swing = rotation * glm::conjugate(twist);
		result.swing = glm::degrees(2.0f * std::atan2(std::sqrt(swing.y * swing.y + swing.z * swing.z), std::abs(swing.w)));

		return result;
	}

	std::vector<JointRange> MeasureJointRanges(AnimModel& model, const std::vector<BodyPart>& parts,
		const std::vector<std::string>& clips, float samplesPerSecond)
	{
		struct Joint
		{
			int child = -1;
			int parent = -1;
			glm::quat frame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			glm::quat restInverse = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			bool sampled = false;
			float worstTwist = 0.0f;
			JointRange range;
		};

		std::vector<Joint> joints;

		for (const BodyPart& part : parts)
		{
			Joint joint;
			joint.child = model.FindBone(part.data.boneName);
			joint.parent = part.data.parentBone.empty() ? -1 : model.FindBone(part.data.parentBone);
			if (joint.child < 0 || joint.parent < 0) continue;

			joint.frame = ConstraintFrame(part.data.constraintRotation);
			joint.restInverse = glm::inverse(glm::inverse(model.bones[joint.parent].rest.rotation) * model.bones[joint.child].rest.rotation);
			joint.range.bone = part.data.boneName;
			joints.push_back(joint);
		}

		std::vector<RigidTransform> pose;

		for (const std::string& clip : clips)
		{
			const float duration = model.ClipDuration(clip);
			const int count = std::max(1, static_cast<int>(std::ceil(duration * samplesPerSecond)));

			for (int i = 0; i <= count; ++i)
			{
				if (model.SamplePose(clip, duration * i / count, pose) == false) break;

				for (Joint& joint : joints)
				{
					const glm::quat relative = glm::inverse(pose[joint.parent].rotation) * pose[joint.child].rotation;
					const glm::quat turn = joint.restInverse * relative;
					const SwingTwist angles = SplitSwingTwist(glm::normalize(glm::inverse(joint.frame) * turn * joint.frame));

					JointRange& range = joint.range;
					if (joint.sampled == false)
					{
						range.twistMin = range.twistMax = angles.twist;
						joint.sampled = true;
					}

					range.twistMin = std::min(range.twistMin, angles.twist);
					range.twistMax = std::max(range.twistMax, angles.twist);

					if (std::abs(angles.twist) >= joint.worstTwist)
					{
						joint.worstTwist = std::abs(angles.twist);
						range.twistClip = clip;
					}
					if (angles.swing >= range.swing)
					{
						range.swing = angles.swing;
						range.swingClip = clip;
					}
				}
			}
		}

		std::vector<JointRange> result;
		for (const Joint& joint : joints)
			if (joint.sampled) result.push_back(joint.range);

		return result;
	}

	void ApplyLimitsFromClips(std::vector<BodyPart>& parts, const std::vector<JointRange>& ranges, float margin)
	{
		for (const JointRange& range : ranges)
		{
			const int index = FindPart(parts, range.bone);
			if (index < 0) continue;

			BodyPart& part = parts[index];

			// A hinge stays a hinge when the clips widen its swing, so what it is gets written down before the limits change.
			const JointKind kind = JointKindOf(part);
			const bool hinge = kind == JointKind::Hinge;
			const float swing = std::ceil(std::clamp(range.swing + margin, 0.0f, 180.0f));
			if (hinge) part.kind = kind;

			part.data.twistParameters.x = std::floor(std::clamp(std::min(range.twistMin - margin, 0.0f), -180.0f, 0.0f));
			part.data.twistParameters.y = std::ceil(std::clamp(std::max(range.twistMax + margin, 0.0f), 0.0f, 180.0f));
			part.data.twistParameters.z = hinge ? std::max(HingeSwing, swing) : swing;
		}
	}
}
