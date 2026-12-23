#include "BodyBuilder.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "../MathHelper.hpp"
#include "JointLimits.h"

namespace AnimStudio
{
	namespace
	{
		float Clean(float value)
		{
			const float rounded = std::round(value * 10000.0f) / 10000.0f;
			return rounded == 0.0f ? 0.0f : rounded;
		}

		glm::vec3 Clean(const glm::vec3& value)
		{
			return glm::vec3(Clean(value.x), Clean(value.y), Clean(value.z));
		}

		// The 24 turns that bring a box onto itself with its sides swapped.
		const std::vector<glm::mat3>& BoxTurns()
		{
			static const std::vector<glm::mat3> turns = []()
			{
				std::vector<glm::mat3> result;
				std::array<int, 3> order = { 0, 1, 2 };
				do
				{
					for (int signs = 0; signs < 8; ++signs)
					{
						glm::mat3 turn(0.0f);
						for (int i = 0; i < 3; ++i)
							turn[i][order[i]] = (signs & (1 << i)) ? -1.0f : 1.0f;
						if (glm::determinant(turn) > 0.0f) result.push_back(turn);
					}
				} while (std::next_permutation(order.begin(), order.end()));
				return result;
			}();

			return turns;
		}

		// Stores a model-space box in a part, in the frame of its bone. Of all the ways to write the same box it takes
		// the one with the smallest rotation: bones of the two sides have their axes turned against each other.
		void SetBox(const ModelBone& bone, BodyPart& part, const PartBox& box)
		{
			const glm::quat local = glm::inverse(bone.rest.rotation) * box.rotation;

			glm::quat best = local;
			glm::vec3 size = box.size;
			float bestW = -1.0f;

			for (const glm::mat3& turn : BoxTurns())
			{
				const glm::quat turned = glm::normalize(local * glm::quat_cast(turn));
				if (std::abs(turned.w) <= bestW + 0.0001f) continue;

				bestW = std::abs(turned.w);
				best = turned;
				size = glm::abs(glm::transpose(turn) * box.size);
			}

			if (best.w < 0.0f) best = -best;

			part.data.position = Clean(bone.rest.ToLocal(box.centre));
			part.data.rotation = bestW > 0.99999f ? glm::vec3(0.0f) : Clean(MathHelper::ToYawPitchRoll(best));
			part.data.size = Clean(size);
		}

		bool HasSpineAbove(const AnimModel& model, int bone, int count)
		{
			for (int i = model.bones[bone].parent; i >= 0; i = model.bones[i].parent)
				if (model.bones[i].role == BoneRole::Spine) --count;

			return count <= 0;
		}

		// A skeleton with arms and legs by name. Bones of no known kind on it are things it wears or carries.
		bool IsHumanoid(const AnimModel& model)
		{
			bool arm = false;
			bool leg = false;
			for (const ModelBone& bone : model.bones)
			{
				arm = arm || bone.role == BoneRole::UpperArm;
				leg = leg || bone.role == BoneRole::Thigh;
			}

			return arm && leg;
		}

		// Which bones get a part of their own.
		bool IsMainBone(const AnimModel& model, int index)
		{
			const ModelBone& bone = model.bones[index];
			if (bone.skinned == false) return false;

			switch (bone.role)
			{
			case BoneRole::Clavicle:
			case BoneRole::Hand:
			case BoneRole::Finger:
			case BoneRole::Foot:
			case BoneRole::Toe:
			case BoneRole::Weapon:
			case BoneRole::Helper:
				return false;
			case BoneRole::Spine:
				return HasSpineAbove(model, index, 2) == false;   // two parts are enough for a back
			case BoneRole::Head:
				return bone.parent < 0 || model.bones[bone.parent].role != BoneRole::Neck;
			case BoneRole::Other:
				return IsHumanoid(model) == false;
			default:
				return true;
			}
		}

		// The vertices of each bone's part, by bone index. A weapon is not part of the body, and neither is what hangs on
		// a bone of no known kind of a humanoid (the bones of a coat).
		std::vector<int> OwnersOfBones(const AnimModel& model, const std::vector<bool>& isPart)
		{
			std::vector<int> owner(model.bones.size(), -1);
			std::vector<bool> worn(model.bones.size(), false);
			const bool humanoid = IsHumanoid(model);

			for (size_t i = 0; i < model.bones.size(); ++i)
			{
				const ModelBone& bone = model.bones[i];

				if (bone.parent >= 0)
					worn[i] = worn[bone.parent] || (humanoid && bone.role == BoneRole::Other && owner[bone.parent] >= 0);

				if (bone.role == BoneRole::Weapon || worn[i]) continue;

				if (isPart[i]) owner[i] = static_cast<int>(i);
				else if (bone.parent >= 0) owner[i] = owner[bone.parent];
			}

			return owner;
		}

		float Percentile(std::vector<float>& values, float share)
		{
			const size_t index = static_cast<size_t>(std::clamp(share, 0.0f, 1.0f) * (values.size() - 1) + 0.5f);
			std::nth_element(values.begin(), values.begin() + index, values.end());
			return values[index];
		}

		// A box along the bone's own axes around points in model space.
		PartBox FitBox(const ModelBone& bone, const std::vector<glm::vec3>& points, const std::vector<glm::vec3>& reach,
			const BodyOptions& options)
		{
			glm::vec3 low = glm::vec3(0.0f);
			glm::vec3 high = glm::vec3(0.0f);

			for (int axis = 0; axis < 3; ++axis)
			{
				std::vector<float> values;
				values.reserve(points.size());
				for (const glm::vec3& point : points)
					values.push_back(bone.rest.ToLocal(point)[axis]);

				low[axis] = Percentile(values, options.outlierShare);
				high[axis] = Percentile(values, 1.0f - options.outlierShare);
			}

			for (const glm::vec3& point : reach)
			{
				low = glm::min(low, bone.rest.ToLocal(point));
				high = glm::max(high, bone.rest.ToLocal(point));
			}

			PartBox box;
			box.size = glm::max(high - low, glm::vec3(options.minSize));
			box.centre = bone.rest.ToModel((low + high) * 0.5f);
			box.rotation = bone.rest.rotation;

			return box;
		}

		bool IsTrunk(BoneRole role)
		{
			return role == BoneRole::Hips || role == BoneRole::Spine;
		}

		// The part each vertex is fitted into. The skin weights of a trunk do not say where one part of it ends (a whole
		// torso can follow one bone), so on a humanoid its vertices are shared out by height between its joints.
		std::vector<int> OwnersOfVertices(const AnimModel& model, const std::vector<bool>& isPart)
		{
			const std::vector<int> bones = OwnersOfBones(model, isPart);
			const bool humanoid = IsHumanoid(model);

			std::vector<int> trunk;
			for (size_t i = 0; i < model.bones.size(); ++i)
				if (isPart[i] && IsTrunk(model.bones[i].role)) trunk.push_back(static_cast<int>(i));

			std::vector<int> owner(model.vertices.size(), -1);

			for (size_t v = 0; v < model.vertices.size(); ++v)
			{
				int part = bones[model.vertices[v].bone];

				if (humanoid && part >= 0 && IsTrunk(model.bones[part].role))
				{
					// Parts of a trunk are listed from the hips up.
					part = trunk.front();
					for (const int candidate : trunk)
						if (model.bones[candidate].rest.position.y <= model.vertices[v].position.y) part = candidate;
				}

				owner[v] = part;
			}

			return owner;
		}

		// The points a part's box goes around. A part of a humanoid's trunk also reaches from its joint to the next one up,
		// however few vertices lie between them.
		std::vector<glm::vec3> PointsOfPart(const AnimModel& model, const std::vector<int>& owner, int bone)
		{
			std::vector<glm::vec3> points;
			for (size_t v = 0; v < model.vertices.size(); ++v)
				if (owner[v] == bone) points.push_back(model.vertices[v].position);

			return points;
		}

		std::vector<glm::vec3> TrunkJoints(const AnimModel& model, const std::vector<bool>& isPart, int bone)
		{
			std::vector<glm::vec3> joints;
			if (IsHumanoid(model) == false || IsTrunk(model.bones[bone].role) == false) return joints;

			joints.push_back(model.bones[bone].rest.position);

			for (size_t i = bone + 1; i < model.bones.size(); ++i)
			{
				const BoneRole role = model.bones[i].role;
				if ((isPart[i] && role == BoneRole::Spine) || role == BoneRole::Neck)
				{
					joints.push_back(model.bones[i].rest.position);
					break;
				}
			}

			return joints;
		}

		// Where the limb that starts at a bone goes: to the bone that follows it, else to the middle of its box.
		glm::vec3 LimbDirection(const AnimModel& model, const BodyPart& part, int bone)
		{
			const BoneRole role = model.bones[bone].role;

			for (size_t i = 0; i < model.bones.size(); ++i)
			{
				if (model.bones[i].parent != bone) continue;

				const BoneRole next = model.bones[i].role;
				const bool follows = (role == BoneRole::Thigh && next == BoneRole::Calf) || (role == BoneRole::Calf && next == BoneRole::Foot)
					|| (role == BoneRole::UpperArm && next == BoneRole::LowerArm) || (role == BoneRole::LowerArm && next == BoneRole::Hand)
					|| (role == BoneRole::Neck && next == BoneRole::Head)
					|| (role == BoneRole::Spine && (next == BoneRole::Spine || next == BoneRole::Neck));

				const glm::vec3 way = model.bones[i].rest.position - model.bones[bone].rest.position;
				if (follows && glm::length(way) > 0.01f) return glm::normalize(way);
			}

			const glm::vec3 way = model.bones[bone].rest.ToModel(part.data.position) - model.bones[bone].rest.position;
			if (glm::length(way) > 0.01f) return glm::normalize(way);

			return glm::vec3(0.0f, 1.0f, 0.0f);
		}

		JointKind DefaultKind(BoneRole role)
		{
			switch (role)
			{
			case BoneRole::Calf:
			case BoneRole::LowerArm: return JointKind::Hinge;
			case BoneRole::Hips:
			case BoneRole::Spine: return JointKind::Stiff;
			default: return JointKind::Ball;
			}
		}

		// The axes and limits a joint starts with. The twist axis is the one the joint mostly turns about, because only
		// the turn about it can have different limits in the two directions; the other two are a round cone.
		void SetDefaultJoint(const AnimModel& model, BodyPart& part, int bone, JointKind kind)
		{
			// A kind that is not the usual one of the bone starts as an elbow, a wrist or a spine does.
			BoneRole role = model.bones[bone].role;
			if (kind != DefaultKind(role))
				role = kind == JointKind::Hinge ? BoneRole::LowerArm : kind == JointKind::Stiff ? BoneRole::Spine : BoneRole::Other;

			const glm::vec3 along = LimbDirection(model, part, bone);
			const glm::vec3 forward = model.Forward();
			const glm::vec3 down = glm::vec3(0.0f, -1.0f, 0.0f);

			glm::vec3 side = glm::vec3(0.0f);
			side[model.lateralAxis] = 1.0f;

			// A turn about cross(a, b) by a positive angle takes a towards b.
			const auto towards = [&along, &side](const glm::vec3& target)
			{
				const glm::vec3 axis = glm::cross(along, target);
				return glm::length(axis) > 0.1f ? glm::normalize(axis) : side;
			};

			glm::vec3 twist = side;
			glm::vec3 limits = glm::vec3(-70.0f, 70.0f, 15.0f);

			switch (role)
			{
			case BoneRole::Calf:     twist = towards(-forward); limits = glm::vec3(-5.0f, 140.0f, HingeSwing); break;
			case BoneRole::LowerArm: twist = towards(forward);  limits = glm::vec3(-5.0f, 140.0f, HingeSwing); break;
			case BoneRole::Thigh:    twist = towards(forward);  limits = glm::vec3(-30.0f, 110.0f, 35.0f); break;
			case BoneRole::UpperArm: twist = towards(down);     limits = glm::vec3(-60.0f, 95.0f, 80.0f); break;
			case BoneRole::Neck:
			case BoneRole::Head:     twist = along;             limits = glm::vec3(-60.0f, 60.0f, 40.0f); break;
			case BoneRole::Spine:    twist = along;             limits = glm::vec3(-15.0f, 15.0f, 15.0f); break;
			default: break;
			}

			glm::vec3 plane = along - twist * glm::dot(along, twist);
			if (glm::length(plane) < 0.1f) plane = forward - twist * glm::dot(forward, twist);
			if (glm::length(plane) < 0.1f) plane = side - twist * glm::dot(side, twist);

			SetJointAxes(model.bones[bone], part, twist, glm::normalize(plane));
			part.data.twistParameters = limits;
		}

		float MassShare(BoneRole role, int spineIndex)
		{
			switch (role)
			{
			case BoneRole::Hips: return 0.17f;
			case BoneRole::Spine: return spineIndex == 0 ? 0.16f : 0.22f;
			case BoneRole::Neck:
			case BoneRole::Head: return 0.08f;
			case BoneRole::UpperArm: return 0.028f;
			case BoneRole::LowerArm: return 0.022f;
			case BoneRole::Thigh: return 0.11f;
			case BoneRole::Calf: return 0.061f;
			default: return 0.0f;
			}
		}

		bool IsLimb(BoneRole role)
		{
			return role == BoneRole::UpperArm || role == BoneRole::LowerArm || role == BoneRole::Thigh || role == BoneRole::Calf
				|| role == BoneRole::Other;
		}

		// Shares the total out. Parts must be in the order of the bones, parents first.
		void ShareMasses(const AnimModel& model, std::vector<BodyPart>& parts, float total)
		{
			// A body with parts of no known kind (an animal) is shared out by the volume of its boxes.
			bool byVolume = false;
			for (const BodyPart& part : parts)
				byVolume = byVolume || MassShare(model.bones[model.FindBone(part.data.boneName)].role, 0) == 0.0f;

			std::vector<float> masses;
			int spine = 0;

			for (const BodyPart& part : parts)
			{
				const BoneRole role = model.bones[model.FindBone(part.data.boneName)].role;
				const glm::vec3 size = part.data.size;

				masses.push_back(byVolume ? size.x * size.y * size.z : MassShare(role, spine));
				if (role == BoneRole::Spine) ++spine;
			}

			// By volume a small root can come out lighter than what hangs on it: from the ends up, a part is at least as
			// heavy as each part below it.
			for (size_t i = parts.size(); byVolume && i-- > 0;)
			{
				const int parent = FindPart(parts, parts[i].data.parentBone);
				if (parent >= 0) masses[parent] = std::max(masses[parent], masses[i]);
			}

			for (size_t i = 0; i < parts.size(); ++i)
			{
				const int parent = FindPart(parts, parts[i].data.parentBone);
				if (parent >= 0 && IsLimb(model.bones[model.FindBone(parts[i].data.boneName)].role))
					masses[i] = std::min(masses[i], masses[parent]);
			}

			float sum = 0.0f;
			for (const float mass : masses) sum += mass;

			float given = 0.0f;
			for (size_t i = 0; i < parts.size(); ++i)
			{
				parts[i].data.mass = std::round(masses[i] / sum * total * 10.0f) / 10.0f;
				given += parts[i].data.mass;
			}

			// What rounding left over goes to the root.
			parts.front().data.mass = std::round((parts.front().data.mass + total - given) * 10.0f) / 10.0f;
		}
	}

	int FindPart(const std::vector<BodyPart>& parts, const std::string& boneName)
	{
		for (size_t i = 0; i < parts.size(); ++i)
			if (parts[i].data.boneName == boneName) return static_cast<int>(i);

		return -1;
	}

	std::vector<int> PartsOfBones(const AnimModel& model, const std::vector<BodyPart>& parts)
	{
		std::vector<int> result(model.bones.size(), -1);

		for (size_t i = 0; i < model.bones.size(); ++i)
		{
			result[i] = FindPart(parts, model.bones[i].name);
			if (result[i] < 0 && model.bones[i].parent >= 0) result[i] = result[model.bones[i].parent];
		}

		return result;
	}

	bool GetPartBox(const AnimModel& model, const BodyPart& part, PartBox& out)
	{
		const int bone = model.FindBone(part.data.boneName);
		if (bone < 0) return false;

		const RigidTransform& rest = model.bones[bone].rest;

		out.centre = rest.ToModel(part.data.position);
		out.rotation = rest.rotation * MathHelper::GetRotationQuaternion(part.data.rotation);
		out.size = part.data.size;

		return true;
	}

	PartBox MirrorBox(const AnimModel& model, const PartBox& box)
	{
		glm::mat3 mirror(1.0f);
		mirror[model.lateralAxis][model.lateralAxis] = -1.0f;

		PartBox result;
		result.centre = model.Mirror(box.centre);
		// Mirrored twice over (the world and the box itself, which is the same either way round) it is a rotation again.
		result.rotation = glm::normalize(glm::quat_cast(mirror * glm::mat3_cast(box.rotation) * mirror));
		result.size = box.size;

		return result;
	}

	float DistanceToBox(const PartBox& box, const glm::vec3& point)
	{
		const glm::vec3 local = glm::inverse(box.rotation) * (point - box.centre);
		return glm::length(glm::max(glm::abs(local) - box.size * 0.5f, glm::vec3(0.0f)));
	}

	bool FitPart(const AnimModel& model, std::vector<BodyPart>& parts, size_t index, const BodyOptions& options)
	{
		if (index >= parts.size()) return false;

		const int bone = model.FindBone(parts[index].data.boneName);
		if (bone < 0) return false;

		std::vector<bool> isPart(model.bones.size(), false);
		for (const BodyPart& part : parts)
			if (const int i = model.FindBone(part.data.boneName); i >= 0) isPart[i] = true;

		const std::vector<glm::vec3> points = PointsOfPart(model, OwnersOfVertices(model, isPart), bone);
		if (points.empty()) return false;

		SetBox(model.bones[bone], parts[index], FitBox(model.bones[bone], points, TrunkJoints(model, isPart, bone), options));

		return true;
	}

	bool MirrorPart(const AnimModel& model, std::vector<BodyPart>& parts, const std::string& boneName)
	{
		const int sourceIndex = FindPart(parts, boneName);
		if (sourceIndex < 0) return false;

		const std::string otherName = OtherSideName(boneName);
		const int targetIndex = otherName.empty() ? -1 : FindPart(parts, otherName);
		if (targetIndex < 0) return false;

		const BodyPart source = parts[sourceIndex];
		BodyPart& target = parts[targetIndex];

		const int sourceBone = model.FindBone(boneName);
		const int targetBone = model.FindBone(otherName);
		if (sourceBone < 0 || targetBone < 0) return false;

		PartBox box;
		GetPartBox(model, source, box);
		SetBox(model.bones[targetBone], target, MirrorBox(model, box));

		target.data.mass = source.data.mass;
		target.data.damageMultiplier = source.data.damageMultiplier;
		target.data.twistParameters = source.data.twistParameters;
		target.kind = source.kind;

		// A rotation mirrors into the opposite one about the mirrored axis, so turning that axis round keeps the limits.
		glm::vec3 twist = glm::vec3(0.0f);
		glm::vec3 plane = glm::vec3(0.0f);
		GetJointAxes(model.bones[sourceBone], source, twist, plane);
		SetJointAxes(model.bones[targetBone], target, -model.MirrorDirection(twist), model.MirrorDirection(plane));

		return true;
	}

	bool SetPartKind(const AnimModel& model, std::vector<BodyPart>& parts, size_t index, JointKind kind)
	{
		const int bone = index < parts.size() ? model.FindBone(parts[index].data.boneName) : -1;
		if (bone < 0) return false;

		parts[index].kind = kind;
		SetDefaultJoint(model, parts[index], bone, kind);
		return true;
	}

	bool AddPart(const AnimModel& model, std::vector<BodyPart>& parts, const std::string& boneName, const BodyOptions& options)
	{
		const int bone = model.FindBone(boneName);
		if (bone < 0 || FindPart(parts, boneName) >= 0) return false;

		BodyPart part;
		part.data.boneName = boneName;
		part.data.size = glm::vec3(std::max(0.15f, options.minSize));
		part.data.position = glm::vec3(0.0f);

		for (int above = model.bones[bone].parent; above >= 0 && part.data.parentBone.empty(); above = model.bones[above].parent)
			if (FindPart(parts, model.bones[above].name) >= 0) part.data.parentBone = model.bones[above].name;

		// The parts below it that hung on its parent now hang on it.
		for (BodyPart& other : parts)
		{
			if (other.data.parentBone != part.data.parentBone) continue;

			int above = model.FindBone(other.data.boneName);
			while (above >= 0 && above != bone)
				above = model.bones[above].parent;
			if (above == bone) other.data.parentBone = boneName;
		}

		parts.push_back(part);
		FitPart(model, parts, parts.size() - 1, options);
		SetPartKind(model, parts, parts.size() - 1, parts.back().data.parentBone.empty() ? JointKind::Stiff : DefaultKind(model.bones[bone].role));
		return true;
	}

	bool RemovePart(std::vector<BodyPart>& parts, const std::string& boneName)
	{
		const int index = FindPart(parts, boneName);
		if (index < 0) return false;

		for (BodyPart& other : parts)
			if (other.data.parentBone == boneName) other.data.parentBone = parts[index].data.parentBone;

		parts.erase(parts.begin() + index);
		return true;
	}

	std::vector<BodyPart> BuildBody(const AnimModel& model, const BodyOptions& options, const std::vector<BodyPart>& previous)
	{
		std::vector<bool> isPart(model.bones.size(), false);
		for (size_t i = 0; i < model.bones.size(); ++i)
			isPart[i] = IsMainBone(model, static_cast<int>(i));

		const std::vector<int> owner = OwnersOfVertices(model, isPart);

		// A bone with no vertices of its own or merged into it (an end bone) gets no part. The hips stay: they are the root.
		for (size_t i = 0; i < model.bones.size(); ++i)
			if (isPart[i] && model.bones[i].role != BoneRole::Hips && PointsOfPart(model, owner, static_cast<int>(i)).size() < 8)
				isPart[i] = false;

		const std::vector<int> owners = OwnersOfVertices(model, isPart);

		std::vector<BodyPart> parts;

		for (size_t i = 0; i < model.bones.size(); ++i)
		{
			if (isPart[i] == false) continue;

			const std::vector<glm::vec3> points = PointsOfPart(model, owners, static_cast<int>(i));
			if (points.empty()) continue;

			BodyPart part;
			part.data.boneName = model.bones[i].name;

			for (int above = model.bones[i].parent; above >= 0; above = model.bones[above].parent)
			{
				if (FindPart(parts, model.bones[above].name) < 0) continue;
				part.data.parentBone = model.bones[above].name;
				break;
			}

			// Every body has one root; a second chain hangs on the first part.
			if (part.data.parentBone.empty() && parts.empty() == false) part.data.parentBone = parts.front().data.boneName;

			SetBox(model.bones[i], part, FitBox(model.bones[i], points, TrunkJoints(model, isPart, static_cast<int>(i)), options));
			parts.push_back(part);
		}

		if (parts.empty()) return parts;

		// Both sides alike: the left box goes around its own vertices and the mirrored ones of the right.
		for (size_t i = 0; i < parts.size(); ++i)
		{
			const std::string name = parts[i].data.boneName;
			const std::string otherName = OtherSideName(name);
			if (IsLeftName(name) == false || FindPart(parts, otherName) < 0) continue;

			const int bone = model.FindBone(name);
			std::vector<glm::vec3> points = PointsOfPart(model, owners, bone);
			for (const glm::vec3& point : PointsOfPart(model, owners, model.FindBone(otherName)))
				points.push_back(model.Mirror(point));

			SetBox(model.bones[bone], parts[i], FitBox(model.bones[bone], points, {}, options));
		}

		for (BodyPart& part : parts)
		{
			const int bone = model.FindBone(part.data.boneName);
			const bool root = part.data.parentBone.empty();

			part.kind = root ? JointKind::Stiff : DefaultKind(model.bones[bone].role);
			if (root == false) SetDefaultJoint(model, part, bone, *part.kind);
		}

		ShareMasses(model, parts, options.totalMass);

		for (size_t i = 0; i < parts.size(); ++i)
			if (IsLeftName(parts[i].data.boneName))
				MirrorPart(model, parts, parts[i].data.boneName);

		// What was set by hand on a part and cannot be read from the model stays: the damage multiplier and the fields
		// this tool does not know.
		for (BodyPart& part : parts)
		{
			const int old = FindPart(previous, part.data.boneName);
			if (old < 0) continue;

			part.data.damageMultiplier = previous[old].data.damageMultiplier;
			part.original = previous[old].original;
		}

		return parts;
	}

	std::vector<BodyPart> CopyBody(const std::vector<BodyPart>& parts, const AnimModel& target, std::vector<std::string>* dropped)
	{
		std::vector<BodyPart> result;

		for (const BodyPart& part : parts)
		{
			if (target.FindBone(part.data.boneName) < 0)
			{
				if (dropped) dropped->push_back(part.data.boneName);
				continue;
			}

			BodyPart copy = part;

			// Up through the parents that the target lacks.
			std::string parent = part.data.parentBone;
			for (size_t steps = 0; parent.empty() == false && target.FindBone(parent) < 0 && steps < parts.size(); ++steps)
			{
				const int above = FindPart(parts, parent);
				parent = above >= 0 ? parts[above].data.parentBone : std::string();
			}
			copy.data.parentBone = parent;

			result.push_back(std::move(copy));
		}

		return result;
	}
}
