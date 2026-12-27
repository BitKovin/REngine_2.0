#include "Hunt.h"
#include "../NpcBase.h"

#include <Level.hpp>
#include <Time.hpp>

#include <algorithm>

HuntOrder Hunt::Report(const HuntReport& report)
{
	auto hunter = std::find_if(hunters.begin(), hunters.end(), [&](const Hunter& hunter) { return hunter.report.npcId == report.npcId; });

	if (hunter == hunters.end())
		hunter = hunters.insert(hunters.end(), Hunter());

	if (foundBy == report.npcId)
		foundBy = ""; // he lost the target again

	hunter->report = report;
	hunter->missedReports = 0;

	return hunter->order;
}

bool Hunt::Has(const std::string& npcId) const
{
	return std::any_of(hunters.begin(), hunters.end(), [&](const Hunter& hunter) { return hunter.report.npcId == npcId; });
}

void Hunt::Update(float deltaTime)
{
	RemoveMissingHunters();

	if (hunters.empty()) return;

	timeLeft -= deltaTime;

	UpdateNews();
	UpdateSearch(deltaTime);

	for (Hunter& hunter : hunters)
	{
		hunter.order.search = hunter.searcher.order;
		hunter.order.foundBy = foundBy;
		hunter.order.isOver = timeLeft <= 0.0f;
	}
}

// Somebody who does not hunt any more is dead, or does something else. Or he has found the target.
void Hunt::RemoveMissingHunters()
{
	for (Hunter& hunter : hunters)
	{
		hunter.missedReports++;

		if (hunter.missedReports <= 2) continue;

		NpcBase* npc = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(hunter.report.npcId));

		if (npc && npc->HasTag("dead") == false && npc->IsDealingWith(targetId))
			foundBy = npc->Id;
	}

	hunters.erase(std::remove_if(hunters.begin(), hunters.end(), [](const Hunter& hunter) { return hunter.missedReports > 2; }), hunters.end());
}

// The hunt starts again where one of them saw the target for a moment.
void Hunt::UpdateNews()
{
	const Hunter& newest = *std::max_element(hunters.begin(), hunters.end(), [](const Hunter& a, const Hunter& b) { return a.report.lastSeenTime < b.report.lastSeenTime; });

	if (newest.report.lastSeenTime < map.GetLostTime() + 0.5) return;

	map.Start(newest.report.lastSeenPosition, newest.report.lastSeenVelocity, newest.report.lastSeenTime, newest.report.search.position);
	timeLeft = duration;

	for (Hunter& hunter : hunters)
		hunter.searcher = Searcher();
}

void Hunt::UpdateSearch(float deltaTime)
{
	std::vector<Searcher*> searchers;

	for (Hunter& hunter : hunters)
	{
		hunter.searcher.report = hunter.report.search;
		searchers.push_back(&hunter.searcher);
	}

	SearchStyle style;
	style.targetId = targetId;

	GiveSearchOrders(map, searchers, style, deltaTime);
}
