#include "FootContacts.h"

#include <algorithm>
#include <cmath>

namespace AnimStudio
{
	namespace
	{
		// Turns runs of `value` that are shorter than `shortest` samples around. In a loop a run goes over the end.
		void DropShort(std::vector<bool>& down, bool value, int shortest, bool looping)
		{
			const int count = static_cast<int>(down.size());
			int first = 0;
			while (looping && first < count && down[first] == value) ++first;
			if (first == count) return;

			for (int i = 0; i < count;)
			{
				int length = 0;
				while (i + length < count && down[(first + i + length) % count] == value) ++length;

				// Without a loop, what begins or ends with the clip may be the rest of something longer.
				const bool cut = looping == false && (i == 0 || i + length == count);
				if (length > 0 && length < shortest && cut == false)
					for (int k = 0; k < length; ++k) down[(first + i + k) % count] = !value;

				i += std::max(1, length);
			}
		}
	}

	ClipFeet FindFootContacts(const std::vector<FootPath>& feet, float duration, const FootContactOptions& options)
	{
		ClipFeet result;
		if (feet.empty() || duration <= 0.0f) return result;

		const int count = static_cast<int>(feet[0].places.size());
		const float step = duration / count;

		glm::vec3 way = glm::vec3(0.0f);
		float distance = 0.0f;
		float time = 0.0f;

		for (size_t f = 0; f < feet.size(); ++f)
		{
			const std::string& name = feet[f].name;
			const std::vector<glm::vec3>& places = feet[f].places;
			const std::vector<float>& heights = feet[f].heights;
			const float limit = *std::min_element(heights.begin(), heights.end()) + options.height;

			std::vector<bool> down(count);
			for (int i = 0; i < count; ++i) down[i] = heights[i] <= limit;

			const int shortest = static_cast<int>(std::ceil(options.shortest / step));
			DropShort(down, false, shortest, options.looping);
			DropShort(down, true, shortest, options.looping);
			const int downCount = static_cast<int>(std::count(down.begin(), down.end(), true));

			result.downShare[name] = static_cast<float>(downCount) / count;

			if (downCount == count)
			{
				result.contacts.push_back({ name, 0.0f, duration });

				const glm::vec3 moved = places.back() - places.front();
				distance += glm::length(glm::vec2(moved.x, moved.z));
				way -= moved;
				time += step * (count - 1);
				continue;
			}

			// Starting at a sample where the foot is up, no contact is cut in two by the end of a looping clip.
			int first = 0;
			while (options.looping && down[first]) ++first;

			for (int i = 0; i < count;)
			{
				const int start = (first + i) % count;
				if (down[start] == false)
				{
					++i;
					continue;
				}

				int length = 0;
				while (i + length < count && down[(first + i + length) % count]) ++length;

				const int last = (start + length - 1) % count;
				const float from = step * start;
				float to = from + step * length;
				if (to > duration + step * 0.5f) to -= duration;

				result.contacts.push_back({ name, from, std::min(to, duration) });

				if (length > 1)
				{
					const glm::vec3 moved = places[last] - places[start];
					distance += glm::length(glm::vec2(moved.x, moved.z));
					way -= moved;
					time += step * (length - 1);
				}

				i += length;
			}
		}

		result.ownSpeed = time > 0.0f ? distance / time : 0.0f;
		if (time > 0.0f) result.ownVelocity = glm::vec3(way.x, 0.0f, way.z) / time;

		return result;
	}

	ClipFeet FindFootContacts(AnimModel& model, const std::string& clip, const FootContactOptions& options)
	{
		const float duration = model.ClipDuration(clip);
		if (duration <= 0.0f) return {};

		std::vector<int> bones;
		std::vector<FootPath> feet;
		for (size_t i = 0; i < model.bones.size(); ++i)
			if (model.bones[i].role == BoneRole::Foot)
			{
				bones.push_back(static_cast<int>(i));
				feet.push_back({ model.bones[i].name });
			}

		if (feet.empty()) return {};

		const int root = model.FindBone("root");
		const int count = std::max(2, static_cast<int>(std::ceil(duration * options.samplesPerSecond)));
		std::vector<RigidTransform> pose;

		// Where each foot is, relative to the root bone: with a clip that moves its root and one that stays in place the
		// planted foot goes backwards under the character alike.
		for (int i = 0; i < count; ++i)
		{
			model.SamplePose(clip, duration / count * i, pose);

			for (size_t f = 0; f < feet.size(); ++f)
			{
				const glm::vec3 position = pose[bones[f]].position;
				feet[f].places.push_back(root >= 0 ? position - pose[root].position : position);
				feet[f].heights.push_back(position.y);
			}
		}

		return FindFootContacts(feet, duration, options);
	}
}
