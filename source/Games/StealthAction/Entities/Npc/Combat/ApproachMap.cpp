#include "ApproachMap.h"

#include <MathHelper.hpp>
#include <Physics.h>
#include <Time.hpp>

#include <algorithm>
#include <cmath>

static vec3 GetFlatDirection(const vec3& from, const vec3& to)
{
	const vec3 direction = MathHelper::XZ(to - from);
	return length(direction) > 0.001f ? normalize(direction) : vec3();
}

static float GetAngle(const vec3& a, const vec3& b)
{
	return glm::degrees(std::acos(glm::clamp(dot(a, b), -1.0f, 1.0f)));
}

void ApproachMap::Update(const vec3& newTarget)
{
	const bool isOld = Time::GameTime - builtTime > 1.5;
	const bool hasMoved = distance(MathHelper::XZ(newTarget), MathHelper::XZ(target)) > 3.0f;

	if (isOld == false && hasMoved == false) return;

	target = newTarget;
	builtTime = Time::GameTime;

	Build();
}

void ApproachMap::Build()
{
	ways.clear();
	wayOfNode.clear();

	if (NavigationSystem::BuildReachTree(target, 35.0f, 512, nodes) == false) return;

	FindVisibleNodes();

	const std::vector<Crossing> crossings = FindCrossings();

	GroupCrossings(crossings);
	GiveHiddenNodesWays();
	FindCorners(crossings);
	RemoveSmallWays();
}

void ApproachMap::FindVisibleNodes()
{
	const vec3 eye = target + vec3(0, 0.4f, 0);

	isVisible.assign(nodes.size(), false);

	for (size_t i = 0; i < nodes.size(); i++)
	{
		if (nodes[i].parent < 0)
			isVisible[i] = true; // the target stands on it
		else if (nodes[i].cost < 30.0f)
			isVisible[i] = Physics::LineTrace(eye, nodes[i].center + vec3(0, 1.4f, 0), BodyType::World | BodyType::MainBody).hasHit == false;
	}
}

std::vector<ApproachMap::Crossing> ApproachMap::FindCrossings() const
{
	std::vector<Crossing> crossings;

	for (int i = 0; i < (int)nodes.size(); i++)
	{
		const int next = nodes[i].parent;

		if (isVisible[i] || next < 0 || isVisible[next] == false) continue;

		const vec3 direction = GetFlatDirection(target, nodes[i].portal);

		if (direction != vec3())
			crossings.push_back({ i, nodes[i].portal, direction, nodes[next].cost });
	}

	// the nearest one first: it becomes the entry of its way
	std::sort(crossings.begin(), crossings.end(), [](const Crossing& a, const Crossing& b) { return a.cost < b.cost; });

	return crossings;
}

// Crossings next to each other are one way.
void ApproachMap::GroupCrossings(const std::vector<Crossing>& crossings)
{
	wayOfNode.assign(nodes.size(), -1);

	for (const Crossing& crossing : crossings)
	{
		auto way = std::find_if(ways.begin(), ways.end(), [&](const WayIn& way)
			{
				return GetAngle(way.direction, crossing.direction) < 25.0f || distance(way.entry, crossing.point) < 3.0f;
			});

		if (way == ways.end())
		{
			WayIn newWay;
			newWay.entry = crossing.point;
			newWay.direction = crossing.direction;
			newWay.cornerCost = 10000.0f;

			way = ways.insert(ways.end(), newWay);
		}

		wayOfNode[crossing.node] = (int)(way - ways.begin());
	}
}

// From every hidden node along the way to the target until a node with a known way.
void ApproachMap::GiveHiddenNodesWays()
{
	for (int i = 0; i < (int)nodes.size(); i++)
	{
		if (isVisible[i]) continue;

		int node = i;

		while (node >= 0 && isVisible[node] == false && wayOfNode[node] < 0)
			node = nodes[node].parent;

		if (node < 0 || isVisible[node]) continue;

		wayOfNode[i] = wayOfNode[node];
		ways[wayOfNode[i]].hiddenAreas++;
	}
}

// A little behind the edge where the way comes into sight.
void ApproachMap::FindCorners(const std::vector<Crossing>& crossings)
{
	for (const Crossing& crossing : crossings)
	{
		WayIn& way = ways[wayOfNode[crossing.node]];

		if (crossing.cost >= way.cornerCost) continue;

		const vec3 inside = nodes[crossing.node].center - crossing.point;
		const float insideLength = std::max(length(MathHelper::XZ(inside)), 0.001f);

		way.corner = crossing.point + inside * std::min(2.0f / insideLength, 1.0f);
		way.cornerCost = crossing.cost;
	}
}

// The shadow behind a crate is not a way.
void ApproachMap::RemoveSmallWays()
{
	std::vector<WayIn> bigWays;
	std::vector<int> newIndex(ways.size(), -1);

	for (size_t i = 0; i < ways.size(); i++)
	{
		if (ways[i].hiddenAreas < 3) continue;

		newIndex[i] = (int)bigWays.size();
		bigWays.push_back(ways[i]);
	}

	ways = bigWays;

	for (int& way : wayOfNode)
	{
		if (way >= 0)
			way = newIndex[way];
	}
}

int ApproachMap::GetWayOf(const vec3& position) const
{
	// the polygon he stands on
	int nearestNode = -1;
	float nearestDistance = 3.0f;

	for (int i = 0; i < (int)wayOfNode.size(); i++)
	{
		if (std::abs(nodes[i].center.y - position.y) > 2.5f) continue;

		const float nodeDistance = distance(MathHelper::XZ(nodes[i].center), MathHelper::XZ(position));

		if (nodeDistance < nearestDistance)
		{
			nearestDistance = nodeDistance;
			nearestNode = i;
		}
	}

	if (nearestNode >= 0 && wayOfNode[nearestNode] >= 0) return wayOfNode[nearestNode];

	// he is in sight already: the way in his direction
	const vec3 direction = GetFlatDirection(target, position);

	int nearestWay = -1;
	float nearestAngle = 1000.0f;

	for (int i = 0; i < (int)ways.size(); i++)
	{
		const float angle = GetAngle(ways[i].direction, direction);

		if (angle < nearestAngle)
		{
			nearestAngle = angle;
			nearestWay = i;
		}
	}

	return nearestWay;
}

float ApproachMap::GetAngleBetween(int wayA, int wayB) const
{
	return GetAngle(ways[wayA].direction, ways[wayB].direction);
}
