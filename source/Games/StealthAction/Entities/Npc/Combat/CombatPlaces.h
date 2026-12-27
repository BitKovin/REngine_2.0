#pragma once

#include <glm.h>
#include <vector>

// Finds places to fight from. The candidates are the cells of the NavGrid around the target.

struct CombatPlaceSearch
{
	vec3 position = vec3(); // where the guard is now
	vec3 target = vec3();

	float minDistance = 8.0f; // from the target
	float maxDistance = 20.0f;

	std::vector<vec3> takenPlaces; // of the others
	float spacing = 2.5f; // to them

	std::vector<vec3> friends; // they must not stand in his line of fire

	float scoreWithoutCover = 1.0f; // 1 = he does not care for cover, 0 = he only takes a place with cover

	bool needsClearShot = true; // a bullet has to reach the target too, it's not enough to see it
};

bool FindCombatPlace(const CombatPlaceSearch& search, vec3& place);

// Crouched he is hidden from the target there, standing he sees it.
bool HasLowCover(const vec3& place, const vec3& target);

// A place `step` metres further away from the target. False when there is a wall behind him.
bool FindPlaceToBackOff(const vec3& position, const vec3& target, float step, vec3& place);

// Something of the world stops the bullet on the way.
bool IsShotBlocked(const vec3& from, const vec3& target);

// How far somebody has to walk. Negative when there is no way.
float GetWalkDistance(const vec3& from, const vec3& to);

// How close the straight way from start to end comes to the point, seen from above.
float GetFlatDistanceToLine(const vec3& point, const vec3& start, const vec3& end);
