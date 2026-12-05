#pragma once

// Where a crowd runs from one danger (NPC_AI_DESIGN.md §14.1, §25.15): one Dijkstra field over the engine NavGrid that every civilian of a Panic
// situation follows downhill, so a hundred of them cost one field and a step each, not a hundred paths.
//
// The targets are calculated, never placed: cells far from the danger by path distance and out of its sight (one per direction round it), and
// as a last resort any cell out of its sight (a refuge, much worse than a target). The cells cost what walking them costs, and more in the
// danger's line of sight, close to it, and not at all passable right next to it (so no way leads past the shooter); a doorway or a narrow passage
// costs more for every civilian that is on its way to it (the crowd's load), so a crowd takes the other way when there is one.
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
		Arrived,    // at its target or refuge: hide
		Cornered    // no way out that does not pass the danger: cower where it is
	};

	State state = State::None;
	glm::vec3 direction = glm::vec3(0.0f);   // flat, unit length, for Flow
};

class FleeField
{
public:

	// Builds a field for a danger at `danger`. The field in use (if any) stays in use until this one is solved.
	void Begin(const glm::vec3& danger, const NpcPanicTuning& newTuning);

	// A new solve of the same field with the load of the crowd (the positions of the civilians that follow it) on the narrow ways.
	void Resolve(const std::vector<glm::vec3>& crowd);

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
	int Targets() const { return targetCount; }
	int Refuges() const { return refugeCount; }
	int Cells() const { return regionSize; }
	const std::vector<glm::vec3>& TargetPoints() const { return targetPoints; }

private:

	enum class Stage { Idle, Flood, Sight, Solve };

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
		std::vector<float> cost;         // cost to the nearest source, with its own start
		std::vector<int> source;         // the source each cell flows to
		std::vector<float> start;        // per source, what it started at (0 for a target, the penalty for a refuge)
	};

	NpcPanicTuning tuning;
	Stage stage = Stage::Idle;

	// The build.
	glm::vec3 buildFor = glm::vec3(0.0f);    // the danger position asked for
	glm::vec3 danger = glm::vec3(0.0f);      // the floor cell under it
	int buildTargets = 0;
	int buildRefuges = 0;
	int buildRegion = 0;
	glm::vec3 eye = glm::vec3(0.0f);
	std::vector<float> pathFromDanger;       // metres of walking from the danger, infinite outside the field
	std::vector<uint8_t> exposed;
	std::vector<int> region;                 // the cells of the field
	size_t sightNext = 0;
	std::vector<float> stepCost;             // what entering a cell costs per metre, without the crowd
	std::vector<uint8_t> narrow;
	std::vector<int> sourceCell;
	std::vector<float> sourceStart;
	std::vector<float> load;                 // civilians on their way to each cell
	Heap heap;
	Solved working;

	// The field in use.
	bool ready = false;
	glm::vec3 activeDanger = glm::vec3(0.0f);
	Solved active;
	int targetCount = 0;
	int refugeCount = 0;
	int regionSize = 0;
	std::vector<glm::vec3> targetPoints;

	void AdvanceFlood(int& cells);
	void AdvanceSight(int& rays);
	void StartSolve();
	void AdvanceSolve(int& cells);
	void PickSources();
	int Descend(const Solved& field, int cell) const;
};
