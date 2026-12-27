#include "LookAround.h"
#include "../NpcBase.h"

#include <Physics.h>

#include <algorithm>

bool LookAround::GoAndLook(NpcBase& npc, const vec3& place, float deltaTime)
{
	const bool arrived = npc.WalkTo(place, 1.0f) || npc.CantGetCloser();

	if (arrived == false)
	{
		Stop();
		return false;
	}

	return Update(npc, deltaTime);
}

SearchReport LookAround::Search(NpcBase& npc, const SearchOrder& order, float deltaTime)
{
	SearchReport report;
	report.position = npc.Position;
	report.eyes = npc.GetEyes();
	report.lookedAtPlace = order.place;

	if (order.hasLook)
		npc.GlanceAt(order.look);

	if (order.hasPlace == false)
	{
		if (Update(npc, deltaTime))
			Stop(); // and again, until he is told where to go
	}
	else if (order.isDoorway)
	{
		if (npc.WalkTo(order.place, 0.6f) || npc.CantGetCloser())
			npc.LookTowards(order.look - npc.Position);
	}
	else
	{
		report.hasLookedAround = GoAndLook(npc, order.place, deltaTime);
	}

	return report;
}

bool LookAround::Update(NpcBase& npc, float deltaTime)
{
	if (directions.empty())
		Start(npc);

	npc.LookTowards(directions[current]);

	currentTime += deltaTime;

	if (currentTime > lookTime && current + 1 < (int)directions.size())
	{
		current++;
		currentTime = 0.0f;
	}

	return currentTime > lookTime;
}

void LookAround::Start(const NpcBase& npc)
{
	struct Direction
	{
		float angle; // to where he faces, in degrees
		vec3 vector;
		float openDistance; // to the next wall
	};

	const vec3 eyes = npc.GetEyes().position;
	const vec3 facing = vec3(0, MathHelper::FindLookAtRotation(vec3(), npc.movingDirection).y, 0);

	std::vector<Direction> open;

	for (float angle = -150.0f; angle <= 180.0f; angle += 30.0f)
	{
		const vec3 vector = MathHelper::GetForwardVector(facing + vec3(0, angle, 0));
		const auto hit = Physics::LineTrace(eyes, eyes + vector * 15.0f, BodyType::WorldOpaque);

		open.push_back({ angle, vector, hit.hasHit ? distance(eyes, hit.position) : 15.0f });
	}

	// Behind him is where he comes from, he knows that.
	std::sort(open.begin(), open.end(), [](const Direction& a, const Direction& b)
	{
		const float distanceA = std::abs(a.angle) > 140.0f ? a.openDistance * 0.4f : a.openDistance;
		const float distanceB = std::abs(b.angle) > 140.0f ? b.openDistance * 0.4f : b.openDistance;

		return distanceA > distanceB;
	});

	std::vector<Direction> chosen;

	for (const Direction& direction : open)
	{
		if ((int)chosen.size() == directionCount) break;

		const bool isWall = direction.openDistance < 3.0f && chosen.empty() == false;
		const bool isNextToOther = std::any_of(chosen.begin(), chosen.end(), [&](const Direction& other) { return dot(other.vector, direction.vector) > cos(glm::radians(50.0f)); });

		if (isWall == false && isNextToOther == false)
			chosen.push_back(direction);
	}

	std::sort(chosen.begin(), chosen.end(), [](const Direction& a, const Direction& b) { return a.angle < b.angle; });

	if (std::abs(chosen.back().angle) < std::abs(chosen.front().angle)) // he starts at the nearer end
		std::reverse(chosen.begin(), chosen.end());

	directions.clear();

	for (const Direction& direction : chosen)
		directions.push_back(direction.vector);

	current = 0;
	currentTime = 0.0f;
}
