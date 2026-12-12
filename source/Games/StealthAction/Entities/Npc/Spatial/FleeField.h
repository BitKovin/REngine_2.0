#pragma once

// Where a crowd runs from one danger (NPC_AI_DESIGN.md 14.1, 25.15, 25.22): one Dijkstra field over the engine NavGrid that every civilian of a Panic
// situation follows downhill, so a hundred of them cost one field and a step each, not a hundred paths.
//
// It is a safety map. Every cell starts at a value of its own: the farther from the danger by the way walked the better, up to `farEnough` (past it
// distance counts for nothing, so a crowd scatters outward and each civilian stops at the first hidden spot beyond it, on its own side), worse in the
// danger's line of sight and worse close to it. One relaxation over the grid then lets every cell take the value of a neighbour it can walk to: a
// step costs less than the distance gains, so walking away always pays and an open spot is no resting place. The cells right next to the danger can
// be walked off but not through (no way leads past the shooter); a doorway or a narrow passage costs more for every civilian that is on its way to it
// (the crowd's load), so a crowd takes the other way when there is one. A civilian descends the field; where it cannot go lower it has arrived.
// The way there is a second field, from safe ground (out of sight and far enough), on which a metre in the danger's sight costs `exposedRouteCost`: a
// civilian gets out of sight first and moves on hidden.
//
// It reads only what the civilians know: the danger is a position taken from their memories. Main thread only; the building is time-sliced
// (a budget of cells and rays a frame), and the field that is in use stays in use until the next one is solved.

#include "../Brain/NpcData.h"

#include <glm.h>

#include <cstdint>
#include <queue>
#include <vector>

// What the field says to a civilian at a position.
struct FleeStep
{
	enum class State
	{
		None,       // there is no field yet
		Outside,    // the position is beyond the reach of the field: far from the danger, nothing to run to
		Flow,       // run along `direction`
		Arrived,    // it cannot get any farther or better hidden: it stands
		Trapped     // arrived, and still close to the danger: it could not get away (it keeps out of sight and still)
	};

	State state = State::None;
	glm::vec3 direction = glm::vec3(0.0f);   // flat, unit length, for Flow
	float away = 0.0f;                       // metres of walking from the danger to this cell (0 with no field)
	float far = 0.0f;                        // how far the field says is far enough
	bool exposed = false;                    // the danger has a line of sight to this cell
};

class FleeField
{
public:

	// Builds a field for a danger at `danger`, with `farEnough` metres as far enough (the tuning's `farStart` when it is not given). The field in
	// use (if any) stays in use until this one is solved.
	void Begin(const glm::vec3& danger, const NpcPanicTuning& newTuning, float farEnough = -1.0f);

	// A new solve of the same field with the load of the crowd (the positions of the civilians that follow it) on the narrow ways.
	void Resolve(const std::vector<glm::vec3>& crowd);

	// The shooting goes on: far enough grows (never shrinks) and the field is solved again with it.
	void SetFar(float farEnough);

	// Does the work of this frame: at most `raysPerFrame` rays and `cellsPerFrame` cells.
	void Advance();

	// A solved field is in use.
	bool Ready() const { return ready; }

	// Something is being built or solved.
	bool Busy() const { return stage != Stage::Idle; }

	// The danger the field in use was built against.
	const glm::vec3& Danger() const { return activeDanger; }

	// The danger the build under way is for (equals Danger() when none is).
	const glm::vec3& BuildingFor() const { return danger; }

	// What the field says to a civilian standing at `position`.
	FleeStep Step(const glm::vec3& position) const;

	// What the field in use is made of (the debug line and the tests).
	int Cells() const { return regionSize; }
	float Far() const { return far; }

private:

	enum class Stage { Idle, Flood, Sight, Solve, Route };

	struct Node
	{
		float cost;
		int cell;
		bool operator>(const Node& other) const { return cost > other.cost; }
	};

	using Heap = std::priority_queue<Node, std::vector<Node>, std::greater<Node>>;

	// A solved field.
	struct Solved
	{
		std::vector<float> cost;         // the value of every cell (lower is better), infinite outside the field
		std::vector<float> route;        // the cost of the way to safe ground (out of sight and far enough), infinite where there is none
		std::vector<float> away;         // metres of walking from the danger
		std::vector<uint8_t> exposed;    // in the danger's line of sight
		float far = 0.0f;                // far enough, when it was solved
	};

	NpcPanicTuning tuning;
	Stage stage = Stage::Idle;

	// The build.
	glm::vec3 buildFor = glm::vec3(0.0f);    // the danger position asked for
	glm::vec3 danger = glm::vec3(0.0f);      // the floor cell under it
	int buildRegion = 0;
	float far = 0.0f;                        // far enough, as asked for (a solve under way uses it as it was when it started)
	glm::vec3 eye = glm::vec3(0.0f);
	std::vector<float> pathFromDanger;       // metres of walking from the danger, infinite outside the field
	std::vector<uint8_t> exposed;
	std::vector<int> region;                 // the cells of the field
	size_t sightNext = 0;
	std::vector<uint8_t> narrow;
	std::vector<float> load;                 // civilians on their way to each cell
	Heap heap;
	Solved working;

	// The field in use.
	bool ready = false;
	glm::vec3 activeDanger = glm::vec3(0.0f);
	Solved active;
	int regionSize = 0;

	void AdvanceFlood(int& cells);
	void AdvanceSight(int& rays);
	void PrepareCells();
	void StartSolve();
	void AdvanceSolve(int& cells);
	void StartRoute();
	void AdvanceRoute(int& cells);
	int Descend(const Solved& field, int cell) const;
	// Does the way the field sends it on from `cell` run through the danger's sight within `reach` metres of walking?
	bool CrossesSight(const Solved& field, int cell, float reach) const;
};
