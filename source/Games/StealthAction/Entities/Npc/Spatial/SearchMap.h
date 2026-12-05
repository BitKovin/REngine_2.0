#pragma once

// Where a hidden target may be (NPC_AI_DESIGN.md §11.4, after The Last of Us): a probability per NavGrid cell, seeded
// where it was last known and spreading from there at the walk speed of the hidden one. Cells the searchers can see
// hold nothing and take nothing in, so the probability is squeezed into what nobody has looked at.
//
// The map knows nothing of the target: it is made from a place and a certainty, and changed by what is seen.

#include "../Brain/NpcData.h"

#include <Helpers/JsonHelper.hpp>
#include <Helpers/StringHelper.h> // the global `json` alias
#include <glm.h>

#include <array>
#include <unordered_map>
#include <vector>

// What a hunt has looked at: NavGrid cell -> the game time the group last looked at it (kept by the search situation, outside the map, so a
// new map can leave the looked-at ground empty).
using LookedAt = std::unordered_map<int, double>;

class SearchMap
{
public:

	// Starts over around a place: the cells reachable from it (up to maxCells), one unit of probability spread over the
	// cells within `(1 - certainty) * uncertaintyRadius` plus what it could have walked in `age` seconds of it. False when the place is not on the navigation grid.
	bool Seed(const glm::vec3& place, float certainty, float age, const NpcSearchTuning& tuning);

	// The same with the radius given instead of worked out from a certainty (a body: how fresh the kill is). With `looked` (a hunt) the cells it
	// holds get no probability while any other cell is in the radius; when every cell in it was looked at, the probability goes to them by how
	// long ago (the oldest most).
	bool SeedRadius(const glm::vec3& place, float radius, const NpcSearchTuning& tuning, const LookedAt* looked = nullptr, double now = 0.0);

	bool Seeded() const { return cells.empty() == false; }

	// Spreads the probability for the time passed (in steps of `spreadInterval`). With `looked` no probability flows into a cell it holds.
	void Spread(float dt, double now, const LookedAt* looked = nullptr);

	// A ray from a searcher reached the cell: it is seen, and holds no probability while it stays so.
	void MarkSeen(int cell, double now);
	bool IsSeen(int cell, double now) const;

	int Count() const { return static_cast<int>(cells.size()); }
	const glm::vec3& Floor(int cell) const { return cells[cell].floor; }
	int GridIndex(int cell) const { return cells[cell].grid; }
	const std::array<int, 8>& Links(int cell) const { return cells[cell].link; }
	float Probability(int cell) const { return cells[cell].probability; }

	// What is left to look for, as a part of what was there at the start.
	float Mass() const { return mass; }
	float RemainingFraction() const { return startMass > 0.0f ? mass / startMass : 0.0f; }

	// The probability in a cell and its neighbours: what a searcher standing there would be close to.
	float Nearby(int cell) const;

	// For every cell the probability within `radius` of it (horizontally): what a searcher standing there would have all round it.
	std::vector<float> AreaMasses(float radius) const;

	// The cell of this map that is NavGrid cell `grid`, -1 when it is not in it (a map made again numbers its cells anew).
	int FindGrid(int grid) const
	{
		for (int i = 0; i < Count(); ++i)
		{
			if (cells[i].grid == grid) return i;
		}
		return -1;
	}

	// The cell nearest to a position (horizontally), -1 when the map is empty.
	int Nearest(const glm::vec3& position) const;

	// A doorway or a narrow passage: a way through that is no more than `chokeWidth` cells across.
	bool IsChoke(int cell) const { return cells[cell].choke; }

	// Where a searcher at `from` should look: the unseen cell with the most probability next to what is seen (the edge of
	// the known, where a hiding target is most likely), within `range`. False when no probability is left in reach.
	bool FrontierGaze(const glm::vec3& from, float range, double now, glm::vec3& point) const;

	// The cells that still hold probability above a part of the peak, with their grid index, to save.
	json Serialize(float relativeThreshold) const;
	bool Deserialize(const json& data, const NpcSearchTuning& tuning);

private:

	struct Cell
	{
		int grid = -1;                    // NavGrid index
		glm::vec3 floor = glm::vec3(0.0f);
		std::array<int, 8> link = { -1, -1, -1, -1, -1, -1, -1, -1 }; // index in this map, -1 = none
		float probability = 0.0f;
		double seenUntil = -1.0e9;
		bool choke = false;
	};

	NpcSearchTuning tuning;
	glm::vec3 origin = glm::vec3(0.0f);
	std::vector<Cell> cells;
	float mass = 0.0f;
	float startMass = 0.0f;
	double lastSpread = 0.0;

	bool Build(const glm::vec3& place, const NpcSearchTuning& newTuning);
	void RecountMass();
};
