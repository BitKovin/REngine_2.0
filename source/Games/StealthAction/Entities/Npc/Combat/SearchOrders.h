#pragma once

#include "SearchMap.h"
#include <Delay.hpp>

// What somebody who searches has to do.
struct SearchOrder
{
	bool hasPlace = false;
	vec3 place = vec3(); // he goes there and looks around

	bool isLead = false; // the target was there, or ran there: he hurries
	bool isDoorway = false; // he stays there and watches it

	bool hasLook = false;
	vec3 look = vec3(); // what he looks at on his way, or the doorway

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(SearchOrder, hasPlace, place, isLead, isDoorway, hasLook, look)
};

// What he tells.
struct SearchReport
{
	vec3 position = vec3();
	Eyes eyes;

	bool hasLookedAround = false; // he is done with this place:
	vec3 lookedAtPlace = vec3();

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(SearchReport, position, eyes, hasLookedAround, lookedAtPlace)
};

struct Searcher
{
	SearchReport report;
	SearchOrder order;

	float placeTime = 0.0f; // how long he has had his place
	Delay noPlaceDelay; // there was nothing to look at that he can go to
	Delay lookDelay; // until he looks at something else
	Delay watchDelay; // he has just watched a doorway, now somebody else can do that

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Searcher, report, order, placeTime, noPlaceDelay, lookDelay, watchDelay)
};

// A fight that lost its target searches differently than a hunt.
struct SearchStyle
{
	std::string targetId;
	float pull = 4.0f; // towards the target, see SearchPlaceQuery
	float minTargetDistance = 8.0f;
	float spacing = 8.0f;
};

// Tells everybody who searches together where to go next:
//
//   1. all of them run to where the target was lost, and from there to where it probably went. The first one who is there
//      looks around, the others spread out
//   2. from 2 on one of them watches a doorway for a moment, from 3 on two of them. Nobody gets past them
//   3. the others go wherever nobody has looked yet. As soon as somebody sees such a place nobody has to go there any more,
//      so they hardly ever stop
void GiveSearchOrders(SearchMap& map, const std::vector<Searcher*>& searchers, const SearchStyle& style, float deltaTime);
