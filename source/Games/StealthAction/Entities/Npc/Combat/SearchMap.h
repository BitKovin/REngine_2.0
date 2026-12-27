#pragma once

#include <glm.h>
#include <Helpers/JsonHelper.hpp>
#include <string>
#include <vector>

// What a guard looks with.
struct Eyes
{
	vec3 position = vec3();
	vec3 forward = vec3();

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Eyes, position, forward)
};

// What a guard who needs a place to search wants to have.
struct SearchPlaceQuery
{
	vec3 position = vec3(); // where he is now

	std::vector<vec3> takenPlaces; // the others look there
	float spacing = 8.0f; // to them

	// They cheat a little: they like a place more when it brings them nearer to where the target really is. But nobody is ever
	// sent right to it.
	std::string targetId;
	float pull = 4.0f; // how much more they like it, 0 = they don't cheat
	float minTargetDistance = 8.0f;
};

// The ground around the place where the guards lost their target, and when they looked at it. Who goes where is decided in
// SearchOrders.
//
// It consists of the cells of the NavGrid around that place. They only search as far as the target can have come since then, so
// the area grows with the time.
class SearchMap
{
public:
	// The place does not have to be on the ground: they search around the nearest one that the guard can walk to.
	void Start(const vec3& lostPosition, const vec3& velocity, double lostTime, const vec3& guardPosition);

	const vec3& GetLostPosition() const { return lostPosition; }
	const vec3& GetStart() const { return start; } // the same on the ground
	double GetLostTime() const { return lostTime; }

	bool CanBeReachedFrom(const vec3& position) const;

	void Look(const std::vector<Eyes>& eyes); // remembers what they see. A part of the map in every frame
	void LookAt(const vec3& place); // somebody was there
	bool WasSeen(const vec3& place, float seconds) const; // in the last seconds

	// First they run to where it was lost, then to where it probably went from there. False when they were at both.
	bool GetLead(vec3& place) const;

	bool FindPlace(const SearchPlaceQuery& query, vec3& place) const;

	// A doorway or another narrow way with ground around it that nobody has seen: whoever stands there sees everybody who comes through.
	bool FindDoorway(const SearchPlaceQuery& query, vec3& place, vec3& doorway) const;
	bool IsWorthWatching(const vec3& doorway) const;

	bool FindEdge(const vec3& position, vec3& edge) const; // where the ground begins that nobody has seen yet

	float GetLookedPart(float radius) const; // 0..1, how much of the ground around the lost position they have looked at

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(SearchMap, lostPosition, lostTime, start, wasAtStart, escape, wasAtEscape, lookedTimes)

private:
	struct Cell
	{
		int navCell; // in the NavGrid
		vec3 floor;
		float walkDistance; // from the start
		bool isDoorway;
	};

	void Build();

	bool CanBeAt(const Cell& cell) const;
	float GetWorth(size_t cell) const;
	float GetWorthAround(const vec3& place) const;
	float GetNewPart(const vec3& place, float radius) const; // 0..1, how much of the ground around it nobody has seen
	bool FindPlace(const SearchPlaceQuery& query, float spacing, vec3& place) const;

	vec3 lostPosition = vec3();
	double lostTime = -1.0;

	vec3 start = vec3(); // the search goes out from here
	bool wasAtStart = false; // somebody was there

	vec3 escape = vec3(); // where it probably ran to
	bool wasAtEscape = false;

	std::vector<Cell> cells; // sorted by the distance. Not saved, Build makes the same ones again
	std::vector<double> lookedTimes; // for every cell, negative = nobody has looked there

	size_t nextCell = 0; // where Look goes on in the next frame
};
