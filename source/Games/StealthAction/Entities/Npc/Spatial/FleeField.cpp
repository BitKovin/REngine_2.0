#include "FleeField.h"

#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

namespace
{
	constexpr float Infinite = 1.0e9f;
	constexpr float Eps = 1.0e-3f;

	float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	int LinkCount(const NavGrid::Cell& cell)
	{
		int count = 0;
		for (int link = 0; link < NavGrid::LinkCount; ++link)
			count += cell.link[link] >= 0 ? 1 : 0;
		return count;
	}
}

void FleeField::Begin(const glm::vec3& position, const NpcPanicTuning& newTuning)
{
	tuning = newTuning;

	const int dangerCell = NavGrid::FindCell(position, 3.0f);
	if (dangerCell < 0)
	{
		stage = Stage::Idle;
		return;
	}

	buildFor = position;
	danger = NavGrid::GetCell(dangerCell).floor;
	eye = danger + glm::vec3(0.0f, 1.5f, 0.0f);

	const int count = NavGrid::CellCount();
	pathFromDanger.assign(count, Infinite);
	exposed.assign(count, 0);
	region.clear();
	sourceCell.clear();
	sourceStart.clear();
	sightNext = 0;

	heap = Heap();
	pathFromDanger[dangerCell] = 0.0f;
	heap.push({ 0.0f, dangerCell });
	stage = Stage::Flood;
}

void FleeField::Advance()
{
	int cells = tuning.cellsPerFrame;
	int rays = tuning.raysPerFrame;

	if (stage == Stage::Flood)
		AdvanceFlood(cells);
	if (stage == Stage::Sight)
		AdvanceSight(rays);
	if (stage == Stage::Solve)
		AdvanceSolve(cells);
}

// The walking distance from the danger to every cell of the field (a flood that stops at `maxRadius`).
void FleeField::AdvanceFlood(int& cells)
{
	while (heap.empty() == false && cells > 0)
	{
		const Node node = heap.top();
		heap.pop();
		if (node.cost > pathFromDanger[node.cell]) continue;

		--cells;
		region.push_back(node.cell);

		const NavGrid::Cell& cell = NavGrid::GetCell(node.cell);
		for (int link = 0; link < NavGrid::LinkCount; ++link)
		{
			const int next = cell.link[link];
			if (next < 0) continue;

			const float cost = node.cost + glm::distance(cell.floor, NavGrid::GetCell(next).floor);
			if (cost < pathFromDanger[next] && cost <= tuning.maxRadius)
			{
				pathFromDanger[next] = cost;
				heap.push({ cost, next });
			}
		}
	}

	if (heap.empty())
		stage = Stage::Sight;
}

// Which cells the danger can see (a ray from its eye to a standing body's chest), near it: the line of fire.
void FleeField::AdvanceSight(int& rays)
{
	while (sightNext < region.size() && rays > 0)
	{
		const int index = region[sightNext++];
		const glm::vec3& floor = NavGrid::GetCell(index).floor;
		if (Flat(floor, danger) > tuning.sightRadius) continue;

		--rays;
		exposed[index] = Physics::LineTrace(eye, floor + glm::vec3(0.0f, 1.0f, 0.0f), BodyType::World).hasHit ? 0 : 1;
	}

	if (sightNext >= region.size())
	{
		PickSources();
		StartSolve();
	}
}

// The cost of walking each cell, and the places to run to: a target in every direction round the danger, and the refuges.
void FleeField::PickSources()
{
	const int count = NavGrid::CellCount();
	stepCost.assign(count, 1.0f);
	narrow.assign(count, 0);
	const int sectors = std::max(1, tuning.targetCount);
	std::vector<int> best(sectors, -1);
	std::vector<float> bestPath(sectors, Infinite);

	for (const int index : region)
	{
		const NavGrid::Cell& cell = NavGrid::GetCell(index);
		const float away = Flat(cell.floor, danger);

		float cost = exposed[index] ? tuning.exposedCost : 1.0f;
		if (away < tuning.nearRadius)
			cost *= 1.0f + (tuning.nearCost - 1.0f) * (1.0f - away / tuning.nearRadius);
		if (away < tuning.blockRadius)
			cost = tuning.blockedCost;

		stepCost[index] = cost;
		narrow[index] = LinkCount(cell) <= tuning.chokeLinks ? 1 : 0;

		// A target: hidden from the danger, far from it by the way walked, the nearest such cell in its direction.
		const float path = pathFromDanger[index];
		if (exposed[index] || away < tuning.blockRadius || path < tuning.targetMin || path > tuning.targetMax) continue;

		const float angle = std::atan2(cell.floor.z - danger.z, cell.floor.x - danger.x);
		const int sector = std::clamp(static_cast<int>((angle + glm::pi<float>()) / (2.0f * glm::pi<float>()) * static_cast<float>(sectors)), 0, sectors - 1);
		if (path < bestPath[sector])
		{
			bestPath[sector] = path;
			best[sector] = index;
		}
	}

	std::vector<uint8_t> isSource(count, 0);
	targetPoints.clear();

	for (const int index : best)
	{
		if (index < 0) continue;

		sourceCell.push_back(index);
		sourceStart.push_back(0.0f);
		isSource[index] = 1;
		targetPoints.push_back(NavGrid::GetCell(index).floor);
	}

	buildTargets = static_cast<int>(sourceCell.size());

	// The refuges: one hidden cell to every square of the grid of `refugeSpacing`, for a civilian that no target can be reached from.
	std::set<std::tuple<int, int, int>> taken;
	for (const int index : region)
	{
		const glm::vec3& floor = NavGrid::GetCell(index).floor;
		if (exposed[index] || isSource[index] || Flat(floor, danger) < tuning.refugeMin) continue;

		const std::tuple<int, int, int> key(static_cast<int>(std::floor(floor.x / tuning.refugeSpacing)),
			static_cast<int>(std::floor(floor.z / tuning.refugeSpacing)), static_cast<int>(std::lround(floor.y / 2.5f)));
		if (taken.insert(key).second == false) continue;

		sourceCell.push_back(index);
		sourceStart.push_back(tuning.refugePenalty);
	}

	buildRefuges = static_cast<int>(sourceCell.size()) - buildTargets;
	buildRegion = static_cast<int>(region.size());
}

void FleeField::StartSolve()
{
	const int count = NavGrid::CellCount();
	working.cost.assign(count, Infinite);
	working.source.assign(count, -1);
	working.start = sourceStart;

	heap = Heap();
	for (size_t i = 0; i < sourceCell.size(); ++i)
	{
		const int cell = sourceCell[i];
		working.cost[cell] = sourceStart[i];
		working.source[cell] = static_cast<int>(i);
		heap.push({ sourceStart[i], cell });
	}

	stage = Stage::Solve;
}

// The cost of the way from every cell to the nearest source: stepping onto a cell costs the walk times what the cell costs.
void FleeField::AdvanceSolve(int& cells)
{
	while (heap.empty() == false && cells > 0)
	{
		const Node node = heap.top();
		heap.pop();
		if (node.cost > working.cost[node.cell]) continue;

		--cells;

		const float crowd = narrow[node.cell] && load.size() == working.cost.size() ? 1.0f + tuning.congestion * load[node.cell] : 1.0f;
		const float perMetre = stepCost[node.cell] * crowd;

		const NavGrid::Cell& cell = NavGrid::GetCell(node.cell);
		for (int link = 0; link < NavGrid::LinkCount; ++link)
		{
			const int next = cell.link[link];
			if (next < 0 || pathFromDanger[next] >= Infinite * 0.5f) continue;

			const float cost = node.cost + glm::distance(cell.floor, NavGrid::GetCell(next).floor) * perMetre;
			if (cost < working.cost[next])
			{
				working.cost[next] = cost;
				working.source[next] = working.source[node.cell];
				heap.push({ cost, next });
			}
		}
	}

	if (heap.empty() == false) return;

	std::swap(active, working);
	ready = true;
	activeDanger = buildFor;
	targetCount = buildTargets;
	refugeCount = buildRefuges;
	regionSize = buildRegion;
	stage = Stage::Idle;
}

void FleeField::Resolve(const std::vector<glm::vec3>& crowd)
{
	// A build under way solves with the load it has: this one would be built over.
	if (ready == false || stage != Stage::Idle) return;

	const int count = NavGrid::CellCount();
	std::vector<float> fresh(count, 0.0f);

	for (const glm::vec3& position : crowd)
	{
		int cell = NavGrid::FindCell(position, 2.0f);
		for (int step = 0; cell >= 0 && step < static_cast<int>(tuning.congestionLookAhead); ++step)
		{
			fresh[cell] += 1.0f;
			cell = Descend(active, cell);
		}
	}

	if (load.size() != fresh.size())
		load.assign(fresh.size(), 0.0f);

	for (size_t i = 0; i < load.size(); ++i)
		load[i] = tuning.loadKeep * load[i] + (1.0f - tuning.loadKeep) * fresh[i];

	StartSolve();
}

// The neighbour of a cell that is cheaper to go on from, the cheapest one; -1 at a local minimum.
int FleeField::Descend(const Solved& field, int cell) const
{
	const NavGrid::Cell& here = NavGrid::GetCell(cell);

	float best = field.cost[cell];
	int next = -1;

	for (int link = 0; link < NavGrid::LinkCount; ++link)
	{
		const int neighbour = here.link[link];
		if (neighbour < 0) continue;

		if (field.cost[neighbour] < best - Eps)
		{
			best = field.cost[neighbour];
			next = neighbour;
		}
	}

	return next;
}

FleeStep FleeField::Step(const glm::vec3& position) const
{
	FleeStep step;
	if (ready == false) return step;

	step.state = FleeStep::State::Outside;

	const int cell = NavGrid::FindCell(position, 2.0f);
	if (cell < 0 || cell >= static_cast<int>(active.cost.size())) return step;

	const float cost = active.cost[cell];
	if (cost >= Infinite * 0.5f) return step;

	if (cost >= tuning.cornerCost)
	{
		step.state = FleeStep::State::Cornered;
		return step;
	}

	if (cost - active.start[active.source[cell]] <= tuning.settleCost)
	{
		step.state = FleeStep::State::Arrived;
		return step;
	}

	const int next = Descend(active, cell);
	if (next < 0)
	{
		step.state = FleeStep::State::Arrived;
		return step;
	}

	// Two cells ahead when the way goes straight on (it cuts the zigzag of an eight-way grid), else the next one.
	const glm::vec3& here = NavGrid::GetCell(cell).floor;
	glm::vec3 aim = NavGrid::GetCell(next).floor;

	const int after = Descend(active, next);
	if (after >= 0)
	{
		const glm::vec3 first = MathHelper::XZ(aim - here);
		const glm::vec3 second = MathHelper::XZ(NavGrid::GetCell(after).floor - aim);
		if (glm::length(first) > Eps && glm::length(second) > Eps && glm::dot(glm::normalize(first), glm::normalize(second)) > 0.9f)
			aim = NavGrid::GetCell(after).floor;
	}

	glm::vec3 way = MathHelper::XZ(aim - position);
	if (glm::length(way) < 0.05f)
		way = MathHelper::XZ(NavGrid::GetCell(next).floor - here);

	step.state = FleeStep::State::Flow;
	step.direction = glm::normalize(way);
	return step;
}
