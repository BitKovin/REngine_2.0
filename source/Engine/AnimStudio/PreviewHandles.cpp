#include "PreviewHandles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

#include "../MathHelper.hpp"
#include "MetaDocument.h"

namespace AnimStudio
{
	namespace
	{
		constexpr float MinSide = 0.1f;        // a box of the physics has a 5 cm rounding
		constexpr float GrabPixels = 10.0f;
		constexpr float GizmoPixels = 84.0f;   // the length of the arrows, the radius of the rings

		const char* const FaceNames[] = { "face+x", "face-x", "face+y", "face-y", "face+z", "face-z" };
		const char* const MoveNames[] = { "moveX", "moveY", "moveZ" };
		const char* const TurnNames[] = { "turnX", "turnY", "turnZ" };

		const glm::vec4 AxisColors[] = { { 0.93f, 0.36f, 0.34f, 1.0f }, { 0.52f, 0.78f, 0.32f, 1.0f }, { 0.33f, 0.60f, 0.98f, 1.0f } };

		template<size_t N>
		int IndexOf(const char* const (&names)[N], const std::string& name)
		{
			for (size_t i = 0; i < N; ++i)
				if (name == names[i]) return static_cast<int>(i);
			return -1;
		}

		glm::vec3 Unit(int axis, float sign = 1.0f)
		{
			glm::vec3 result(0.0f);
			result[axis] = sign;
			return result;
		}

		float PixelUnit()
		{
			return std::max(1.0f, PreviewCamera::ScreenSize().y / 1080.0f);
		}

		// How far along a line the point closest to a ray is.
		float AlongAxis(const glm::vec3& origin, const glm::vec3& axis, const glm::vec3& eye, const glm::vec3& ray)
		{
			const glm::vec3 w = origin - eye;
			const float b = glm::dot(axis, ray);
			const float denominator = 1.0f - b * b;
			if (denominator < 0.0001f) return 0.0f;

			return (b * glm::dot(ray, w) - glm::dot(axis, w)) / denominator;
		}

		glm::vec3 OnPlane(const glm::vec3& origin, const glm::vec3& normal, const glm::vec3& eye, const glm::vec3& ray)
		{
			const float facing = glm::dot(ray, normal);
			if (std::abs(facing) < 0.001f) return origin;

			return eye + ray * (glm::dot(origin - eye, normal) / facing);
		}

		float DistanceToPath(const std::vector<glm::vec2>& path, const glm::vec2& pixel)
		{
			if (path.size() == 1) return glm::distance(path.front(), pixel);

			float best = std::numeric_limits<float>::max();
			for (size_t i = 1; i < path.size(); ++i)
			{
				const glm::vec2 way = path[i] - path[i - 1];
				const float along = std::clamp(glm::dot(pixel - path[i - 1], way) / std::max(0.0001f, glm::dot(way, way)), 0.0f, 1.0f);
				best = std::min(best, glm::distance(path[i - 1] + way * along, pixel));
			}
			return best;
		}

		// The outline around points on the screen.
		std::vector<glm::vec2> Hull(std::vector<glm::vec2> points)
		{
			std::sort(points.begin(), points.end(), [](const glm::vec2& a, const glm::vec2& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });

			const auto turn = [](const glm::vec2& o, const glm::vec2& a, const glm::vec2& b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
			std::vector<glm::vec2> hull;
			for (int pass = 0; pass < 2; ++pass)
			{
				const size_t start = hull.size();
				for (const glm::vec2& point : points)
				{
					while (hull.size() >= start + 2 && turn(hull[hull.size() - 2], hull.back(), point) <= 0.0f)
						hull.pop_back();
					hull.push_back(point);
				}
				hull.pop_back();
				std::reverse(points.begin(), points.end());
			}
			return hull;
		}

		bool Inside(const std::vector<glm::vec2>& hull, const glm::vec2& pixel)
		{
			for (size_t i = 0; i < hull.size(); ++i)
			{
				const glm::vec2 a = hull[i], b = hull[(i + 1) % hull.size()];
				if ((b.x - a.x) * (pixel.y - a.y) - (b.y - a.y) * (pixel.x - a.x) < 0.0f) return false;
			}
			return hull.size() > 2;
		}

		// -------------------------------------------------------------------------------------------------------------
		// Points of the limits

		glm::vec3 TwistPoint(const JointView& joint, float degrees, float radius)
		{
			const glm::quat turn = glm::angleAxis(glm::radians(degrees), glm::vec3(1.0f, 0.0f, 0.0f));
			return joint.frame * (turn * joint.zero) * radius;
		}

		// Where the limb points when it is twisted to an angle and then swung about an axis across the twist axis. In the
		// constraint's frame; `around` says which of these axes.
		glm::vec3 LimbDirection(const JointView& joint, float twist, float around, float swing)
		{
			const float a = glm::radians(around);
			return glm::angleAxis(glm::radians(swing), glm::vec3(0.0f, std::cos(a), std::sin(a)))
				* (glm::angleAxis(glm::radians(twist), glm::vec3(1.0f, 0.0f, 0.0f)) * joint.limb);
		}

		// The smallest swing that brings one direction to another, degrees. The axis of a swing lies across X.
		float SwingBetween(const glm::vec3& from, const glm::vec3& to)
		{
			glm::vec3 axis = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), from - to);
			if (glm::dot(from - to, from - to) < 0.0000001f) return 0.0f;
			if (glm::dot(axis, axis) < 0.0000001f) axis = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), from);
			if (glm::dot(axis, axis) < 0.0000001f) return 180.0f;
			axis = glm::normalize(axis);

			const glm::vec3 a = from - axis * glm::dot(axis, from), b = to - axis * glm::dot(axis, to);
			return glm::degrees(std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b)));
		}

		// How far inside the limits a direction is, degrees; negative outside. In the constraint's frame.
		float Inside(const JointView& joint, const glm::vec3& limits, const glm::vec3& direction)
		{
			const float swing = std::max(limits.z, 1.0f);
			const auto aroundX = [](const glm::vec3& way) { return glm::degrees(std::atan2(way.z, way.y)); };
			const auto fromX = [](const glm::vec3& way) { return glm::degrees(std::atan2(glm::length(glm::vec2(way.y, way.z)), way.x)); };

			// The twist that turns the limb to the direction's side leaves the least to swing.
			float twist = aroundX(direction) - aroundX(joint.limb);
			twist -= 360.0f * std::floor((twist - limits.x) / 360.0f);
			if (twist <= limits.y)
				return swing - std::abs(fromX(direction) - fromX(joint.limb));

			return swing - std::min(SwingBetween(LimbDirection(joint, limits.x, 0.0f, 0.0f), direction), SwingBetween(LimbDirection(joint, limits.y, 0.0f, 0.0f), direction));
		}

		// Every direction the limb can point in, on a sphere of radius 1 in the constraint's frame.
		struct Reach
		{
			glm::vec3 limb = glm::vec3(0.0f);
			glm::vec3 limits = glm::vec3(0.0f);
			std::vector<glm::vec3> triangles;
			std::vector<std::vector<glm::vec3>> borders;   // closed
		};

		const Reach& ReachOf(const JointView& joint, const glm::vec3& limits)
		{
			static Reach reach;   // the last one: it changes only while a limit is dragged
			if (reach.triangles.empty() == false && reach.limb == joint.limb && reach.limits == limits) return reach;

			reach = Reach();
			reach.limb = joint.limb;
			reach.limits = limits;

			std::vector<std::pair<glm::vec3, glm::vec3>> cuts;
			const auto keep = [&](const glm::vec3 (&corners)[3], const float (&values)[3])
			{
				std::vector<glm::vec3> kept, cut;
				for (int i = 0; i < 3; ++i)
				{
					const int next = (i + 1) % 3;
					if (values[i] >= 0.0f) kept.push_back(corners[i]);
					if ((values[i] >= 0.0f) == (values[next] >= 0.0f)) continue;

					glm::vec3 in = corners[values[i] >= 0.0f ? i : next], out = corners[values[i] >= 0.0f ? next : i];
					for (int step = 0; step < 8; ++step)
					{
						const glm::vec3 middle = glm::normalize(in + out);
						(Inside(joint, limits, middle) >= 0.0f ? in : out) = middle;
					}
					const glm::vec3 edge = in;
					kept.push_back(edge);
					cut.push_back(edge);
				}
				for (size_t i = 2; i < kept.size(); ++i)
					reach.triangles.insert(reach.triangles.end(), { kept[0], kept[i - 1], kept[i] });
				if (cut.size() == 2) cuts.push_back({ cut[0], cut[1] });
			};

			// The sphere as a blown-up cube.
			constexpr int Cells = 40;
			for (int face = 0; face < 6; ++face)
			{
				const glm::vec3 normal = Unit(face / 2, face % 2 ? -1.0f : 1.0f), u = Unit((face / 2 + 1) % 3), v = Unit((face / 2 + 2) % 3);
				std::vector<glm::vec3> points;
				std::vector<float> values;
				for (int y = 0; y <= Cells; ++y)
					for (int x = 0; x <= Cells; ++x)
					{
						const float across = std::tan((2.0f * x / Cells - 1.0f) * glm::quarter_pi<float>()), up = std::tan((2.0f * y / Cells - 1.0f) * glm::quarter_pi<float>());
						points.push_back(glm::normalize(normal + u * across + v * up));
						values.push_back(Inside(joint, limits, points.back()));
					}

				for (int y = 0; y < Cells; ++y)
					for (int x = 0; x < Cells; ++x)
					{
						const int at = y * (Cells + 1) + x;
						const int corners[2][3] = { { at, at + 1, at + Cells + 2 }, { at, at + Cells + 2, at + Cells + 1 } };
						for (const auto& triangle : corners)
							keep({ points[triangle[0]], points[triangle[1]], points[triangle[2]] }, { values[triangle[0]], values[triangle[1]], values[triangle[2]] });
					}
			}

			// The cuts, joined end to end.
			while (cuts.empty() == false)
			{
				std::vector<glm::vec3> border = { cuts.back().first, cuts.back().second };
				cuts.pop_back();
				for (bool found = true; found;)
				{
					found = false;
					for (size_t i = 0; i < cuts.size(); ++i)
					{
						const bool first = glm::distance(cuts[i].first, border.back()) < 0.0005f;
						if (first == false && glm::distance(cuts[i].second, border.back()) >= 0.0005f) continue;
						border.push_back(first ? cuts[i].second : cuts[i].first);
						cuts[i] = cuts.back();
						cuts.pop_back();
						found = true;
						break;
					}
				}
				if (border.size() > 3) reach.borders.push_back(border);
			}

			return reach;
		}

		// Where the sector of the twist has its centre and how large it is: at the joint when the twist bends the limb,
		// otherwise around the limb's end.
		glm::vec3 SectorCentre(const JointView& joint)
		{
			return joint.bends ? joint.pivot : joint.pivot + joint.frame * joint.limb * joint.length * 1.14f;
		}

		float SectorRadius(const JointView& joint)
		{
			return joint.length * (joint.bends ? 1.0f : 0.3f);
		}

		// A hinge has next to no swing: its sector says it all.
		bool Swings(const JointView& joint)
		{
			return joint.kind != JointKind::Hinge;
		}

		// The swing's handle is where the limb is with half of its twist and all of its swing.
		float MiddleTwist(const glm::vec3& limits)
		{
			return (limits.x + limits.y) * 0.5f;
		}

		// Of all ways to swing that end on the border, the one that stands out most in the picture.
		float SwingWay(const JointView& joint, const glm::vec3& limits, const PreviewCamera& camera)
		{
			const float twist = MiddleTwist(limits);
			const glm::vec3 middle = LimbDirection(joint, twist, 0.0f, 0.0f);

			// Straight away from the twist axis always ends on the border.
			const float away = glm::degrees(std::atan2(middle.y, -middle.z));
			glm::vec2 from, pixel;
			if (camera.Project(joint.pivot + joint.frame * middle * joint.length, from) == false) return away;

			float best = away, farthest = -1.0f;
			for (int i = 0; i < 24; ++i)
			{
				const float around = away + i * 15.0f;
				if (i != 0 && Inside(joint, limits, LimbDirection(joint, twist, around, limits.z)) > 1.0f) continue;
				const glm::vec3 point = joint.pivot + joint.frame * LimbDirection(joint, twist, around, std::clamp(limits.z, 10.0f, 90.0f)) * joint.length;
				if (camera.Project(point, pixel) == false || glm::distance(pixel, from) <= farthest) continue;
				farthest = glm::distance(pixel, from);
				best = around;
			}
			return best;
		}

		std::string Text(const char* format, float value)
		{
			char text[64];
			std::snprintf(text, sizeof(text), format, value + 0.0f);
			return text;
		}
	}

	// -----------------------------------------------------------------------------------------------------------------

	glm::vec3 PartView::Centre() const
	{
		return bone.ToModel(data.position);
	}

	glm::quat PartView::Rotation() const
	{
		return bone.rotation * MathHelper::GetRotationQuaternion(data.rotation);
	}

	// Corner i is on the positive side of an axis when that axis' bit is set.
	std::vector<glm::vec3> PartView::Corners() const
	{
		const glm::vec3 centre = Centre();
		const glm::quat rotation = Rotation();

		std::vector<glm::vec3> corners;
		for (int i = 0; i < 8; ++i)
			corners.push_back(centre + rotation * (data.size * 0.5f * glm::vec3(i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f)));
		return corners;
	}

	JointView ViewJoint(const PartView& part)
	{
		JointView joint;
		const glm::quat own = ConstraintFrame(part.data.constraintRotation);

		BodyPart body;
		body.data = part.data;
		joint.kind = JointKindOf(body);
		joint.pivot = part.bone.position;
		joint.frame = part.restRotation * own;
		joint.now = SplitSwingTwist(glm::normalize(glm::inverse(joint.frame) * part.bone.rotation * own));

		// The limb goes from the joint to the middle of its box; a box around the joint counts along its longest side.
		const glm::vec3 size = part.data.size;
		const int longest = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
		const glm::mat3 box = glm::mat3_cast(MathHelper::GetRotationQuaternion(part.data.rotation));
		glm::vec3 limb = part.data.position;
		if (glm::length(limb) < 0.03f) limb = box[longest];
		limb = glm::normalize(limb);

		float half = 0.0f;
		for (int axis = 0; axis < 3; ++axis)
			half += std::abs(glm::dot(limb, box[axis])) * size[axis] * 0.5f;

		joint.limbNow = part.bone.rotation * limb;
		joint.length = std::clamp((std::abs(glm::dot(limb, part.data.position)) + half) * 0.85f, 0.1f, 0.6f);
		if (joint.kind == JointKind::Stiff) joint.length = std::min(joint.length, 0.32f);

		const glm::vec3 inFrame = glm::inverse(own) * limb;
		joint.limb = inFrame;
		joint.bends = std::abs(inFrame.x) < 0.6f;
		const glm::vec3 across(0.0f, inFrame.y, inFrame.z);
		joint.zero = joint.bends && glm::length(across) > 0.01f ? glm::normalize(across) : glm::vec3(0.0f, 1.0f, 0.0f);

		return joint;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Handles

	std::vector<PartHandle> HandlesOf(const PartView& part, Tool tool, const PreviewCamera& camera)
	{
		std::vector<PartHandle> handles;

		const glm::vec3 centre = part.Centre();
		const glm::quat rotation = part.Rotation();
		const float reach = GizmoPixels * PixelUnit() * camera.PixelSize(centre);
		glm::vec2 middle;
		if (camera.Project(centre, middle) == false) return handles;

		const auto dot = [&](const std::string& name, const glm::vec3& point, const glm::vec4& color)
		{
			PartHandle handle;
			handle.name = name;
			handle.color = color;
			if (camera.Project(point, handle.grip) == false) return;
			handle.path = { handle.grip };
			handles.push_back(handle);
		};

		if (tool == Tool::Size)
		{
			std::vector<glm::vec2> corners;
			for (const glm::vec3& corner : part.Corners())
			{
				glm::vec2 pixel;
				if (camera.Project(corner, pixel)) corners.push_back(pixel);
			}
			const std::vector<glm::vec2> hull = Hull(corners);

			for (int i = 0; i < 6; ++i)
			{
				const glm::vec3 normal = rotation * Unit(i / 2, i % 2 ? -1.0f : 1.0f);
				const glm::vec3 face = centre + normal * part.data.size[i / 2] * 0.5f;
				const glm::vec3 point = face + normal * (15.0f * PixelUnit() * camera.PixelSize(face));

				// A face turned away has its handle only where it shows beside the box.
				glm::vec2 pixel;
				if (camera.Project(point, pixel) == false) continue;
				if (glm::dot(normal, camera.position - face) <= 0.0f && Inside(hull, pixel)) continue;

				dot(FaceNames[i], point, Paint::Light);
			}
		}
		else if (tool == Tool::Move)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				PartHandle handle;
				handle.name = MoveNames[axis];
				handle.color = AxisColors[axis];

				glm::vec2 from, to;
				const glm::vec3 way = rotation * Unit(axis);
				if (camera.Project(centre + way * reach * 0.16f, from) == false || camera.Project(centre + way * reach, to) == false) continue;
				if (glm::distance(from, to) < 22.0f * PixelUnit()) continue;   // it points at the camera

				handle.path = { from, to };
				handle.grip = glm::mix(from, to, 0.8f);
				handles.push_back(handle);
			}
			dot("move", centre, Paint::Light);
		}
		else if (tool == Tool::Turn)
		{
			const glm::vec3 eye = glm::normalize(camera.position - centre);
			for (int axis = 0; axis < 3; ++axis)
			{
				const glm::vec3 u = rotation * Unit((axis + 1) % 3), v = rotation * Unit((axis + 2) % 3);

				// The half of the ring that faces the camera.
				const float front = std::atan2(glm::dot(eye, v), glm::dot(eye, u));
				PartHandle handle;
				handle.name = TurnNames[axis];
				handle.color = AxisColors[axis];
				for (int i = 0; i <= 40; ++i)
				{
					const float angle = front + glm::pi<float>() * (i / 40.0f - 0.5f);
					glm::vec2 pixel;
					if (camera.Project(centre + (u * std::cos(angle) + v * std::sin(angle)) * reach, pixel))
						handle.path.push_back(pixel);
				}
				if (handle.path.size() < 2) continue;

				// Where it is taken best: away from the other rings, which it crosses in front of the middle.
				handle.grip = handle.path[handle.path.size() * 3 / 10];
				handles.push_back(handle);
			}
		}
		else if (part.hasJoint)
		{
			const JointView joint = ViewJoint(part);
			const glm::vec3 sector = SectorCentre(joint);
			const glm::vec3 limits = part.data.twistParameters;

			dot("twistMin", sector + TwistPoint(joint, limits.x, SectorRadius(joint)), Paint::Light);
			dot("twistMax", sector + TwistPoint(joint, limits.y, SectorRadius(joint)), Paint::Light);
			if (Swings(joint))
				dot("swing", joint.pivot + joint.frame * LimbDirection(joint, MiddleTwist(limits), SwingWay(joint, limits, camera), limits.z) * joint.length, Paint::Light);
		}

		return handles;
	}

	std::string HandleAt(const std::vector<PartHandle>& handles, const glm::vec2& pixel)
	{
		std::string found;
		float best = GrabPixels * PixelUnit();

		for (const PartHandle& handle : handles)
		{
			// Dots go before the lines that pass under them.
			const float distance = DistanceToPath(handle.path, pixel) * (handle.path.size() == 1 ? 0.6f : 1.0f);
			if (distance >= best) continue;
			best = distance;
			found = handle.name;
		}
		return found;
	}

	bool DragHandle(const PartView& part, const std::string& handle, const PreviewCamera& camera,
		const glm::vec2& fromPixel, const glm::vec2& toPixel, HitboxData& data)
	{
		data = part.data;

		const glm::vec3 eye = camera.position;
		const glm::vec3 from = camera.RayDirection(fromPixel);
		const glm::vec3 to = camera.RayDirection(toPixel);
		const glm::vec3 view = glm::normalize(camera.target - eye);
		const glm::vec3 centre = part.Centre();
		const glm::quat rotation = part.Rotation();

		// The angle that a drag covers around an axis through a point.
		const auto turned = [&](const glm::vec3& origin, const glm::vec3& axis, const glm::vec3& u, float radius)
		{
			const glm::vec3 toEye = glm::normalize(eye - origin);
			if (std::abs(glm::dot(toEye, axis)) < 0.2f)
			{
				// Seen from its edge a circle is a line: moving along it turns it.
				const glm::vec3 way = glm::normalize(glm::cross(axis, toEye));
				const glm::vec3 delta = OnPlane(origin, view, eye, to) - OnPlane(origin, view, eye, from);
				return glm::degrees(glm::dot(delta, way) / std::max(0.01f, radius));
			}

			const glm::vec3 v = glm::cross(axis, u);
			const auto angle = [&](const glm::vec3& ray)
			{
				const glm::vec3 arm = OnPlane(origin, axis, eye, ray) - origin;
				return glm::degrees(std::atan2(glm::dot(arm, v), glm::dot(arm, u)));
			};
			return std::remainder(angle(to) - angle(from), 360.0f);
		};

		const int face = IndexOf(FaceNames, handle);
		const int move = IndexOf(MoveNames, handle);
		const int turn = IndexOf(TurnNames, handle);

		if (handle == "move")
		{
			const glm::vec3 delta = OnPlane(centre, view, eye, to) - OnPlane(centre, view, eye, from);
			data.position += glm::inverse(part.bone.rotation) * delta;
		}
		else if (move >= 0)
		{
			const glm::vec3 way = rotation * Unit(move);
			const float delta = AlongAxis(centre, way, eye, to) - AlongAxis(centre, way, eye, from);
			data.position += glm::inverse(part.bone.rotation) * way * delta;
		}
		else if (face >= 0)
		{
			const int axis = face / 2;
			const glm::vec3 outward = Unit(axis, face % 2 ? -1.0f : 1.0f);
			const glm::vec3 world = rotation * outward;
			const float delta = AlongAxis(centre, world, eye, to) - AlongAxis(centre, world, eye, from);

			// The opposite face stays where it is.
			const float size = std::max(MinSide, data.size[axis] + delta);
			data.position += MathHelper::GetRotationQuaternion(data.rotation) * outward * ((size - data.size[axis]) * 0.5f);
			data.size[axis] = size;
		}
		else if (turn >= 0)
		{
			const float radius = GizmoPixels * PixelUnit() * camera.PixelSize(centre);
			const float degrees = turned(centre, rotation * Unit(turn), rotation * Unit((turn + 1) % 3), radius);
			const glm::quat own = MathHelper::GetRotationQuaternion(data.rotation) * glm::angleAxis(glm::radians(degrees), Unit(turn));
			if (std::abs(degrees) > 0.0001f)
				data.rotation = MathHelper::ToYawPitchRoll(own);
		}
		else if (part.hasJoint && (handle == "twistMin" || handle == "twistMax"))
		{
			const JointView joint = ViewJoint(part);
			const float delta = turned(SectorCentre(joint), joint.frame * Unit(0), joint.frame * joint.zero, SectorRadius(joint));
			if (handle == "twistMin") data.twistParameters.x = std::clamp(data.twistParameters.x + delta, -180.0f, 0.0f);
			else data.twistParameters.y = std::clamp(data.twistParameters.y + delta, 0.0f, 180.0f);
		}
		else if (part.hasJoint && handle == "swing")
		{
			const JointView joint = ViewJoint(part);
			const float around = glm::radians(SwingWay(joint, data.twistParameters, camera));
			const glm::vec3 axis = joint.frame * glm::vec3(0.0f, std::cos(around), std::sin(around));
			glm::vec3 side = joint.frame * LimbDirection(joint, MiddleTwist(data.twistParameters), 0.0f, 0.0f);
			side = glm::normalize(side - axis * glm::dot(side, axis));
			const float delta = turned(joint.pivot, axis, side, joint.length);
			data.twistParameters.z = std::clamp(data.twistParameters.z + delta, 0.0f, 180.0f);
		}
		else
			return false;

		for (glm::vec3* vector : { &data.size, &data.position, &data.rotation, &data.twistParameters })
			for (int i = 0; i < 3; ++i)
				(*vector)[i] = std::isfinite((*vector)[i]) ? std::round((*vector)[i] * 10000.0f) / 10000.0f : 0.0f;

		return true;
	}

	std::string HandleValue(const HitboxData& before, const PartView& part, const std::string& handle)
	{
		const HitboxData& data = part.data;

		const int face = IndexOf(FaceNames, handle);
		if (face >= 0) return Text("%.1f cm", data.size[face / 2] * 100.0f);

		if (handle == "move" || IndexOf(MoveNames, handle) >= 0)
		{
			const float moved = glm::distance(before.position, data.position);
			return moved < 0.0005f ? std::string() : Text("%.1f cm", moved * 100.0f);
		}

		if (IndexOf(TurnNames, handle) >= 0)
		{
			const glm::quat turn = glm::inverse(MathHelper::GetRotationQuaternion(before.rotation)) * MathHelper::GetRotationQuaternion(data.rotation);
			const float degrees = glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(turn.w))));
			return degrees < 0.05f ? std::string() : Text("%.0f\xC2\xB0", degrees);
		}

		if (part.hasJoint == false) return std::string();
		if (handle == "swing") return Text("Swing %.0f\xC2\xB0", data.twistParameters.z);

		const bool bends = ViewJoint(part).bends;
		const float value = handle == "twistMin" ? data.twistParameters.x : data.twistParameters.y;
		return Text(bends ? "Bend %.0f\xC2\xB0" : "Twist %.0f\xC2\xB0", value);
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Drawing

	void DrawBox(PreviewOverlay& overlay, const PreviewCamera& camera, const PartView& part, BoxLook look, float seen)
	{
		const std::vector<glm::vec3> corners = part.Corners();
		glm::vec2 pixels[8];
		for (int i = 0; i < 8; ++i)
			if (camera.Project(corners[i], pixels[i]) == false) return;

		glm::vec4 color = Paint::Calm;
		float fill = 0.13f, edge = 0.62f, width = 1.5f;
		switch (look)
		{
			case BoxLook::Calm: break;
			case BoxLook::Back: fill = 0.0f; edge = 0.13f; width = 1.2f; break;
			case BoxLook::Hovered: color = glm::vec4(0.86f, 0.92f, 1.0f, 1.0f); fill = 0.3f; edge = 1.0f; width = 2.0f; break;
			case BoxLook::Selected: color = Paint::Accent; fill = 0.24f; edge = 1.0f; width = 2.2f; break;
		}
		if (look == BoxLook::Calm || look == BoxLook::Back)
		{
			fill *= glm::mix(0.15f, 1.0f, seen);
			edge *= glm::mix(0.25f, 1.0f, seen);
		}

		const glm::vec3 centre = part.Centre();
		const glm::quat rotation = part.Rotation();
		bool front[6];
		for (int i = 0; i < 6; ++i)
		{
			const int axis = i / 2, bit = 1 << axis;
			const glm::vec3 normal = rotation * Unit(axis, i % 2 ? -1.0f : 1.0f);
			front[i] = glm::dot(normal, camera.position - (centre + normal * part.data.size[axis] * 0.5f)) > 0.0f;
			if (front[i] == false || fill <= 0.0f) continue;

			const int u = 1 << ((axis + 1) % 3), v = 1 << ((axis + 2) % 3), base = i % 2 ? 0 : bit;
			const glm::vec4 paint = Paint::Faded(color, fill * (1.0f + 0.35f * normal.y));   // faces that look up are lighter
			overlay.Triangle(pixels[base], pixels[base | u], pixels[base | u | v], paint);
			overlay.Triangle(pixels[base], pixels[base | u | v], pixels[base | v], paint);
		}

		// An edge shows when one of its two faces does.
		for (int axis = 0; axis < 3; ++axis)
			for (int side = 0; side < 4; ++side)
			{
				const int a = (axis + 1) % 3, b = (axis + 2) % 3;
				const bool highA = side & 1, highB = side & 2;
				if (front[a * 2 + (highA ? 0 : 1)] == false && front[b * 2 + (highB ? 0 : 1)] == false) continue;

				const int base = (highA ? 1 << a : 0) | (highB ? 1 << b : 0);
				overlay.Line(pixels[base], pixels[base | 1 << axis], Paint::Faded(color, edge), width);
			}
	}

	void DrawLimits(PreviewOverlay& overlay, const PreviewCamera& camera, const PartView& part)
	{
		if (part.hasJoint == false) return;

		const JointView joint = ViewJoint(part);
		const glm::vec3 limits = part.data.twistParameters;

		glm::vec2 pivot;
		if (camera.Project(joint.pivot, pivot) == false) return;

		// Every surface is laid down once, whichever way it is seen, so nothing in it is darker than the rest.
		const auto surface = [&](const std::vector<glm::vec2>& rim, const glm::vec2& hub, float strength, bool closed)
		{
			for (size_t i = 0; i + 1 < rim.size() + (closed ? 1 : 0); ++i)
				overlay.Triangle(hub, rim[i], rim[(i + 1) % rim.size()], Paint::Faded(Paint::Joint, strength));
		};

		if (Swings(joint))
		{
			// The part of a sphere that the limb can reach, and the walls from the joint to its border.
			const Reach& reach = ReachOf(joint, limits);
			const auto place = [&](const glm::vec3& direction) { return joint.pivot + joint.frame * direction * joint.length; };
			const auto faces = [&](const glm::vec3& direction) { return glm::dot(joint.frame * direction, camera.position - place(direction)) > 0.0f; };

			for (size_t i = 0; i + 2 < reach.triangles.size(); i += 3)
			{
				glm::vec2 a, b, c;
				if (camera.Project(place(reach.triangles[i]), a) && camera.Project(place(reach.triangles[i + 1]), b) && camera.Project(place(reach.triangles[i + 2]), c))
					overlay.Triangle(a, b, c, Paint::Faded(Paint::Joint, faces(reach.triangles[i]) ? 0.15f : 0.07f));
			}

			for (const std::vector<glm::vec3>& border : reach.borders)
			{
				std::vector<glm::vec2> rim;
				for (const glm::vec3& direction : border)
				{
					glm::vec2 pixel;
					if (camera.Project(place(direction), pixel) == false) return;
					rim.push_back(pixel);
				}
				surface(rim, pivot, 0.05f, false);

				// Lines from the joint to where the walls turn away.
				const auto side = [&](size_t i)
				{
					const glm::vec2 a = rim[i] - pivot, b = rim[(i + 1) % rim.size()] - pivot;
					return a.x * b.y - a.y * b.x > 0.0f;
				};
				glm::vec2 last(-10000.0f);
				for (size_t i = 0; i + 2 < rim.size(); ++i)
					if (side(i) != side(i + 1) && glm::distance(last, rim[i + 1]) > 40.0f * overlay.Unit())
					{
						last = rim[i + 1];
						overlay.Line(pivot, last, Paint::Faded(Paint::Joint, 0.5f), 1.4f);
					}

				// The border in runs that are in front or behind.
				for (size_t from = 0; from + 1 < border.size();)
				{
					const bool front = faces(border[from]);
					size_t to = from + 1;
					while (to + 1 < border.size() && faces(border[to]) == front)
						++to;
					overlay.Path(std::vector<glm::vec2>(rim.begin() + from, rim.begin() + to + 1), Paint::Faded(Paint::Joint, front ? 0.95f : 0.4f), front ? 2.2f : 1.4f);
					from = to;
				}
			}
		}

		if (joint.bends == false || Swings(joint) == false)
		{
			const glm::vec3 centre = SectorCentre(joint);
			const float radius = SectorRadius(joint);
			glm::vec2 hub;
			if (camera.Project(centre, hub) == false) return;

			// What the sector at the limb's end belongs to.
			if (joint.bends == false)
				overlay.Line(pivot, hub, Paint::Faded(Paint::Joint, 0.4f), 1.4f);

			std::vector<glm::vec2> arc;
			const int steps = std::max(2, static_cast<int>((limits.y - limits.x) / 4.0f));
			for (int i = 0; i <= steps; ++i)
			{
				glm::vec2 pixel;
				if (camera.Project(centre + TwistPoint(joint, glm::mix(limits.x, limits.y, static_cast<float>(i) / steps), radius), pixel) == false) return;
				arc.push_back(pixel);
			}

			surface(arc, hub, 0.26f, false);
			std::vector<glm::vec2> outline = arc;
			outline.push_back(hub);
			overlay.Path(outline, Paint::Faded(Paint::Joint, 0.95f), 2.2f, true);

			// Where the twist is now.
			glm::vec2 now;
			if (joint.bends == false && camera.Project(centre + TwistPoint(joint, joint.now.twist, radius), now))
				overlay.Line(hub, now, Paint::Light, 2.4f);
		}

		// The way the limb goes now; red when that is outside the limits.
		const bool outside = joint.now.twist < limits.x - 2.0f || joint.now.twist > limits.y + 2.0f || joint.now.swing > limits.z + 2.0f;
		glm::vec2 tip;
		if (camera.Project(joint.pivot + joint.limbNow * joint.length, tip))
		{
			overlay.Line(pivot, tip, Paint::Dark, 5.0f);
			overlay.Line(pivot, tip, outside ? Paint::Alarm : Paint::Light, 2.6f);
			overlay.Dot(tip, 3.4f, outside ? Paint::Alarm : Paint::Light);
		}
		overlay.Dot(pivot, 5.0f, Paint::Dark);
		overlay.Dot(pivot, 3.4f, Paint::Joint);
	}

	void DrawHandles(PreviewOverlay& overlay, const PartView& part, Tool tool, const std::vector<PartHandle>& handles, const std::string& hovered)
	{
		// The hovered one last, over the others.
		for (int pass = 0; pass < 2; ++pass)
			for (const PartHandle& handle : handles)
			{
				const bool hover = handle.name == hovered;
				if (hover != (pass == 1)) continue;

				const glm::vec4 color = hover ? Paint::Hover : handle.color;
				if (handle.path.size() == 1)
					overlay.Handle(handle.grip, hover ? 7.5f : 5.8f, color);
				else if (tool == Tool::Move)
					overlay.Arrow(handle.path.front(), handle.path.back(), color, hover ? 4.2f : 3.2f);
				else
				{
					overlay.Path(handle.path, Paint::Faded(Paint::Dark, 0.7f), hover ? 6.4f : 5.2f);
					overlay.Path(handle.path, color, hover ? 4.2f : 3.0f);
				}
			}
	}
}
