#include "SearchOrders.h"

#include <algorithm>

static bool IsDoneWithPlace(const SearchMap& map, const Searcher& searcher)
{
	const SearchOrder& order = searcher.order;

	if (order.isDoorway)
		return searcher.placeTime > 10.0f || map.IsWorthWatching(order.look) == false;

	const bool hasLookedAround = searcher.report.hasLookedAround && searcher.report.lookedAtPlace == order.place;

	if (hasLookedAround || searcher.placeTime > 40.0f) return true;

	if (order.isLead)
	{
		vec3 lead;
		const bool wasSomebodyThere = map.GetLead(lead) == false || lead != order.place;

		return wasSomebodyThere && distance(searcher.report.position, order.place) > 3.0f;
	}

	return searcher.placeTime > 1.0f && map.WasSeen(order.place, searcher.placeTime);
}

static bool FindOrder(const SearchMap& map, Searcher& searcher, const std::vector<Searcher*>& searchers, const SearchStyle& style, SearchOrder& order)
{
	if (map.GetLead(order.place))
	{
		order.isLead = true;
		return true;
	}

	SearchPlaceQuery query;
	query.position = searcher.report.position;
	query.targetId = style.targetId;
	query.pull = style.pull;
	query.minTargetDistance = style.minTargetDistance;
	query.spacing = style.spacing;

	int watchers = 0;

	for (const Searcher* other : searchers)
	{
		if (other == &searcher || other->order.hasPlace == false) continue;

		query.takenPlaces.push_back(other->order.place);

		if (other->order.isDoorway)
			watchers++;
	}

	const int neededWatchers = std::min((int)searchers.size() - 1, 2);

	if (watchers < neededWatchers && searcher.watchDelay.Wait() == false && map.FindDoorway(query, order.place, order.look))
	{
		order.isDoorway = true;
		order.hasLook = true;
		return true;
	}

	return map.FindPlace(query, order.place);
}

void GiveSearchOrders(SearchMap& map, const std::vector<Searcher*>& searchers, const SearchStyle& style, float deltaTime)
{
	std::vector<Eyes> eyes;

	for (const Searcher* searcher : searchers)
		eyes.push_back(searcher->report.eyes);

	map.Look(eyes);

	bool foundPlace = false;

	for (Searcher* searcher : searchers)
	{
		SearchOrder& order = searcher->order;
		searcher->placeTime += deltaTime;

		if (order.hasPlace && order.isDoorway == false && searcher->lookDelay.Wait() == false)
		{
			searcher->lookDelay.AddDelay(0.5f);
			order.hasLook = map.FindEdge(searcher->report.position, order.look);
		}

		if (order.hasPlace && IsDoneWithPlace(map, *searcher) == false) continue;
		if (searcher->noPlaceDelay.Wait() || foundPlace) continue; // the others in the next frames

		if (order.hasPlace && order.isDoorway == false)
			map.LookAt(order.place); // also when he did not get there, so nobody else tries it
		if (order.hasPlace && order.isDoorway)
			searcher->watchDelay.AddDelay(15.0f);

		SearchOrder newOrder;
		newOrder.hasPlace = FindOrder(map, *searcher, searchers, style, newOrder);

		order = newOrder;
		searcher->placeTime = 0.0f;
		foundPlace = true;

		if (order.hasPlace == false)
			searcher->noPlaceDelay.AddDelay(1.0f);
	}
}
