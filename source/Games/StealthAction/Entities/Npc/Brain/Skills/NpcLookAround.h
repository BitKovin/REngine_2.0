#pragma once

// The look-around of a search (NPC_AI_DESIGN.md 12, 19): at a stop the head goes through a few directions that are open and not
// searched yet, never at a wall, and on the move it glances to a side that opens (a doorway, a room entrance). A direction is worth the
// unsearched probability of the search map that lies along it, within reach and in front of the first wall; a stop with no map (the end
// of a chase) takes the most open directions. Everything it reads is the world's geometry and the search map: no target is read.

#include "NpcSkill.h"
#include "../../NpcBase.h"
#include "../../Spatial/SearchMap.h"

#include <MathHelper.hpp>
#include <Physics.h>
#include <RandomHelper.h>

#include <algorithm>
#include <cmath>
#include <vector>

class NpcLookAround
{
public:

	void Reset()
	{
		directions.clear();
		startedAt = -1.0;
	}

	bool Started() const { return startedAt >= 0.0; }

	// Picks the directions at the stop the NPC stands at, and starts the sweep that lasts `duration` seconds.
	void Begin(const NpcContext& context, const SearchMap* map, float duration)
	{
		const NpcPursuitTuning& tuning = context.profile.pursuit;
		constexpr int buckets = 12;
		const float step = glm::two_pi<float>() / buckets;

		const vec3 eye = context.body.EyePosition();
		const vec3 facing = Facing(context);

		float open[buckets];
		float weight[buckets] = {};

		for (int i = 0; i < buckets; ++i)
		{
			open[i] = ClearGround(eye, Direction(i * step), tuning.lookRange);

			if (open[i] >= tuning.lookMinOpen)
				weight[i] = 0.01f * open[i] / tuning.lookRange;
		}

		// What is not searched yet and can be seen along a direction.
		if (map != nullptr)
		{
			for (int cell = 0; cell < map->Count(); ++cell)
			{
				const float probability = map->Probability(cell);
				if (probability <= 0.0f) continue;

				const vec3 to = MathHelper::XZ(map->Floor(cell) - eye);
				const float distance = glm::length(to);
				if (distance < 0.5f || distance > tuning.lookRange) continue;

				const int bucket = Bucket(to, step, buckets);
				if (distance > open[bucket] + 1.5f || open[bucket] < tuning.lookMinOpen) continue;

				weight[bucket] += probability / (1.0f + distance / 10.0f);
			}
		}

		// The best directions that are not next to each other, then the most open ones when there are not enough of them.
		std::vector<int> chosen;
		for (int pick = 0; pick < tuning.lookDirections; ++pick)
		{
			int best = -1;
			for (int i = 0; i < buckets; ++i)
			{
				if (weight[i] <= 0.0f) continue;
				if (std::any_of(chosen.begin(), chosen.end(), [&](int c) { return std::min((i - c + buckets) % buckets, (c - i + buckets) % buckets) < 2; })) continue;
				if (best < 0 || weight[i] > weight[best]) best = i;
			}

			if (best < 0) break;
			chosen.push_back(best);
		}

		if (chosen.empty())
		{
			// A walled-in stop: the longest view it has.
			int best = 0;
			for (int i = 1; i < buckets; ++i)
			{
				if (open[i] > open[best]) best = i;
			}
			chosen.push_back(best);
		}

		// The head sweeps one way round from where it faces.
		const float from = std::atan2(facing.x, facing.z);
		std::sort(chosen.begin(), chosen.end(), [&](int a, int b) { return Offset(a * step, from) < Offset(b * step, from); });

		directions.clear();
		for (const int bucket : chosen)
			directions.push_back(Direction(bucket * step));

		startedAt = context.now;
		length = std::max(0.5f, duration);
	}

	// The point to look at now.
	vec3 Gaze(const NpcContext& context) const
	{
		if (directions.empty()) return context.body.EyePosition();

		const int count = static_cast<int>(directions.size());
		const int index = std::clamp(static_cast<int>((context.now - startedAt) / length * count), 0, count - 1);
		return context.body.EyePosition() + directions[index] * 6.0f;
	}

	bool Done(double now) const { return Started() && now - startedAt >= length; }

	// On the move: now and then a look to a side that is open. True with the point while it lasts.
	bool SideGlance(const NpcContext& context, const vec3& heading, vec3& point)
	{
		const NpcPursuitTuning& tuning = context.profile.pursuit;

		if (context.now < glanceUntil)
		{
			point = glancePoint;
			return true;
		}

		if (context.now < nextGlanceAt || glm::length(heading) < 0.01f) return false;

		nextGlanceAt = context.now + tuning.glanceInterval[0] + (tuning.glanceInterval[1] - tuning.glanceInterval[0]) * RandomHelper::RandomFloat();

		const vec3 eye = context.body.EyePosition();
		const float first = RandomHelper::RandomFloat() < 0.5f ? 90.0f : -90.0f;

		for (const float yaw : { first, -first })
		{
			const vec3 direction = glm::normalize(MathHelper::RotateVector(glm::normalize(heading), vec3(0.0f, yaw, 0.0f)));
			if (ClearGround(eye, direction, tuning.glanceOpen) < tuning.glanceOpen) continue;

			glancePoint = eye + direction * 6.0f;
			glanceUntil = context.now + tuning.glanceTime;
			point = glancePoint;
			return true;
		}

		return false;
	}

private:

	std::vector<vec3> directions;
	double startedAt = -1.0;
	float length = 1.0f;

	double nextGlanceAt = 0.0;
	double glanceUntil = -1.0;
	vec3 glancePoint = vec3();

	static vec3 Direction(float angle) { return vec3(std::sin(angle), 0.0f, std::cos(angle)); }

	static int Bucket(const vec3& flat, float step, int buckets)
	{
		float angle = std::atan2(flat.x, flat.z);
		if (angle < 0.0f) angle += glm::two_pi<float>();
		return static_cast<int>(std::round(angle / step)) % buckets;
	}

	// The signed turn from `from` to `angle`, 0 to 2 pi (one way round, starting at the facing).
	static float Offset(float angle, float from)
	{
		float turn = std::fmod(angle - from, glm::two_pi<float>());
		return turn < 0.0f ? turn + glm::two_pi<float>() : turn;
	}

	// How far the eye sees along a flat direction before the world stops it, up to `range`.
	static float ClearGround(const vec3& eye, const vec3& direction, float range)
	{
		const auto hit = Physics::LineTrace(eye, eye + direction * range, BodyType::World);
		return hit.hasHit ? glm::distance(hit.position, eye) : range;
	}

	static vec3 Facing(const NpcContext& context)
	{
		const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(context.npc.mesh->Rotation));
		return glm::length(forward) > 0.01f ? glm::normalize(forward) : vec3(0.0f, 0.0f, 1.0f);
	}
};
