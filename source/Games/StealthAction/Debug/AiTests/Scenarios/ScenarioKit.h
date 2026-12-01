#pragma once

// Small helpers the scenarios share.

#ifndef DISTRIBUTION

#include "../AiTest.h"

#include "../../../Entities/Npc/Npc.h"
#include "../../../Entities/Npc/Director/NpcDirector.h"

#include <Time.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace AiTest::Kit
{
	inline std::vector<Snapshot> Alive(Ctx& ctx)
	{
		std::vector<Snapshot> result;
		for (const Snapshot& snapshot : ctx.probe.Latest())
		{
			if (snapshot.alive) result.push_back(snapshot);
		}
		return result;
	}

	// Eye points of every living NPC.
	inline std::vector<glm::vec3> Eyes(Ctx& ctx)
	{
		std::vector<glm::vec3> eyes;
		for (const Snapshot& snapshot : Alive(ctx))
			eyes.push_back(snapshot.position + glm::vec3(0.0f, 0.6f, 0.0f));
		return eyes;
	}

	// ── The new brain ───────────────────────────────────────────────────────────────────────────────────────────────

	inline const glm::vec3 FarAway(300.0f, 100.0f, 300.0f);

	// A guard of the new class standing on the floor at `floor`, turned to `yaw`; `task` is the task point it starts on
	// (its post). The caller lets it settle.
	inline Npc& SpawnGuard(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const std::string& task = "", const char* profile = "guard")
	{
		std::map<std::string, std::string> keys;
		keys["profile"] = profile;
		if (task.empty() == false)
			keys["target"] = task;

		Npc* npc = dynamic_cast<Npc*>(ctx.world.SpawnNpc("npc", name, floor + glm::vec3(0.0f, 1.4f, 0.0f), yaw, keys));
		if (npc == nullptr)
			ctx.Abort("could not spawn the npc %s", name);
		return *npc;
	}

	// A task point (class "nav_point": walk there, wait, then go to `next`; a post when there is no next).
	inline void SpawnTaskPoint(Ctx& ctx, const char* name, const glm::vec3& floor, const std::string& next = "", float waitTime = 0.0f)
	{
		std::map<std::string, std::string> keys;
		keys["waitTime"] = std::to_string(waitTime);
		if (next.empty() == false)
			keys["target"] = next;

		if (ctx.world.SpawnEntity("nav_point", name, floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, keys) == nullptr)
			ctx.Abort("could not spawn the task point %s", name);
	}

	// The body centre of an NPC is this far above the floor (the helpers of the world hand out centre points).
	inline const glm::vec3 CentreOffset(0.0f, 1.4f, 0.0f);

	inline glm::vec3 FloorOf(const glm::vec3& centre)
	{
		return centre - CentreOffset;
	}

	// `count` floor points round `centre` (a floor point), `distance` away with a view of it, one every 360 / count degrees.
	inline bool Ring(Ctx& ctx, const glm::vec3& centre, int count, float distance, float firstYaw, std::vector<glm::vec3>& floors)
	{
		floors.clear();
		for (int i = 0; i < count; ++i)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(centre, distance, firstYaw + 360.0f * static_cast<float>(i) / static_cast<float>(count), 30.0f, spot, 1.5f) == false)
				return false;
			floors.push_back(FloorOf(spot));
		}
		return true;
	}

	// An empty level: the map's own NPCs are gone and the puppet is far away. Returns the floor where the puppet started.
	inline glm::vec3 CleanRoom(Ctx& ctx)
	{
		const glm::vec3 start = ctx.puppet.Position();

		ctx.world.RemoveNpcs();

		glm::vec3 floor;
		if (ctx.world.SnapToFloor(start, floor) == false)
			ctx.Abort("the start position has no navigation grid cell");

		ctx.puppet.Park(floor + FarAway);
		return floor;
	}

	// The first time (game time) an NPC said a bark, -1 when it never did; `npcId` "" for anybody.
	inline double BarkTime(const std::string& bark, const std::string& npcId = "", int nth = 0)
	{
		int seen = 0;
		for (const NpcDirector::BarkEntry& entry : NpcDirector::Get()->BarkLog())
		{
			if (entry.bark == bark && (npcId.empty() || entry.npcId == npcId) && seen++ == nth) return entry.time;
		}
		return -1.0;
	}

	// A combat situation about this subject is open.
	inline bool FightsOver(const std::string& subject)
	{
		return NpcDirector::Get()->FindSituation(SituationKind::Combat, subject) != nullptr;
	}

	inline float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(glm::vec2(a.x - b.x, a.z - b.z));
	}

	// The angle in degrees between where an NPC's eyes point and the direction to a point.
	inline float GazeError(const Npc& npc, const glm::vec3& point)
	{
		if (npc.observer == nullptr) return 180.0f;

		const glm::vec3 toPoint = point - npc.observer->position;
		if (glm::length(toPoint) < 0.01f) return 0.0f;

		const float cosine = glm::dot(glm::normalize(npc.observer->forward), glm::normalize(toPoint));
		return glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f)));
	}

	// Whether two JSON values are the same, numbers to within `tolerance`. `where` says where they first differ.
	inline bool JsonNear(const json& a, const json& b, double tolerance, std::string& where, const std::string& path = "")
	{
		if (a.is_number() && b.is_number())
		{
			if (std::abs(a.get<double>() - b.get<double>()) <= tolerance) return true;
			where = path + ": " + a.dump() + " against " + b.dump();
			return false;
		}

		if (a.type() != b.type())
		{
			where = path + ": a " + std::string(a.type_name()) + " against a " + b.type_name();
			return false;
		}

		if (a.is_object())
		{
			for (auto it = a.begin(); it != a.end(); ++it)
			{
				if (b.contains(it.key()) == false)
				{
					where = path + "/" + it.key() + ": missing after";
					return false;
				}
				if (JsonNear(it.value(), b[it.key()], tolerance, where, path + "/" + it.key()) == false) return false;
			}
			for (auto it = b.begin(); it != b.end(); ++it)
			{
				if (a.contains(it.key()) == false)
				{
					where = path + "/" + it.key() + ": missing before";
					return false;
				}
			}
			return true;
		}

		if (a.is_array())
		{
			if (a.size() != b.size())
			{
				where = path + ": " + std::to_string(a.size()) + " items against " + std::to_string(b.size());
				return false;
			}
			for (size_t i = 0; i < a.size(); ++i)
			{
				if (JsonNear(a[i], b[i], tolerance, where, path + "[" + std::to_string(i) + "]") == false) return false;
			}
			return true;
		}

		if (a == b) return true;
		where = path + ": " + a.dump() + " against " + b.dump();
		return false;
	}
}

#endif
