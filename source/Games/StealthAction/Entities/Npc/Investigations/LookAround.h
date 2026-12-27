#pragma once

#include "../Combat/SearchOrders.h"

#include <glm.h>
#include <vector>

class NpcBase;

// Somebody who searches stops at a place and looks into the open directions around him, one after another, never at a wall.
class LookAround
{
public:
	LookAround(int directionCount, float lookTime) : directionCount(directionCount), lookTime(lookTime) {}

	// Goes to the place first. Called every frame, true once he has seen everything there.
	bool GoAndLook(NpcBase& npc, const vec3& place, float deltaTime);

	// Does what he was told, and returns how it goes. At a doorway he stays and watches it.
	SearchReport Search(NpcBase& npc, const SearchOrder& order, float deltaTime);

	bool Update(NpcBase& npc, float deltaTime); // looks around where he stands
	void Stop() { directions.clear(); } // the next Update starts again

private:
	void Start(const NpcBase& npc);

	int directionCount; // he picks this many, the most open ones
	float lookTime; // for every direction

	std::vector<vec3> directions; // from left to right or from right to left
	int current = 0;
	float currentTime = 0.0f;
};
