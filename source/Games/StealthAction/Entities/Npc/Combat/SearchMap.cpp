#include "SearchMap.h"
#include "CombatPlaces.h"

#include <Entity.h>
#include <Level.hpp>
#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <RandomHelper.h>
#include <Time.hpp>

#include <algorithm>
#include <queue>

static constexpr float maxWalkDistance = 60.0f; // the map does not go further than this
static constexpr float maxPullDistance = 60.0f; // whoever is further away from the target is pulled to this circle around it
static constexpr float viewDistance = 18.0f;

static float GetFlatDistance(const vec3& a, const vec3& b)
{
	return distance(MathHelper::XZ(a), MathHelper::XZ(b));
}

// How far it is to walk from a cell of the NavGrid to all the others, up to maxDistance. Always goes on from the one with the
// shortest way.
static std::vector<float> GetWalkDistances(int fromCell, float maxDistance)
{
	std::vector<float> walkDistances(NavGrid::CellCount(), maxDistance);
	walkDistances[fromCell] = 0.0f;

	using Step = std::pair<float, int>; // walking distance, cell
	std::priority_queue<Step, std::vector<Step>, std::greater<Step>> open;
	open.push({ 0.0f, fromCell });

	while (open.empty() == false)
	{
		const auto [walkDistance, index] = open.top();
		open.pop();

		if (walkDistance > walkDistances[index]) continue; // there was a shorter way

		const NavGrid::Cell& cell = NavGrid::GetCell(index);

		for (int next : cell.link)
		{
			if (next < 0) continue;

			const float nextDistance = walkDistance + distance(cell.floor, NavGrid::GetCell(next).floor);

			if (nextDistance >= walkDistances[next]) continue;

			walkDistances[next] = nextDistance;
			open.push({ nextDistance, next });
		}
	}

	return walkDistances;
}

// The nearest place to the position that the guard can walk to. Not the position itself when that is on a roof, for example.
static vec3 FindReachablePlace(const vec3& position, const vec3& guardPosition)
{
	const int cell = NavGrid::FindCell(position, 2.5f);
	const int guardCell = NavGrid::FindCell(guardPosition, 2.5f);

	if (guardCell < 0) return position;

	std::vector<char> isKnown(NavGrid::CellCount(), false);
	std::vector<int> reachable = { guardCell }; // grows while it goes on from cell to cell
	isKnown[guardCell] = true;

	int nearest = guardCell;

	for (size_t i = 0; i < reachable.size() && nearest != cell; i++)
	{
		const NavGrid::Cell& current = NavGrid::GetCell(reachable[i]);

		if (reachable[i] == cell || distance(current.floor, position) < distance(NavGrid::GetCell(nearest).floor, position))
			nearest = reachable[i];

		for (int next : current.link)
		{
			if (next < 0 || isKnown[next]) continue;

			isKnown[next] = true;
			reachable.push_back(next);
		}
	}

	return NavGrid::GetCell(nearest).floor;
}

// It ran in this direction when it was seen last. Goes on from there from cell to cell, but not back to where it came from, and
// stops where a big room begins. The target is somewhere in there, so the place is the middle of it.
static vec3 GuessWhereItRan(const vec3& from, const vec3& velocity)
{
	const vec3 flatVelocity = MathHelper::XZ(velocity);
	const vec3 runDirection = length(flatVelocity) > 0.5f ? normalize(flatVelocity) : vec3(); // it stood: any way
	const int first = NavGrid::FindCell(from, 2.5f);

	if (first < 0) return from;

	const auto isBehind = [&](int cell)
	{
		const vec3 direction = MathHelper::Normalized(MathHelper::XZ(NavGrid::GetCell(cell).floor - from));
		return dot(direction, runDirection) < -0.3f;
	};

	std::vector<char> isKnown(NavGrid::CellCount(), false);
	std::vector<int> ahead = { first };
	std::vector<int> behind; // the ways back, they are closed
	std::vector<int> reached = { first };
	isKnown[first] = true;

	const auto goOn = [&](const std::vector<int>& border, bool back)
	{
		std::vector<int> next;

		for (int cell : border)
		{
			for (int neighbour : NavGrid::GetCell(cell).link)
			{
				if (neighbour < 0 || isKnown[neighbour] || (back && isBehind(neighbour) == false)) continue;

				isKnown[neighbour] = true;
				next.push_back(neighbour);
			}
		}

		return next;
	};

	for (int neighbour : NavGrid::GetCell(first).link)
	{
		if (neighbour < 0 || isBehind(neighbour) == false) continue;

		isKnown[neighbour] = true;
		behind.push_back(neighbour);
	}

	for (int step = 0; step < 30; step++)
	{
		behind = goOn(behind, true);
		ahead = goOn(ahead, false);

		if (ahead.empty() || ahead.size() > 25) break; // a dead end, or a big room

		reached.insert(reached.end(), ahead.begin(), ahead.end());
	}

	vec3 middle = vec3();

	for (int cell : reached)
		middle += NavGrid::GetCell(cell).floor / (float)reached.size();

	const int nearest = *std::min_element(reached.begin(), reached.end(), [&](int a, int b)
	{
		return distance(NavGrid::GetCell(a).floor, middle) < distance(NavGrid::GetCell(b).floor, middle);
	});

	return NavGrid::GetCell(nearest).floor;
}

// Not more than 3 cells wide, and one can walk through it.
static bool IsDoorway(int cell)
{
	const auto getWidth = [&](int direction)
	{
		int width = 0;

		for (int next = NavGrid::GetCell(cell).link[direction]; next >= 0 && width < 3; next = NavGrid::GetCell(next).link[direction])
			width++;

		return width;
	};

	for (int along = 0; along < 4; along++)
	{
		const int across = (along + 2) % 4;
		const bool isWay = getWidth(along) > 0 && getWidth(along + 4) > 0;

		if (isWay && 1 + getWidth(across) + getWidth(across + 4) <= 3) return true;
	}

	return false;
}

void SearchMap::Start(const vec3& lostPosition, const vec3& velocity, double lostTime, const vec3& guardPosition)
{
	this->lostPosition = lostPosition;
	this->lostTime = lostTime;

	start = FindReachablePlace(lostPosition, guardPosition);
	wasAtStart = false;

	escape = GuessWhereItRan(start, velocity);
	wasAtEscape = distance(escape, start) < 3.0f;

	lookedTimes.clear();
	Build();
}

void SearchMap::Build()
{
	cells.clear();

	const int startCell = NavGrid::FindCell(start, 2.5f);

	if (startCell >= 0)
	{
		const std::vector<float> walkDistances = GetWalkDistances(startCell, maxWalkDistance);

		for (int index = 0; index < (int)walkDistances.size(); index++)
		{
			if (walkDistances[index] < maxWalkDistance)
				cells.push_back({ index, NavGrid::GetCell(index).floor, walkDistances[index], IsDoorway(index) });
		}

		std::stable_sort(cells.begin(), cells.end(), [](const Cell& a, const Cell& b) { return a.walkDistance < b.walkDistance; });
	}

	lookedTimes.resize(cells.size(), -1.0);
}

bool SearchMap::CanBeReachedFrom(const vec3& position) const
{
	return GetWalkDistance(position, start) >= 0.0f;
}

void SearchMap::Look(const std::vector<Eyes>& eyes)
{
	if (cells.empty() && lostTime >= 0.0)
		Build(); // it was loaded

	for (const Eyes& eye : eyes)
	{
		if (distance(eye.position, start) < 3.0f) wasAtStart = true;
		if (distance(eye.position, escape) < 3.0f) wasAtEscape = true;
	}

	const size_t cellsToTest = std::min<size_t>(cells.size(), 300);
	int traces = 0;

	for (size_t i = 0; i < cellsToTest && traces < 64; i++)
	{
		nextCell = (nextCell + 1) % cells.size();

		if (lookedTimes[nextCell] >= 0.0 && Time::GameTime - lookedTimes[nextCell] < 2.0) continue;

		const vec3 point = cells[nextCell].floor + vec3(0, 1.0f, 0);

		for (const Eyes& eye : eyes)
		{
			const float pointDistance = distance(eye.position, point);

			if (pointDistance > viewDistance) continue;
			if (dot(eye.forward, (point - eye.position) / std::max(pointDistance, 0.01f)) < cos(glm::radians(50.0f))) continue;

			traces++;

			if (Physics::LineTrace(eye.position, point, BodyType::WorldOpaque).hasHit) continue;

			lookedTimes[nextCell] = Time::GameTime;
			break;
		}
	}
}

void SearchMap::LookAt(const vec3& place)
{
	if (distance(place, start) < 2.0f) wasAtStart = true;
	if (distance(place, escape) < 2.0f) wasAtEscape = true;

	for (size_t i = 0; i < cells.size(); i++)
	{
		if (distance(cells[i].floor, place) < 2.0f)
			lookedTimes[i] = Time::GameTime;
	}
}

bool SearchMap::WasSeen(const vec3& place, float seconds) const
{
	for (size_t i = 0; i < cells.size(); i++)
	{
		if (cells[i].floor == place)
			return lookedTimes[i] >= 0.0 && Time::GameTime - lookedTimes[i] < seconds;
	}

	return false;
}

bool SearchMap::GetLead(vec3& place) const
{
	place = wasAtStart ? escape : start;

	return wasAtStart == false || wasAtEscape == false;
}

bool SearchMap::CanBeAt(const Cell& cell) const
{
	const float walkedSince = 8.0f + 5.0f * (float)(Time::GameTime - lostTime);

	return cell.walkDistance < walkedSince;
}

// New ground is worth the most. What they have looked at slowly gets worth a second look.
float SearchMap::GetWorth(size_t cell) const
{
	if (lookedTimes[cell] < 0.0) return 1.0f;

	return std::min(0.2f, (float)(Time::GameTime - lookedTimes[cell]) / 150.0f);
}

// The average, so that a narrow corridor is worth as much as an open place.
float SearchMap::GetWorthAround(const vec3& place) const
{
	float worth = 0.0f;
	int count = 0;

	for (size_t i = 0; i < cells.size(); i++)
	{
		if (distance(cells[i].floor, place) > 5.0f) continue;

		worth += GetWorth(i);
		count++;
	}

	return count > 0 ? worth / count : 0.0f;
}

float SearchMap::GetNewPart(const vec3& place, float radius) const
{
	int count = 0;
	int newCells = 0;

	for (size_t i = 0; i < cells.size() && CanBeAt(cells[i]); i++)
	{
		if (distance(cells[i].floor, place) > radius) continue;

		count++;

		if (lookedTimes[i] < 0.0)
			newCells++;
	}

	return count > 0 ? (float)newCells / count : 0.0f;
}

bool SearchMap::IsWorthWatching(const vec3& doorway) const
{
	return GetNewPart(doorway, 8.0f) > 0.2f;
}

bool SearchMap::FindDoorway(const SearchPlaceQuery& query, vec3& place, vec3& doorway) const
{
	const Cell* best = nullptr;
	float bestScore = 0.0f;

	for (size_t i = 0; i < cells.size() && CanBeAt(cells[i]); i++)
	{
		const vec3 candidate = cells[i].floor;

		if (cells[i].isDoorway == false) continue;

		const bool isTaken = std::any_of(query.takenPlaces.begin(), query.takenPlaces.end(), [&](const vec3& taken) { return GetFlatDistance(taken, candidate) < 6.0f; });

		if (isTaken) continue;

		float score = 1.0f / (1.0f + distance(query.position, candidate) / 20.0f);

		if (score <= bestScore) continue;

		score *= GetNewPart(candidate, 8.0f);

		if (score > bestScore)
		{
			bestScore = score;
			best = &cells[i];
		}
	}

	if (best == nullptr || IsWorthWatching(best->floor) == false) return false;

	doorway = best->floor;
	place = doorway;

	// He stands a step in front of it.
	for (int next : NavGrid::GetCell(best->navCell).link)
	{
		if (next >= 0 && distance(NavGrid::GetCell(next).floor, query.position) < distance(place, query.position))
			place = NavGrid::GetCell(next).floor;
	}

	return true;
}

// The nearest one.
bool SearchMap::FindEdge(const vec3& position, vec3& edge) const
{
	std::vector<char> wasSeen(NavGrid::CellCount(), false);

	for (size_t i = 0; i < cells.size(); i++)
		wasSeen[cells[i].navCell] = lookedTimes[i] >= 0.0;

	float nearest = 25.0f;
	bool found = false;

	for (size_t i = 0; i < cells.size() && CanBeAt(cells[i]); i++)
	{
		const float edgeDistance = distance(cells[i].floor, position);

		if (lookedTimes[i] >= 0.0 || edgeDistance < 2.0f || edgeDistance >= nearest) continue;

		const auto& links = NavGrid::GetCell(cells[i].navCell).link;
		const bool isEdge = std::any_of(std::begin(links), std::end(links), [&](int next) { return next >= 0 && wasSeen[next]; });

		if (isEdge == false) continue;

		nearest = edgeDistance;
		edge = cells[i].floor + vec3(0, 1.2f, 0);
		found = true;
	}

	return found;
}

bool SearchMap::FindPlace(const SearchPlaceQuery& query, vec3& place) const
{
	return FindPlace(query, query.spacing, place) || FindPlace(query, 2.0f, place); // there is not much space
}

bool SearchMap::FindPlace(const SearchPlaceQuery& query, float spacing, vec3& place) const
{
	const Entity* target = Level::Current->FindEntityWithId(query.targetId);
	const int targetCell = target ? NavGrid::FindCell(target->Position, 2.5f) : -1;
	const int guardCell = NavGrid::FindCell(query.position, 2.5f);

	std::vector<float> distancesToTarget; // empty = it is where nobody can go

	if (targetCell >= 0 && guardCell >= 0)
		distancesToTarget = GetWalkDistances(targetCell, maxPullDistance);

	const size_t count = std::partition_point(cells.begin(), cells.end(), [&](const Cell& cell) { return CanBeAt(cell); }) - cells.begin();

	float bestScore = 0.0f;

	for (int i = 0; i < 400 && count > 0; i++)
	{
		const Cell& cell = cells[RandomHelper::RandomInt() % count];
		const vec3 candidate = cell.floor;

		const bool isTaken = std::any_of(query.takenPlaces.begin(), query.takenPlaces.end(), [&](const vec3& taken) { return GetFlatDistance(taken, candidate) < spacing; });

		if (isTaken || GetFlatDistance(candidate, query.position) < 3.0f) continue;
		if (target && GetFlatDistance(candidate, target->Position) < query.minTargetDistance) continue;

		float score = 1.0f / (1.0f + distance(query.position, candidate) / 20.0f);

		if (distancesToTarget.empty() == false)
		{
			// 1 = every metre of the way brings him a metre nearer to the target
			const float getsNearer = distancesToTarget[guardCell] - distancesToTarget[cell.navCell];

			score *= 1.0f + query.pull * glm::clamp(getsNearer / distance(query.position, candidate), 0.0f, 1.0f);
		}

		score *= 0.3f + RandomHelper::RandomFloat() * 0.7f; // they explore on the way, they don't go straight to it

		if (score <= bestScore) continue; // saves the slow part, the worth is never more than 1

		score *= GetWorthAround(candidate);

		if (score > bestScore)
		{
			bestScore = score;
			place = candidate;
		}
	}

	return bestScore > 0.0f;
}

float SearchMap::GetLookedPart(float radius) const
{
	int count = 0;
	int looked = 0;

	for (size_t i = 0; i < cells.size() && cells[i].walkDistance < radius; i++)
	{
		count++;

		if (lookedTimes[i] >= 0.0)
			looked++;
	}

	return count > 0 ? (float)looked / count : 1.0f;
}
