#include "CombatPlaces.h"

#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Navigation/Navigation.hpp>
#include <Physics.h>

#include <algorithm>

static const vec3 crouchedHead = vec3(0, 0.7f, 0);
static const vec3 standingHead = vec3(0, 1.5f, 0);
static const vec3 gun = vec3(0, 1.3f, 0);
static const vec3 targetHead = vec3(0, 0.4f, 0); // above its position

static float GetFlatDistance(const vec3& a, const vec3& b)
{
	return distance(MathHelper::XZ(a), MathHelper::XZ(b));
}

float GetWalkDistance(const vec3& from, const vec3& to)
{
	bool reached = false;
	const std::vector<vec3> path = NavigationSystem::FindSimplePath(from, to, 1.0f, &reached);

	// Without a path he is there already, or he can't get away from where he is.
	if (reached == false || (path.empty() && distance(from, to) > 3.0f)) return -1.0f;

	float walkDistance = 0.0f;
	vec3 last = from;

	for (const vec3& point : path)
	{
		walkDistance += distance(last, point);
		last = point;
	}

	return walkDistance;
}

float GetFlatDistanceToLine(const vec3& point, const vec3& start, const vec3& end)
{
	const vec3 line = MathHelper::XZ(end - start);
	const float lineLength2 = dot(line, line);

	const float progress = lineLength2 > 0.0001f ? glm::clamp(dot(MathHelper::XZ(point - start), line) / lineLength2, 0.0f, 1.0f) : 0.0f;

	return GetFlatDistance(point, start + line * progress);
}

static bool IsVisible(const vec3& from, const vec3& to)
{
	return Physics::LineTrace(from, to, BodyType::World).hasHit == false;
}

// The cheap part. 0 = he can't use the place.
static float GetScore(const CombatPlaceSearch& search, const vec3& place)
{
	const float targetDistance = GetFlatDistance(place, search.target);

	if (targetDistance < search.minDistance || targetDistance > search.maxDistance) return 0.0f;

	for (const vec3& taken : search.takenPlaces)
	{
		if (GetFlatDistance(place, taken) < search.spacing) return 0.0f;
	}

	for (const vec3& position : search.friends)
	{
		if (GetFlatDistanceToLine(position, place, search.target) < 0.8f) return 0.0f;
	}

	// he does not run past the target to get there
	if (GetFlatDistanceToLine(search.target, search.position, place) < std::min(3.0f, search.minDistance * 0.5f)) return 0.0f;

	return 1.0f / (1.0f + distance(place, search.position) / 15.0f); // the nearer one is better
}

// The part that needs traces.
static float GetSightScore(const CombatPlaceSearch& search, const vec3& place)
{
	if (IsVisible(place + standingHead, search.target) == false) return 0.0f;

	if (search.needsClearShot && IsShotBlocked(place + gun, search.target)) return 0.0f;

	const bool hasCover = IsVisible(search.target + targetHead, place + crouchedHead) == false;

	return hasCover ? 1.0f : search.scoreWithoutCover;
}

bool FindCombatPlace(const CombatPlaceSearch& search, vec3& place)
{
	struct Candidate
	{
		vec3 place;
		float score;
	};

	std::vector<int> cells;

	if (NavGrid::IsReady())
		NavGrid::CellsInRadius(search.target, search.maxDistance, cells, 2.5f);

	std::vector<Candidate> candidates;

	for (int cell : cells)
	{
		const vec3 floor = NavGrid::GetCell(cell).floor;
		const float score = GetScore(search, floor);

		if (score > 0.0f)
			candidates.push_back({ floor, score });
	}

	std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.score > b.score; });

	if (candidates.size() > 60) // each one costs up to three traces
		candidates.resize(60);

	float bestScore = 0.0f;

	for (const Candidate& candidate : candidates)
	{
		const float score = candidate.score * GetSightScore(search, candidate.place);

		if (score > bestScore)
		{
			bestScore = score;
			place = candidate.place;
		}
	}

	return bestScore > 0.0f;
}

bool HasLowCover(const vec3& place, const vec3& target)
{
	return IsVisible(target + targetHead, place + crouchedHead) == false && IsVisible(target + targetHead, place + standingHead);
}

bool FindPlaceToBackOff(const vec3& position, const vec3& target, float step, vec3& place)
{
	const vec3 away = MathHelper::Normalized(MathHelper::XZ(position - target));

	for (float turn : { 0.0f, 40.0f, -40.0f, 80.0f, -80.0f }) // straight back, or to a side when there is no space
	{
		const int cell = NavGrid::FindCell(position + MathHelper::RotateVector(away, vec3(0, turn, 0)) * step, 1.5f);

		if (cell < 0) continue;

		const vec3 floor = NavGrid::GetCell(cell).floor;

		if (GetFlatDistance(floor, target) > GetFlatDistance(position, target) + 0.5f)
		{
			place = floor;
			return true;
		}
	}

	return false;
}

bool IsShotBlocked(const vec3& from, const vec3& target)
{
	const auto hit = Physics::SphereTrace(from, target, 0.15f, BodyType::World);

	return hit.hasHit && distance(hit.position, target) > 0.25f;
}
