#pragma once

#include <glm.h>

#include <cstdint>
#include <queue>
#include <vector>

// What the map tells somebody who runs away, for the place where he is.
struct FleeWay
{
	enum class Kind
	{
		NoMap,   // it is not ready yet
		Run,     // along the direction
		Safe,    // he is far enough away, or hidden better than anywhere he could go
		Trapped  // it gets no better than here, but the danger is still near
	};

	Kind kind = Kind::NoMap;
	vec3 direction = vec3();
	bool isAlmostSafe = false; // the danger can't see him any more and most of the way is done
};

// Shows everybody who runs from the same danger where to go. It is made once for all of them, on the cells of the NavGrid:
//
//   1. Distance  how far every cell is from the danger, the way somebody walks
//   2. Sight     which cells the danger can see
//   3. Safety    how bad every cell is: near the danger or in its sight. Every cell knows a better neighbour.
//   4. Way       the shortest hidden way from every cell to a safe one. Where there is none, Safety is used.
//
// Nobody is led past the danger. The work is split over many frames, until it is done the last map is used.
class FleeMap
{
public:
	void Start(const vec3& danger, float safeDistance);
	void SetSafeDistance(float distance); // it only grows
	void SetCrowd(const std::vector<vec3>& people); // doors that many people run to get worse, so that some take another way

	void Update(); // does the work of one frame

	FleeWay GetWay(const vec3& position) const;

	bool IsReady() const { return isReady; }
	bool IsWorking() const { return step != Step::Done; }
	const vec3& GetDanger() const { return danger; } // that it was started for

	static constexpr float maxSafeDistance = 72.0f; // the map ends at 90 m

private:
	enum class Step { Distance, Sight, Safety, Way, Done };

	struct Cells
	{
		std::vector<float> distance; // to the danger
		std::vector<uint8_t> isVisible; // for the danger
		std::vector<float> safety; // lower is better
		std::vector<float> way; // how long it is to a safe cell
		float safeDistance = 0.0f;
	};

	struct Node
	{
		float value;
		int cell;
		bool operator>(const Node& other) const { return value > other.value; }
	};

	void StartSafety();
	void StartWay();

	void UpdateSight();
	void FindNarrowCells();

	// Every cell gets the value of a neighbour plus the step between them, when that is lower. True when all cells are done.
	template <typename StepCost>
	bool Spread(std::vector<float>& values, StepCost getStepCost);

	float GetDangerDistance(int cell) const; // straight, not the way somebody walks
	bool IsNextToVisible(const Cells& cells, int cell) const;

	int GetNextCell(int cell) const; // -1 = it gets no better
	bool IsWayVisible(int cell, float length) const;

	bool isReady = false;
	Cells current; // in use
	Cells next; // in work

	Step step = Step::Done;
	vec3 danger = vec3();
	vec3 dangerFloor = vec3();
	float safeDistance = 0.0f;

	std::vector<int> reachable; // cells of the map
	std::vector<uint8_t> isNarrow; // doors and corridors
	std::vector<float> crowd; // how many people run over the cell

	std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;
	int cellsLeft = 0; // in this frame
	size_t sightProgress = 0;
};
