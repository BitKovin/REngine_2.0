#pragma once

#include "SearchOrders.h"

// What a guard who hunts tells about himself. Every frame he sends it and gets his HuntOrder back
// (HuntingInvestigation::LateUpdate).
struct HuntReport
{
	std::string npcId;
	std::string fraction;
	std::string targetId;

	vec3 lastSeenPosition = vec3(); // where he saw the target last
	vec3 lastSeenVelocity = vec3(); // where it ran then
	double lastSeenTime = 0.0;

	SearchReport search;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(HuntReport, npcId, fraction, targetId, lastSeenPosition, lastSeenVelocity, lastSeenTime, search)
};

// What a guard who hunts has to do.
struct HuntOrder
{
	SearchOrder search;

	std::string foundBy; // this one has found the target and calls the others
	bool isOver = false;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(HuntOrder, search, foundBy, isOver)
};

struct Hunter
{
	HuntReport report;
	HuntOrder order;

	Searcher searcher;

	int missedReports = 0; // frames since his last report

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Hunter, report, order, searcher)
};

// The guards of one fraction who lost their target in the same area. They search the ground together (SearchOrders) and share one
// timer: it starts again with every sign of the target, and when it runs out all of them go back to their jobs.
//
// Like CombatSquad it only works with what they reported and does not change any NPC, so it is safe in AsyncUpdate.
class Hunt
{
public:
	Hunt() = default;
	Hunt(const std::string& targetId, const std::string& fraction) : targetId(targetId), fraction(fraction) {}

	HuntOrder Report(const HuntReport& report);

	void Update(float deltaTime);

	bool IsEmpty() const { return hunters.empty(); }
	bool Has(const std::string& npcId) const;

	float GetTimeLeft() const { return glm::clamp(timeLeft / duration, 0.0f, 1.0f); } // 1 = it has just started

	std::string targetId;
	std::string fraction;

	std::vector<Hunter> hunters;
	SearchMap map;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Hunt, targetId, fraction, hunters, map, timeLeft, foundBy)

private:
	void RemoveMissingHunters();
	void UpdateNews();
	void UpdateSearch(float deltaTime);

	static constexpr float duration = 60.0f;

	float timeLeft = duration;
	std::string foundBy;
};
