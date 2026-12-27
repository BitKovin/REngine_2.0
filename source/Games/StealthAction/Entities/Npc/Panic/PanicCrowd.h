#pragma once

#include "FleeMap.h"

#include <Delay.hpp>
#include <Helpers/JsonMacros.hpp>
#include <json.hpp>

#include <string>

// Somebody or something that people run from.
struct Danger
{
	std::string id; // who it is. Everybody who runs from the same one is in the same PanicCrowd
	vec3 position = vec3();
	bool isBody = false; // it does not hurt anybody

	double noticedTime = -1000.0;
	double shotTime = -1000.0;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Danger, id, position, isBody, noticedTime, shotTime)
};

// What somebody who panics tells about himself. Every frame he sends it and gets his FleeWay back (Panic::UpdateFear).
struct PanicReport
{
	std::string npcId;
	vec3 position = vec3();
	Danger danger;
};

// Everybody who runs from the same danger. They share one FleeMap and do not run into each other.
//
// Like CombatSquad and Hunt it only works with what they reported and does not change any NPC, so it is safe in AsyncUpdate.
// It is not saved: they are in it again as soon as they report.
class PanicCrowd
{
public:
	PanicCrowd(const std::string& dangerId) : dangerId(dangerId) {}

	FleeWay Report(const PanicReport& report);

	void Update();

	bool IsEmpty() const { return runners.empty(); }
	int GetSize() const { return (int)runners.size(); }
	const FleeMap& GetMap() const { return map; }
	float GetSafeDistance() const { return safeDistance; }

	std::string dangerId;

private:
	struct Runner
	{
		PanicReport report;
		FleeWay way;

		int missedReports = 0; // frames since his last report
	};

	void RemoveMissingRunners();
	void UpdateMap();
	void UpdateWays();

	std::vector<Runner> runners;

	FleeMap map;
	float safeDistance = 35.0f;
	double lastShotTime = -1.0; // -1 = he has just begun
	Delay crowdDelay;
};
