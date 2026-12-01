#include "PostQuery.h"

#include <Navigation/NavGrid.h>
#include <Physics.h>

#include <algorithm>
#include <cmath>

namespace PostQuery
{
	// Where the head is, crouched and standing, above the floor of a cell.
	constexpr float CrouchedHead = 0.7f;
	constexpr float StandingHead = 1.5f;

	std::vector<int> CellsAround(const glm::vec3& center, float radius, float maxVertical)
	{
		std::vector<int> cells;
		if (NavGrid::IsReady())
			NavGrid::CellsInRadius(center, radius, cells, maxVertical);
		return cells;
	}

	bool Find(const std::vector<int>& cells, const PostSelector& selector, glm::vec3& post, float* score)
	{
		struct Scored
		{
			PostCandidate candidate;
			float value = 0.0f;
		};

		std::vector<Scored> scored;
		scored.reserve(cells.size());

		for (const int cell : cells)
		{
			Scored entry;
			entry.candidate.cell = cell;
			entry.candidate.floor = NavGrid::GetCell(cell).floor;
			entry.value = 1.0f;

			for (const PostCriterion& criterion : selector)
			{
				if (criterion.castsRays) continue;

				entry.value *= criterion.score(entry.candidate);
				if (entry.value <= 0.0f) break;
			}

			if (entry.value > 0.0f)
				scored.push_back(entry);
		}

		std::sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) { return a.value > b.value; });

		float bestValue = 0.0f;
		bool found = false;

		const size_t count = std::min<size_t>(scored.size(), MaxCandidates);
		for (size_t i = 0; i < count; ++i)
		{
			Scored& entry = scored[i];

			for (const PostCriterion& criterion : selector)
			{
				if (criterion.castsRays == false) continue;

				entry.value *= criterion.score(entry.candidate);
				if (entry.value <= 0.0f) break;
			}

			if (entry.value > bestValue)
			{
				bestValue = entry.value;
				post = entry.candidate.floor;
				found = true;
			}
		}

		if (score) *score = bestValue;
		return found;
	}

	PostCriterion DistanceBand(const glm::vec3& point, float min, float max)
	{
		return { [=](const PostCandidate& candidate)
		{
			const float distance = glm::length(glm::vec2(candidate.floor.x - point.x, candidate.floor.z - point.z));
			return distance >= min && distance <= max ? 1.0f : 0.0f;
		}, false };
	}

	PostCriterion SightTo(const glm::vec3& point, float eyeHeight)
	{
		return { [=](const PostCandidate& candidate)
		{
			const glm::vec3 eye = candidate.floor + glm::vec3(0.0f, eyeHeight, 0.0f);
			return Physics::LineTrace(eye, point, BodyType::World).hasHit ? 0.0f : 1.0f;
		}, true };
	}

	PostCriterion NotClaimed(const std::vector<glm::vec3>& claimed, float spacing)
	{
		return { [claimed, spacing](const PostCandidate& candidate)
		{
			for (const glm::vec3& other : claimed)
			{
				if (glm::length(glm::vec2(candidate.floor.x - other.x, candidate.floor.z - other.z)) < spacing)
					return 0.0f;
			}
			return 1.0f;
		}, false };
	}

	PostCriterion Near(const glm::vec3& from, float scale)
	{
		return { [=](const PostCandidate& candidate)
		{
			return 1.0f / (1.0f + glm::distance(candidate.floor, from) / scale);
		}, false };
	}

	PostCriterion AvoidsPoint(const glm::vec3& from, const glm::vec3& point, float radius)
	{
		return { [=](const PostCandidate& candidate)
		{
			// The distance of the point from the segment `from` -> candidate, on the ground.
			const glm::vec2 a(from.x, from.z), b(candidate.floor.x, candidate.floor.z), p(point.x, point.z);
			const glm::vec2 ab = b - a;
			const float lengthSquared = glm::dot(ab, ab);
			const float t = lengthSquared > 1.0e-4f ? std::clamp(glm::dot(p - a, ab) / lengthSquared, 0.0f, 1.0f) : 0.0f;
			return glm::length(p - (a + ab * t)) < radius ? 0.0f : 1.0f;
		}, false };
	}

	PostCriterion ClearOfAllies(const std::vector<glm::vec3>& allies, const glm::vec3& point, float radius)
	{
		return { [allies, point, radius](const PostCandidate& candidate)
		{
			const glm::vec2 a(candidate.floor.x, candidate.floor.z), b(point.x, point.z);
			const glm::vec2 ab = b - a;
			const float lengthSquared = glm::dot(ab, ab);

			for (const glm::vec3& ally : allies)
			{
				const glm::vec2 p(ally.x, ally.z);
				const float t = lengthSquared > 1.0e-4f ? glm::dot(p - a, ab) / lengthSquared : 0.0f;
				if (t > 0.0f && t < 1.0f && glm::length(p - (a + ab * t)) < radius)
					return 0.0f;
			}
			return 1.0f;
		}, false };
	}

	bool HasLowCover(const glm::vec3& floor, const glm::vec3& threatEye)
	{
		return Physics::LineTrace(threatEye, floor + glm::vec3(0.0f, CrouchedHead, 0.0f), BodyType::World).hasHit
			&& Physics::LineTrace(threatEye, floor + glm::vec3(0.0f, StandingHead, 0.0f), BodyType::World).hasHit == false;
	}

	PostCriterion CoverFrom(const glm::vec3& threatEye, float open)
	{
		return { [=](const PostCandidate& candidate)
		{
			return Physics::LineTrace(threatEye, candidate.floor + glm::vec3(0.0f, CrouchedHead, 0.0f), BodyType::World).hasHit ? 1.0f : open;
		}, true };
	}

	PostSelector OpenPost(const glm::vec3& point, const glm::vec3& from, float min, float max, const std::vector<glm::vec3>& claimed)
	{
		PostSelector selector;
		selector.push_back(DistanceBand(point, min, max));
		selector.push_back(NotClaimed(claimed, 1.5f));
		selector.push_back(Near(from, 10.0f));
		selector.push_back(SightTo(point));
		return selector;
	}

	PostSelector FleeSelector(const glm::vec3& from, const glm::vec3& threat, float minDistance)
	{
		PostSelector selector;
		selector.push_back(DistanceBand(threat, minDistance, 1.0e4f));
		selector.push_back(AvoidsPoint(from, threat, 4.0f));
		selector.push_back(Near(from, 10.0f));
		selector.push_back(CoverFrom(threat + glm::vec3(0.0f, 1.5f, 0.0f), 0.15f));
		return selector;
	}

	bool GroundAway(const glm::vec3& from, const glm::vec3& threat, float step, glm::vec3& ground)
	{
		const auto flat = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(glm::vec2(a.x - b.x, a.z - b.z)); };

		glm::vec3 away(from.x - threat.x, 0.0f, from.z - threat.z);
		away = glm::length(away) > 0.01f ? glm::normalize(away) : glm::vec3(0.0f, 0.0f, 1.0f);

		for (const float turn : { 0.0f, 40.0f, -40.0f, 80.0f, -80.0f })
		{
			const float radians = glm::radians(turn);
			const glm::vec3 direction(away.x * std::cos(radians) + away.z * std::sin(radians), 0.0f, away.z * std::cos(radians) - away.x * std::sin(radians));

			const int cell = NavGrid::FindCell(from + direction * step, 1.5f);
			if (cell < 0) continue;

			const glm::vec3 floor = NavGrid::GetCell(cell).floor;
			if (flat(floor, threat) > flat(from, threat) + 0.5f)
			{
				ground = floor;
				return true;
			}
		}
		return false;
	}

	bool FindOpenPost(const glm::vec3& point, const glm::vec3& from, float min, float max, glm::vec3& post)
	{
		return Find(CellsAround(point, max), OpenPost(point, from, min, max, {}), post);
	}
}
