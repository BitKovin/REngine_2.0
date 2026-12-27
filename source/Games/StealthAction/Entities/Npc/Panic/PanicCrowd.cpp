#include "PanicCrowd.h"

#include <MathHelper.hpp>

#include <algorithm>

FleeWay PanicCrowd::Report(const PanicReport& report)
{
	auto runner = std::find_if(runners.begin(), runners.end(), [&](const Runner& runner) { return runner.report.npcId == report.npcId; });

	if (runner == runners.end())
		runner = runners.insert(runners.end(), Runner());

	runner->report = report;
	runner->missedReports = 0;

	return runner->way;
}

void PanicCrowd::Update()
{
	RemoveMissingRunners();

	if (runners.empty()) return;

	UpdateMap();
	UpdateWays();
}

// Somebody who does not report any more has calmed down, is dead or runs from somebody else.
void PanicCrowd::RemoveMissingRunners()
{
	for (Runner& runner : runners)
		runner.missedReports++;

	runners.erase(std::remove_if(runners.begin(), runners.end(), [](const Runner& runner) { return runner.missedReports > 2; }), runners.end());
}

void PanicCrowd::UpdateMap()
{
	// The one who noticed it last knows best where it is.
	const Danger* danger = &runners[0].report.danger;
	double shotTime = danger->shotTime;

	for (const Runner& runner : runners)
	{
		if (runner.report.danger.noticedTime > danger->noticedTime)
			danger = &runner.report.danger;

		shotTime = std::max(shotTime, runner.report.danger.shotTime);
	}

	// The first shot has scared them. With every other one they run further.
	if (lastShotTime >= 0.0 && shotTime > lastShotTime + 0.05)
		safeDistance = std::min(safeDistance + 10.0f, FleeMap::maxSafeDistance);

	lastShotTime = std::max(shotTime, 0.0);

	const bool hasMoved = distance(MathHelper::XZ(danger->position), MathHelper::XZ(map.GetDanger())) > 4.0f;

	// The map is finished first, else somebody who moves all the time would never let it.
	if (map.IsWorking() == false && (hasMoved || map.IsReady() == false))
		map.Start(danger->position, safeDistance);

	map.SetSafeDistance(safeDistance);
	map.Update();

	if (map.IsReady() == false || map.IsWorking() || crowdDelay.Wait()) return;

	std::vector<vec3> people;

	for (const Runner& runner : runners)
		people.push_back(runner.report.position);

	map.SetCrowd(people);
	crowdDelay.AddDelay(0.5f);
}

void PanicCrowd::UpdateWays()
{
	for (Runner& runner : runners)
	{
		const vec3 position = runner.report.position;

		runner.way = map.GetWay(position);

		if (runner.way.kind != FleeWay::Kind::Run) continue;

		// Away from the others who are too close.
		for (const Runner& other : runners)
		{
			const vec3 away = MathHelper::XZ(position - other.report.position);
			const float closeness = 1.0f - length(away) / 1.1f;

			if (&other != &runner && closeness > 0.0f)
				runner.way.direction += MathHelper::Normalized(away) * closeness;
		}

		runner.way.direction = MathHelper::Normalized(runner.way.direction);
	}
}
