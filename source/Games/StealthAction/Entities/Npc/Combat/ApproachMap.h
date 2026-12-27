#pragma once

#include <glm.h>
#include <Navigation/Navigation.hpp>
#include <vector>

// A way into the target's sight: a doorway, the end of a corridor, the open side of a yard.
struct WayIn
{
	vec3 entry = vec3(); // here he comes into the target's sight
	vec3 corner = vec3(); // the last hidden spot before it
	vec3 direction = vec3(); // from the target to the entry

	float cornerCost = 0.0f; // walking distance from the target to the corner
	int hiddenAreas = 0; // how much hidden ground is behind it
};

// All ways that lead to the target, so that somebody can come in by another one than the rest of the squad.
//
// NavigationSystem::BuildReachTree gives the navmesh polygons around the target, each one with the next polygon on the way to
// it. A hidden polygon whose next one is in the target's sight is where a way comes in.
class ApproachMap
{
public:
	void Update(const vec3& target); // builds it again when it is old or the target has moved

	const std::vector<WayIn>& GetWays() const { return ways; }

	// The way somebody at this position comes in by. -1 when there is none.
	int GetWayOf(const vec3& position) const;

	float GetAngleBetween(int wayA, int wayB) const; // seen from the target, in degrees

private:
	struct Crossing // from a hidden polygon into the target's sight
	{
		int node;
		vec3 point;
		vec3 direction;
		float cost;
	};

	void Build();
	void FindVisibleNodes();
	std::vector<Crossing> FindCrossings() const;
	void GroupCrossings(const std::vector<Crossing>& crossings);
	void GiveHiddenNodesWays();
	void FindCorners(const std::vector<Crossing>& crossings);
	void RemoveSmallWays();

	vec3 target = vec3();
	double builtTime = -1000.0;

	std::vector<NavReachNode> nodes;
	std::vector<char> isVisible; // for every node: the target sees it
	std::vector<int> wayOfNode; // for every node: the way it leads to the target by, -1 = it is in sight
	std::vector<WayIn> ways;
};
