#include "BodyMistakes.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

#include "BodyBuilder.h"
#include "JointLimits.h"

namespace AnimStudio
{
	namespace
	{
		template<class... Args>
		std::string Text(const char* format, Args... args)
		{
			char buffer[256];
			std::snprintf(buffer, sizeof(buffer), format, args...);
			return buffer;
		}

		// How deep two boxes reach into each other (separating axes), negative when they are apart.
		float OverlapDepth(const PartBox& a, const PartBox& b)
		{
			const glm::mat3 axesA = glm::mat3_cast(a.rotation);
			const glm::mat3 axesB = glm::mat3_cast(b.rotation);
			const glm::vec3 between = b.centre - a.centre;

			std::vector<glm::vec3> axes;
			for (int i = 0; i < 3; ++i)
			{
				axes.push_back(axesA[i]);
				axes.push_back(axesB[i]);
				for (int j = 0; j < 3; ++j)
				{
					const glm::vec3 cross = glm::cross(axesA[i], axesB[j]);
					if (glm::length(cross) > 0.001f) axes.push_back(glm::normalize(cross));
				}
			}

			float depth = FLT_MAX;

			for (const glm::vec3& axis : axes)
			{
				float reach = 0.0f;
				for (int i = 0; i < 3; ++i)
					reach += std::abs(glm::dot(axesA[i], axis)) * a.size[i] * 0.5f + std::abs(glm::dot(axesB[i], axis)) * b.size[i] * 0.5f;

				depth = std::min(depth, reach - std::abs(glm::dot(between, axis)));
			}

			return depth;
		}

		// The sizes of a box as seen along the model's axes it is closest to, so that two boxes written with their sides
		// in another order compare.
		glm::vec3 SortedSize(glm::vec3 size)
		{
			std::sort(&size.x, &size.x + 3);
			return size;
		}

		void CompareSides(const std::vector<BodyPart>& parts, const AnimModel* model, const MistakeOptions& options, std::vector<Mistake>& out)
		{
			for (const BodyPart& left : parts)
			{
				if (IsLeftName(left.data.boneName) == false) continue;

				const int other = FindPart(parts, OtherSideName(left.data.boneName));
				if (other < 0) continue;

				const BodyPart& right = parts[other];

				const glm::vec3 size = glm::abs(SortedSize(left.data.size) - SortedSize(right.data.size));
				const float sizeDifference = std::max(size.x, std::max(size.y, size.z));

				glm::vec3 rightLimits = right.data.twistParameters;

				// When the right twist axis points the other way than the mirrored left one, its two limits change places.
				if (model != nullptr)
				{
					const int leftBone = model->FindBone(left.data.boneName);
					const int rightBone = model->FindBone(right.data.boneName);

					if (leftBone >= 0 && rightBone >= 0)
					{
						glm::vec3 leftTwist = glm::vec3(0.0f);
						glm::vec3 rightTwist = glm::vec3(0.0f);
						glm::vec3 plane = glm::vec3(0.0f);
						GetJointAxes(model->bones[leftBone], left, leftTwist, plane);
						GetJointAxes(model->bones[rightBone], right, rightTwist, plane);

						if (glm::dot(rightTwist, -model->MirrorDirection(leftTwist)) < 0.0f)
							rightLimits = glm::vec3(-rightLimits.y, -rightLimits.x, rightLimits.z);
					}
				}

				const glm::vec3 limit = glm::abs(left.data.twistParameters - rightLimits);
				const float limitDifference = std::max(limit.x, std::max(limit.y, limit.z));

				if (sizeDifference > options.sizeTolerance || limitDifference > options.angleTolerance)
					out.push_back({ left.data.boneName, MistakeKind::SidesDiffer,
						Text("differs from %s: size by %.0f cm, limits by %.0f degrees", right.data.boneName.c_str(), sizeDifference * 100.0f, limitDifference) });
			}
		}

		void FindOverlaps(const std::vector<BodyPart>& parts, const AnimModel& model, const MistakeOptions& options, std::vector<Mistake>& out)
		{
			for (size_t i = 0; i < parts.size(); ++i)
			{
				for (size_t j = i + 1; j < parts.size(); ++j)
				{
					const HitboxData& a = parts[i].data;
					const HitboxData& b = parts[j].data;

					// SkeletalMesh::CreateHitboxes lets a part and its parent, and the children of one parent, pass through.
					if (a.parentBone == b.boneName || b.parentBone == a.boneName) continue;
					if (a.parentBone.empty() == false && a.parentBone == b.parentBone) continue;

					PartBox boxA, boxB;
					if (GetPartBox(model, parts[i], boxA) == false || GetPartBox(model, parts[j], boxB) == false) continue;

					const float depth = OverlapDepth(boxA, boxB);
					if (depth > options.overlapDepth)
						out.push_back({ b.boneName, MistakeKind::OverlapAtRest, Text("overlaps %s by %.0f cm at rest", a.boneName.c_str(), depth * 100.0f) });
				}
			}
		}

		void FindClipsBeyondLimits(const std::vector<BodyPart>& parts, AnimModel& model, const MistakeOptions& options, std::vector<Mistake>& out)
		{
			for (const JointRange& range : options.ranges ? *options.ranges : MeasureJointRanges(model, parts, model.ClipNames()))
			{
				const int part = FindPart(parts, range.bone);
				if (part < 0) continue;

				const glm::vec3 limits = parts[part].data.twistParameters;
				const float twist = std::max(limits.x - range.twistMin, range.twistMax - limits.y);
				const float swing = range.swing - limits.z;

				if (twist <= options.beyondLimit && swing <= options.beyondLimit) continue;

				out.push_back({ range.bone, MistakeKind::ClipBeyondLimit,
					Text("'%s' goes %.0f degrees beyond the %s limit", (twist > swing ? range.twistClip : range.swingClip).c_str(),
						std::max(twist, swing), twist > swing ? "twist" : "swing") });
			}
		}

		void FindUncovered(const std::vector<BodyPart>& parts, const AnimModel& model, const MistakeOptions& options, std::vector<Mistake>& out)
		{
			std::vector<PartBox> boxes;
			for (const BodyPart& part : parts)
			{
				PartBox box;
				if (GetPartBox(model, part, box)) boxes.push_back(box);
			}

			std::vector<int> total(model.bones.size(), 0);
			std::vector<int> missed(model.bones.size(), 0);

			for (const ModelVertex& vertex : model.vertices)
			{
				if (model.bones[vertex.bone].role == BoneRole::Weapon) continue;

				++total[vertex.bone];

				bool covered = false;
				for (size_t i = 0; covered == false && i < boxes.size(); ++i)
					covered = DistanceToBox(boxes[i], vertex.position) <= options.coverDistance;

				if (covered == false) ++missed[vertex.bone];
			}

			for (size_t i = 0; i < model.bones.size(); ++i)
			{
				if (total[i] < 10 || missed[i] <= total[i] * options.uncoveredShare) continue;

				out.push_back({ model.bones[i].name, MistakeKind::UncoveredModel,
					Text("%.0f%% of the model here is in no box", 100.0f * missed[i] / total[i]) });
			}
		}
	}

	const char* MistakeKindName(MistakeKind kind)
	{
		switch (kind)
		{
		case MistakeKind::HeavierThanParent: return "heavier than parent";
		case MistakeKind::SidesDiffer: return "sides differ";
		case MistakeKind::NoParent: return "no parent";
		case MistakeKind::OverlapAtRest: return "overlap at rest";
		case MistakeKind::ClipBeyondLimit: return "clip beyond limit";
		default: return "uncovered";
		}
	}

	std::vector<Mistake> FindMistakes(const std::vector<BodyPart>& parts, AnimModel* model, const MistakeOptions& options)
	{
		std::vector<Mistake> mistakes;
		bool rootSeen = false;

		for (const BodyPart& part : parts)
		{
			const HitboxData& data = part.data;
			const int parent = data.parentBone.empty() ? -1 : FindPart(parts, data.parentBone);

			if (parent < 0)
			{
				if (data.parentBone.empty() == false)
					mistakes.push_back({ data.boneName, MistakeKind::NoParent, Text("its parent %s has no part", data.parentBone.c_str()) });
				else if (rootSeen)
					mistakes.push_back({ data.boneName, MistakeKind::NoParent, "hangs on nothing" });
				else
					rootSeen = true;

				continue;
			}

			const float parentMass = parts[parent].data.mass;
			if (data.mass > parentMass * options.massRatio)
				mistakes.push_back({ data.boneName, MistakeKind::HeavierThanParent,
					Text("%.1f kg on a parent of %.1f kg", data.mass, parentMass) });
		}

		CompareSides(parts, model, options, mistakes);

		if (model == nullptr) return mistakes;

		FindOverlaps(parts, *model, options, mistakes);
		FindUncovered(parts, *model, options, mistakes);
		if (options.checkClips) FindClipsBeyondLimits(parts, *model, options, mistakes);

		return mistakes;
	}
}
