#include "FleeField.h"

#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>

#include <algorithm>
#include <cmath>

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

	// The most "far enough" can be: short of the edge of the field (the flood stops at `maxRadius`), so that there is always ground beyond it to go to.
	float MostFar(const NpcPanicTuning& tuning)
	{
		return 0.8f * tuning.maxRadius;
	}
}

void FleeField::Begin(const glm::vec3& position, const NpcPanicTuning& newTuning, float farEnough)
{
	tuning = newTuning;
	far = std::min(farEnough > 0.0f ? farEnough : tuning.farStart, MostFar(tuning));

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
	if (stage == Stage::Route)
		AdvanceRoute(cells);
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

// Which cells the danger can see: a ray from its eye to a standing body's head (a civilian never crouches, so a head that shows is seen), by the mask that perception uses (glass does not hide anybody).
void FleeField::AdvanceSight(int& rays)
{
	while (sightNext < region.size() && rays > 0)
	{
		const int index = region[sightNext++];
		const glm::vec3& floor = NavGrid::GetCell(index).floor;

		--rays;
		exposed[index] = Physics::LineTrace(eye, floor + glm::vec3(0.0f, 1.6f, 0.0f), BodyType::WorldOpaque).hasHit ? 0 : 1;
	}

	if (sightNext >= region.size())
	{
		PrepareCells();
		StartSolve();
	}
}

// Which cells are narrow (a doorway or a narrow passage: the crowd's load counts there).
void FleeField::PrepareCells()
{
	narrow.assign(NavGrid::CellCount(), 0);

	for (const int index : region)
		narrow[index] = LinkCount(NavGrid::GetCell(index)) <= tuning.chokeLinks ? 1 : 0;

	buildRegion = static_cast<int>(region.size());
}

// Every cell of the field starts at its own value (far from the danger is good up to `far`, in its sight is bad, and so is near it), and the solve
// lets each cell take a neighbour's value plus the cost of the step.
void FleeField::StartSolve()
{
	const int count = NavGrid::CellCount();
	working.cost.assign(count, Infinite);
	working.away = pathFromDanger;
	working.exposed = exposed;
	working.far = far;

	std::vector<Node> seeds;
	seeds.reserve(region.size());

	for (const int index : region)
	{
		const float flat = Flat(NavGrid::GetCell(index).floor, danger);
		const float value = -tuning.fleeWeight * std::min(pathFromDanger[index], far)
			+ (exposed[index] ? tuning.exposedPenalty : 0.0f)
			+ tuning.nearPenalty * std::max(0.0f, 1.0f - flat / tuning.nearRadius);

		working.cost[index] = value;
		seeds.push_back({ value, index });
	}

	heap = Heap(std::greater<Node>(), std::move(seeds));
	stage = Stage::Solve;
}

// A step onto a cell costs a metre, more in the danger's sight and on a narrow way the crowd is heading for, never as much as the distance gains
// (`fleeWeight`): walking away always pays.
void FleeField::AdvanceSolve(int& cells)
{
	const float most = 0.9f * tuning.fleeWeight;

	while (heap.empty() == false && cells > 0)
	{
		const Node node = heap.top();
		heap.pop();
		if (node.cost > working.cost[node.cell]) continue;

		--cells;

		const NavGrid::Cell& cell = NavGrid::GetCell(node.cell);

		// Right next to the danger a civilian can be walked off but not through.
		if (Flat(cell.floor, danger) < tuning.blockRadius) continue;

		float perMetre = exposed[node.cell] ? tuning.exposedStep : 1.0f;
		if (narrow[node.cell] && load.size() == working.cost.size())
			perMetre *= 1.0f + tuning.congestion * load[node.cell];
		perMetre = std::min(perMetre, most);

		for (int link = 0; link < NavGrid::LinkCount; ++link)
		{
			const int next = cell.link[link];
			if (next < 0 || pathFromDanger[next] >= Infinite * 0.5f) continue;

			const float cost = node.cost + glm::distance(cell.floor, NavGrid::GetCell(next).floor) * perMetre;
			if (cost < working.cost[next])
			{
				working.cost[next] = cost;
				heap.push({ cost, next });
			}
		}
	}

	if (heap.empty() == false) return;

	StartRoute();
}

// The second pass (14.1.2): the way to safe ground. Safe ground is every cell out of the danger's sight and at least `far` of walking from it; each
// starts at 0, and a metre costs 1 hidden and `exposedRouteCost` in sight, more near the danger, more on a narrow way the crowd is heading for. A
// civilian goes down this field where it reaches; only where it does not (no safe ground without passing the danger) the safety map of the first pass
// is gone down, and where that ends the civilian is trapped.
void FleeField::StartRoute()
{
	const int count = NavGrid::CellCount();
	working.route.assign(count, Infinite);
	std::vector<Node> seeds;
	for (const int index : region)
	{
		if (exposed[index] != 0 || pathFromDanger[index] < working.far) continue;
		if (Flat(NavGrid::GetCell(index).floor, danger) < tuning.blockRadius) continue;

		// A civilian does not stop at the very edge of the danger's view: a cell next to one it can see is no safe ground either.
		bool edge = false;
		const NavGrid::Cell& cell = NavGrid::GetCell(index);
		for (int link = 0; link < NavGrid::LinkCount && edge == false; ++link)
			edge = cell.link[link] >= 0 && exposed[cell.link[link]] != 0;
		if (edge) continue;

		working.route[index] = 0.0f;
		seeds.push_back({ 0.0f, index });
	}
	heap = Heap(std::greater<Node>(), std::move(seeds));
	stage = Stage::Route;
}

void FleeField::AdvanceRoute(int& cells)
{
	while (heap.empty() == false && cells > 0)
	{
		const Node node = heap.top();
		heap.pop();
		if (node.cost > working.route[node.cell]) continue;
		--cells;
		const NavGrid::Cell& cell = NavGrid::GetCell(node.cell);
		for (int link = 0; link < NavGrid::LinkCount; ++link)
		{
			const int next = cell.link[link];
			if (next < 0 || pathFromDanger[next] >= Infinite * 0.5f) continue;
			const glm::vec3& nextFloor = NavGrid::GetCell(next).floor;
			const float fromDanger = Flat(nextFloor, danger);
			if (fromDanger < tuning.blockRadius) continue;
			// The civilian walks from `next` to this cell: what standing on `next` costs a metre.
			float perMetre = exposed[next] ? tuning.exposedRouteCost : 1.0f;
			perMetre += tuning.nearRouteCost * std::max(0.0f, 1.0f - fromDanger / tuning.nearRadius);
			// The crowd on its way through a narrow cell: every civilian adds `congestion` metres a metre, so a crowd heading for one doorway sends the
			// rest to another.
			if (narrow[next] && load.size() == working.route.size())
				perMetre += tuning.congestion * load[next];
			const float cost = node.cost + glm::distance(cell.floor, nextFloor) * perMetre;
			if (cost < working.route[next])
			{
				working.route[next] = cost;
				heap.push({ cost, next });
			}
		}
	}
	if (heap.empty() == false) return;
	std::swap(active, working);
	ready = true;
	activeDanger = buildFor;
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

void FleeField::SetFar(float farEnough)
{
	farEnough = std::min(farEnough, MostFar(tuning));
	if (farEnough <= far + Eps) return;

	far = farEnough;

	// The flood and the rays do not depend on it: only the starting values do. Before the first build is done there is nothing to solve again.
	if ((ready && stage == Stage::Idle) || stage == Stage::Solve || stage == Stage::Route)
		StartSolve();
}

// The neighbour of a cell that is better to go on to, the best one; -1 at a local minimum.
int FleeField::Descend(const Solved& field, int cell) const
{
	// Where the way to safe ground reaches, it is the one gone down; elsewhere the safety map.
	if (cell < static_cast<int>(field.route.size()) && field.route[cell] < Infinite * 0.5f)
	{
		const NavGrid::Cell& from = NavGrid::GetCell(cell);
		float lowest = field.route[cell];
		int down = -1;
		for (int link = 0; link < NavGrid::LinkCount; ++link)
		{
			const int neighbour = from.link[link];
			if (neighbour < 0 || field.route[neighbour] >= Infinite * 0.5f) continue;
			if (field.route[neighbour] < lowest - Eps)
			{
				lowest = field.route[neighbour];
				down = neighbour;
			}
		}
		return down;
	}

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

// Does the way the field sends it on from `cell` run through the danger's sight? It follows the same descent the step uses for up to `reach` metres
// of walking and says true when that way steps into a cell the danger can see (14.1.2).
bool FleeField::CrossesSight(const Solved& field, int cell, float reach) const
{
	float walked = 0.0f;
	for (int step = 0; step < 32; ++step)
	{
		const int next = Descend(field, cell);
		if (next < 0) return false;
		if (field.exposed[next] != 0) return true;
		walked += Flat(NavGrid::GetCell(cell).floor, NavGrid::GetCell(next).floor);
		if (walked >= reach) return false;
		cell = next;
	}
	return false;
}

FleeStep FleeField::Step(const glm::vec3& position) const
{
	FleeStep step;
	if (ready == false) return step;

	step.state = FleeStep::State::Outside;
	step.far = active.far;

	const int cell = NavGrid::FindCell(position, 2.0f);
	if (cell < 0 || cell >= static_cast<int>(active.cost.size())) return step;

	const float cost = active.cost[cell];
	if (cost >= Infinite * 0.5f) return step;

	step.away = active.away[cell];
	step.exposed = active.exposed[cell] != 0;

	const int next = Descend(active, cell);
	if (next < 0)
	{
		const bool safe = cell < static_cast<int>(active.route.size()) && active.route[cell] < Infinite * 0.5f;
		step.state = safe || step.away >= tuning.trappedBelow ? FleeStep::State::Arrived : FleeStep::State::Trapped;
		return step;
	}

	// Hiding where it is beats crossing his view to get farther (14.1.2): one that is out of the danger's sight, has no neighbour in it, is already
	// far enough away, and whose way on runs through his sight, stays where it is instead of walking out into the open for a way that is longer.
	// One that stands in his sight is never held here - it runs the field. When the danger moves the field is built again and this is weighed anew.
	bool hidden = active.exposed[cell] == 0;
	for (int link = 0; link < NavGrid::LinkCount && hidden; ++link)
	{
		const int neighbour = NavGrid::GetCell(cell).link[link];
		hidden = neighbour < 0 || active.exposed[neighbour] == 0;
	}
	if (hidden && step.away >= tuning.trappedBelow && CrossesSight(active, cell, 12.0f))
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
