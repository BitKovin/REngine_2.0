#include "FleeMap.h"

#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>

#include <algorithm>

static constexpr float unreachable = 1.0e9f;

static constexpr float maxDistance = 90.0f;
static constexpr float blockedDistance = 3.5f; // nobody runs past the danger this near
static constexpr float nearDistance = 12.0f; // every cell is worse here, the nearer the worse
static constexpr float trappedDistance = 20.0f; // somebody who can't go on is not safe here

static constexpr int cellsPerFrame = 2500;
static constexpr int tracesPerFrame = 300;

static float GetFlatDistance(const vec3& a, const vec3& b)
{
	return distance(MathHelper::XZ(a), MathHelper::XZ(b));
}

static const vec3& GetFloor(int cell)
{
	return NavGrid::GetCell(cell).floor;
}

// The danger can also be on a roof or where nobody can walk.
static int FindNearestCell(const vec3& position)
{
	const int cell = NavGrid::FindCell(position, 3.0f);

	if (cell >= 0) return cell;

	std::vector<int> cells;
	NavGrid::CellsInRadius(position, 10.0f, cells, 10.0f);

	const auto nearest = std::min_element(cells.begin(), cells.end(), [&](int a, int b) { return distance(GetFloor(a), position) < distance(GetFloor(b), position); });

	return nearest == cells.end() ? -1 : *nearest;
}

static float GetNearness(float distance)
{
	return std::max(0.0f, 1.0f - distance / nearDistance); // 1 = at the danger
}

// ── Making the map ───────────────────────────────────────────────────────────

void FleeMap::Start(const vec3& danger, float safeDistance)
{
	const int cell = FindNearestCell(danger);

	if (cell < 0) return;

	this->danger = danger;
	this->safeDistance = std::min(safeDistance, maxSafeDistance);
	dangerFloor = GetFloor(cell);

	next.distance.assign(NavGrid::CellCount(), unreachable);
	next.distance[cell] = 0.0f;

	open = {};
	open.push({ 0.0f, cell });
	step = Step::Distance;
}

void FleeMap::SetSafeDistance(float distance)
{
	distance = std::min(distance, maxSafeDistance);

	if (distance <= safeDistance) return;

	safeDistance = distance;

	const bool hasSight = step != Step::Distance && step != Step::Sight;

	if (isReady && hasSight)
		StartSafety(); // distance and sight stay the same
}

void FleeMap::SetCrowd(const std::vector<vec3>& people)
{
	if (isReady == false || IsWorking()) return;

	std::vector<float> newCrowd(NavGrid::CellCount(), 0.0f);

	for (const vec3& position : people)
	{
		int cell = NavGrid::FindCell(position, 2.0f);

		for (int i = 0; cell >= 0 && i < 8; i++)
		{
			newCrowd[cell] += 1.0f;
			cell = GetNextCell(cell);
		}
	}

	crowd.resize(newCrowd.size(), 0.0f);

	for (size_t i = 0; i < crowd.size(); i++)
		crowd[i] = (crowd[i] + newCrowd[i]) * 0.5f; // slowly, else they would all run from one door to the other and back

	StartSafety();
}

void FleeMap::Update()
{
	cellsLeft = cellsPerFrame;

	if (step == Step::Distance)
	{
		const bool isDone = Spread(next.distance, [&](int from, int to, float length)
		{
			return next.distance[from] + length < maxDistance ? length : unreachable;
		});

		if (isDone)
		{
			FindNarrowCells();
			next.isVisible.assign(NavGrid::CellCount(), 0);
			sightProgress = 0;
			step = Step::Sight;
		}
	}

	if (step == Step::Sight)
		UpdateSight();

	if (step == Step::Safety)
	{
		const bool isDone = Spread(next.safety, [&](int from, int to, float length)
		{
			if (GetDangerDistance(from) < blockedDistance || next.distance[to] == unreachable) return unreachable;

			float cost = next.isVisible[from] ? 1.5f : 1.0f;

			if (isNarrow[from] && crowd.empty() == false)
				cost *= 1.0f + 2.5f * crowd[from];

			return length * std::min(cost, 1.8f); // less than a metre further away from the danger is worth, so running on always pays
		});

		if (isDone)
			StartWay();
	}

	if (step == Step::Way)
	{
		// They run from "to" to "from".
		const bool isDone = Spread(next.way, [&](int from, int to, float length)
		{
			const float dangerDistance = GetDangerDistance(to);

			if (dangerDistance < blockedDistance || next.distance[to] == unreachable) return unreachable;

			float cost = next.isVisible[to] ? 6.0f : 1.0f;
			cost += 3.0f * GetNearness(dangerDistance);

			if (isNarrow[to] && crowd.empty() == false)
				cost += 2.5f * crowd[to];

			return length * cost;
		});

		if (isDone)
		{
			current = next;
			isReady = true;
			step = Step::Done;
		}
	}
}

template <typename StepCost>
bool FleeMap::Spread(std::vector<float>& values, StepCost getStepCost)
{
	while (open.empty() == false && cellsLeft > 0)
	{
		const Node node = open.top();
		open.pop();

		if (node.value > values[node.cell]) continue; // it has got a better one since

		cellsLeft--;

		for (const int neighbour : NavGrid::GetCell(node.cell).link)
		{
			if (neighbour < 0) continue;

			const float value = node.value + getStepCost(node.cell, neighbour, distance(GetFloor(node.cell), GetFloor(neighbour)));

			if (value >= values[neighbour] || value >= unreachable * 0.5f) continue;

			values[neighbour] = value;
			open.push({ value, neighbour });
		}
	}

	return open.empty();
}

void FleeMap::FindNarrowCells()
{
	reachable.clear();
	isNarrow.assign(NavGrid::CellCount(), 0);

	for (int cell = 0; cell < NavGrid::CellCount(); cell++)
	{
		if (next.distance[cell] == unreachable) continue;

		const auto& links = NavGrid::GetCell(cell).link;
		const auto neighbours = std::count_if(std::begin(links), std::end(links), [](int link) { return link >= 0; });

		reachable.push_back(cell);
		isNarrow[cell] = neighbours <= 5;
	}
}

void FleeMap::UpdateSight()
{
	vec3 eyes = dangerFloor + vec3(0, 1.5f, 0);

	if (distance(eyes, danger) > 3.0f)
		eyes = danger; // on a roof
	const size_t end = std::min(reachable.size(), sightProgress + tracesPerFrame);

	for (; sightProgress < end; sightProgress++)
	{
		const int cell = reachable[sightProgress];
		const vec3 head = GetFloor(cell) + vec3(0, 1.6f, 0);

		next.isVisible[cell] = Physics::LineTrace(eyes, head, BodyType::WorldOpaque).hasHit == false;
	}

	if (sightProgress == reachable.size())
		StartSafety();
}

void FleeMap::StartSafety()
{
	next.safeDistance = safeDistance;
	next.safety.assign(NavGrid::CellCount(), unreachable);

	std::vector<Node> nodes;

	for (const int cell : reachable)
	{
		float safety = -2.0f * std::min(next.distance[cell], safeDistance);

		if (next.isVisible[cell])
			safety += 25.0f;

		safety += 30.0f * GetNearness(GetDangerDistance(cell));

		next.safety[cell] = safety;
		nodes.push_back({ safety, cell });
	}

	open = { std::greater<Node>(), std::move(nodes) };

	step = Step::Safety;
}

void FleeMap::StartWay()
{
	next.way.assign(NavGrid::CellCount(), unreachable);

	for (const int cell : reachable)
	{
		const bool isHidden = next.isVisible[cell] == false && IsNextToVisible(next, cell) == false;

		if (isHidden == false || next.distance[cell] < next.safeDistance) continue;
		if (GetDangerDistance(cell) < blockedDistance) continue; // behind a wall right next to it

		next.way[cell] = 0.0f;
		open.push({ 0.0f, cell });
	}

	step = Step::Way;
}

float FleeMap::GetDangerDistance(int cell) const
{
	return GetFlatDistance(GetFloor(cell), dangerFloor);
}

bool FleeMap::IsNextToVisible(const Cells& cells, int cell) const
{
	for (const int neighbour : NavGrid::GetCell(cell).link)
	{
		if (neighbour >= 0 && cells.isVisible[neighbour]) return true;
	}

	return false;
}

// ── Using it ─────────────────────────────────────────────────────────────────

FleeWay FleeMap::GetWay(const vec3& position) const
{
	FleeWay way;

	if (isReady == false) return way;

	way.kind = FleeWay::Kind::Safe;

	const int cell = NavGrid::FindCell(position, 2.0f);

	if (cell < 0 || current.distance[cell] == unreachable) return way; // so far away that the map does not reach him

	const float dangerDistance = current.distance[cell];
	const bool isVisible = current.isVisible[cell];
	const int nextCell = GetNextCell(cell);

	if (nextCell < 0)
	{
		const bool isSafe = current.way[cell] < unreachable || dangerDistance > trappedDistance;

		way.kind = isSafe ? FleeWay::Kind::Safe : FleeWay::Kind::Trapped;
		return way;
	}

	// He is hidden. It is better to stay than to run through the sight of the danger.
	const bool isHidden = isVisible == false && IsNextToVisible(current, cell) == false;

	if (isHidden && dangerDistance > trappedDistance && IsWayVisible(cell, 12.0f)) return way;

	// Two cells at once when they are in one line, else he would run in a zigzag.
	vec3 place = GetFloor(nextCell);
	const int cellAfter = GetNextCell(nextCell);

	if (cellAfter >= 0)
	{
		const vec3 firstStep = MathHelper::Normalized(MathHelper::XZ(place - GetFloor(cell)));
		const vec3 secondStep = MathHelper::Normalized(MathHelper::XZ(GetFloor(cellAfter) - place));

		if (dot(firstStep, secondStep) > 0.9f)
			place = GetFloor(cellAfter);
	}

	vec3 direction = MathHelper::XZ(place - position);

	if (length(direction) < 0.05f)
		direction = MathHelper::XZ(GetFloor(nextCell) - GetFloor(cell));

	way.kind = FleeWay::Kind::Run;
	way.direction = MathHelper::Normalized(direction);
	way.isAlmostSafe = isVisible == false && dangerDistance > current.safeDistance * 0.75f;

	return way;
}

int FleeMap::GetNextCell(int cell) const
{
	const std::vector<float>& values = current.way[cell] < unreachable ? current.way : current.safety;

	float best = values[cell] - 0.001f;
	int nextCell = -1;

	for (const int neighbour : NavGrid::GetCell(cell).link)
	{
		if (neighbour < 0 || values[neighbour] >= best) continue;

		best = values[neighbour];
		nextCell = neighbour;
	}

	return nextCell;
}

bool FleeMap::IsWayVisible(int cell, float length) const
{
	while (length > 0.0f)
	{
		const int nextCell = GetNextCell(cell);

		if (nextCell < 0) return false;
		if (current.isVisible[nextCell]) return true;

		length -= std::max(0.1f, GetFlatDistance(GetFloor(cell), GetFloor(nextCell)));
		cell = nextCell;
	}

	return false;
}
