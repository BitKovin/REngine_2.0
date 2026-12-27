#pragma once

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#include "../AnimGraph/Pose.h"

// What the checks of the anim graph share.

namespace AnimStudio
{
	inline std::string Text(const char* format, ...)
	{
		char buffer[2048];
		va_list args;
		va_start(args, format);
		std::vsnprintf(buffer, sizeof(buffer), format, args);
		va_end(args);
		return buffer;
	}

	inline float DegreesBetween(const glm::quat& a, const glm::quat& b)
	{
		return glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(glm::dot(a, b)))));
	}

	// Bones of a pose the engine's old way, relative to the character.
	inline std::vector<BoneTransform> ModelBones(const AnimSkeleton& skeleton, const AnimationPose& from)
	{
		Pose pose = skeleton.RestPose();
		for (int i = 0; i < skeleton.BoneCount(); ++i)
			if (const auto found = from.boneTransforms.find(hashed_string(skeleton.names[i])); found != from.boneTransforms.end())
				pose.local[i] = BoneTransform::FromMatrix(found->second);

		std::vector<BoneTransform> bones;
		pose.AllModel(bones);
		return bones;
	}

	inline std::vector<BoneTransform> ModelBones(const Pose& pose)
	{
		std::vector<BoneTransform> bones;
		pose.AllModel(bones);
		return bones;
	}

	struct Difference
	{
		float degrees = 0.0f, metres = 0.0f;
		int turned = 0, moved = 0;
	};

	inline Difference Compare(const std::vector<BoneTransform>& a, const std::vector<BoneTransform>& b)
	{
		Difference most;
		for (size_t i = 0; i < a.size(); ++i)
		{
			const float degrees = DegreesBetween(a[i].rotation, b[i].rotation), metres = glm::distance(a[i].position, b[i].position);
			if (degrees > most.degrees) most.degrees = degrees, most.turned = static_cast<int>(i);
			if (metres > most.metres) most.metres = metres, most.moved = static_cast<int>(i);
		}
		return most;
	}
}
