#pragma once

// Small helpers the scenarios share.

#ifndef DISTRIBUTION

#include "../AiTest.h"

#include "../../../Entities/Npc/NpcBase.h"
#include "../../../Entities/Npc/Combat/CombatCoordinator.h"
#include "../../../Entities/Npc/Spatial/FleeField.h"

#include "../../../Entities/Player/Player.hpp"

#include <Navigation/NavGrid.h>
#include <Physics.h>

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

	// How long the puppet stays where he hid before the test takes him away: an NPC that saw him follows where he is for the know window
	// (NPC_AI_DESIGN.md 4.1), and a teleport is not a thing he can do.
	inline float HideTime() { return NpcSituationTuning::Get().combat.knowWindow + 0.5f; }

	// An NPC of the class `className` standing on the floor at `floor`, turned to `yaw`; `task` is the task point it starts on
	// (its post). The caller lets it settle.
	inline NpcBase& SpawnGuard(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const std::string& task = "", const char* className = "npc_guard")
	{
		std::map<std::string, std::string> keys;
		if (task.empty() == false)
			keys["target"] = task;

		NpcBase* npc = dynamic_cast<NpcBase*>(ctx.world.SpawnNpc(className, name, floor + glm::vec3(0.0f, 1.4f, 0.0f), yaw, keys));
		if (npc == nullptr)
			ctx.Abort("could not spawn the npc %s", name);
		return *npc;
	}

	// A task point (class "nav_point": walk there, wait, then go to `next`; a post when there is no next).
	inline void SpawnTaskPoint(Ctx& ctx, const char* name, const glm::vec3& floor, const std::string& next = "", float waitTime = 0.0f, float yawDegrees = 0.0f)
	{
		std::map<std::string, std::string> keys;
		keys["waitTime"] = std::to_string(waitTime);
		if (next.empty() == false)
			keys["target"] = next;

		if (ctx.world.SpawnEntity("nav_point", name, floor + glm::vec3(0.0f, 0.1f, 0.0f), yawDegrees, keys) == nullptr)
			ctx.Abort("could not spawn the task point %s", name);
	}

	// The longest a civilian takes to react to something `distance` away (the panic delay, with the spread and a frame or two).
	inline float ReactionTime(float distance)
	{
		return NpcMind::PanicDelayBase + NpcMind::PanicDelayPerMetre * distance + NpcMind::PanicDelaySpread + 0.1f;
	}

	// The body centre of an NPC is this far above the floor (the helpers of the world hand out centre points).
	inline const glm::vec3 CentreOffset(0.0f, 1.4f, 0.0f);

	inline glm::vec3 FloorOf(const glm::vec3& centre)
	{
		return centre - CentreOffset;
	}

	// `count` floor points round `centre` (a floor point), `distance` away with a view of it, one every 360 / count degrees. With `maxGap` the
	// ring is closed no further than that between neighbours (a group that stands within earshot: a shout reaches the next, and the hunt of
	// the player is one status, 10.1).
	inline bool Ring(Ctx& ctx, const glm::vec3& centre, int count, float distance, float firstYaw, std::vector<glm::vec3>& floors, float maxGap = 0.0f)
	{
		float step = 360.0f / static_cast<float>(count);
		if (maxGap > 0.0f)
			step = std::min(step, glm::degrees(2.0f * std::asin(std::min(1.0f, maxGap / (2.0f * distance)))));

		floors.clear();
		for (int i = 0; i < count; ++i)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(centre, distance, firstYaw + step * static_cast<float>(i), 30.0f, spot, 1.5f) == false)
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

	inline float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(glm::vec2(a.x - b.x, a.z - b.z));
	}

	// ── The stage of the civilian scenarios ─────────────────────────────────────────────────────────────────────────

	// An NPC of the class `className`, with the squad and the start task the map keys would give it.
	inline NpcBase& Spawn(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const char* className, const char* squad = "", const std::string& task = "")
	{
		std::map<std::string, std::string> keys;
		if (squad[0] != '\0')
			keys["squad"] = squad;
		if (task.empty() == false)
			keys["target"] = task;

		NpcBase* npc = dynamic_cast<NpcBase*>(ctx.world.SpawnNpc(className, name, floor + CentreOffset, yaw, keys));
		if (npc == nullptr)
			ctx.Abort("could not spawn the npc %s", name);
		return *npc;
	}

	// An empty level. The puppet is moved away before anybody is there to see where it started.
	inline glm::vec3 Room(Ctx& ctx)
	{
		const glm::vec3 floor = CleanRoom(ctx);
		ctx.puppet.GetPlayer()->Teleport(floor + FarAway); // at once, and unarmed: what it looks like at the first step frightens nobody
		ctx.puppet.SetLoadout(Loadout::Unarmed);
		return floor;
	}

	// A floor point `distance` from `from` toward `yaw` (within `tolerance` degrees) where a body lying there is in plain view of an eye
	// at `from` (a low wall hides a body that an eye-high line of sight clears).
	inline bool FindBodySpot(Ctx& ctx, const glm::vec3& from, float distance, float yaw, float tolerance, glm::vec3& floorOut)
	{
		for (float offset = 0.0f; offset <= tolerance; offset += 10.0f)
		{
			for (float side : { 1.0f, -1.0f })
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(from, distance, yaw + offset * side, 10.0f, spot, 1.0f) == false) continue;

				const glm::vec3 floor = FloorOf(spot);
				if (Physics::LineTrace(from + glm::vec3(0.0f, 2.1f, 0.0f), floor + glm::vec3(0.0f, 0.3f, 0.0f), BodyType::WorldOpaque).hasHit) continue;

				floorOut = floor;
				return true;
			}
		}
		return false;
	}

	inline float Yaw(const glm::vec3& from, const glm::vec3& to)
	{
		return World::YawDegrees(glm::vec3(to.x - from.x, 0.0f, to.z - from.z));
	}

	// The puppet looks from `from` toward `to` (the way its aim points).
	inline void Aim(Ctx& ctx, const glm::vec3& from, const glm::vec3& to)
	{
		if (Player* player = ctx.puppet.GetPlayer())
			player->cameraRotation.y = Yaw(from, to);
	}

	// Violence the player's hands do without a sound (a blade): what a witness sees. A shot is ctx.puppet.Shoot().
	inline void Strike(Ctx& ctx)
	{
		ctx.puppet.GetPlayer()->violanceCrimeActiveDelay.AddDelay(6.0f);
	}

	// ── The stage ────────────────────────────────────────────────────────────────────────────────────────────────

	// A civilian that has a guard in view, and the place the player will stand at. The guard looks away from the civilian (it
	// sees nothing of what happens there); the angles are in degrees from the way the civilian faces, which is toward the guard.
	struct Scene
	{
		glm::vec3 floor{};          // the civilian's place
		glm::vec3 guardFloor{};
		glm::vec3 puppetFloor{};
		float yaw = 0.0f;
		NpcBase* civilian = nullptr;
		NpcBase* guard = nullptr;
		NpcBase* victim = nullptr;      // when asked for: a guard standing in the civilian's view, to be killed
	};

	inline Scene Stage(Ctx& ctx, float guardDistance, float guardAngle, float puppetDistance, float puppetAngle, bool withVictim = false)
	{
		Scene scene;
		scene.floor = Room(ctx);

		bool found = false;
		for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
		{
			glm::vec3 guard, puppet;
			if (ctx.world.FindClearSpot(scene.floor, guardDistance, yaw + guardAngle, 10.0f, guard, 1.5f)
				&& ctx.world.FindClearSpot(scene.floor, puppetDistance, yaw + puppetAngle, 10.0f, puppet, 1.0f))
			{
				scene.yaw = yaw;
				scene.guardFloor = FloorOf(guard);
				scene.puppetFloor = FloorOf(puppet);
				found = true;
			}
		}

		if (found == false)
			ctx.Abort("no open ground with a view for a guard %.0f m and the player %.0f m from the civilian", guardDistance, puppetDistance);

		scene.civilian = &Spawn(ctx, "civilian", scene.floor, scene.yaw, "npc_civilian");
		scene.guard = &Spawn(ctx, "guard", scene.guardFloor, Yaw(scene.floor, scene.guardFloor), "npc_guard");

		ctx.Wait(3.0f);

		// The victim comes after the others, and the player is far away: a body made of it is where it fell.
		if (withVictim)
		{
			glm::vec3 bodySpot;
			if (FindBodySpot(ctx, scene.floor, 5.0f, scene.yaw, 30.0f, bodySpot) == false)
				ctx.Abort("no place 5 m ahead of the civilian where a body lies in plain view");
			scene.victim = &Spawn(ctx, "victim", bodySpot, 0.0f, "npc_guard");
		}

		ctx.Wait(1.0f);

		// A guard is made out by its uniform from where it stands in view (15.1): nobody told the civilian where it is.
		ctx.Check(scene.civilian->GetMind().NearestAuthority(scene.civilian->Position, Time::GameTime) != nullptr,
			"the civilian knows where the guard is (%.0f m away)", Flat(scene.floor, scene.guardFloor));
		return scene;
	}

	// The player is where the stage says, in view of the civilian.
	inline void Appear(Ctx& ctx, const Scene& scene)
	{
		ctx.puppet.SetLoadout(Loadout::Gun);
		ctx.puppet.TeleportTo(scene.puppetFloor);
		ctx.puppet.Hold(Posture::Still);
		Aim(ctx, scene.puppetFloor, scene.floor);
	}

	// A place where the flee field finds no way out (every way on from it passes the danger, so it ends trapped near it) and the danger in view of
	// it: found on the navigation grid with the field the Panic situation would build, so the map needs no special place.
	struct Corner
	{
		glm::vec3 civilian{};
		glm::vec3 threat{};
	};

	inline bool FindCorner(Ctx& ctx, const glm::vec3& around, Corner& corner, int& tried)
	{
		std::vector<int> cells;
		NavGrid::CellsInRadius(around, 70.0f, cells, 6.0f);

		tried = 0;
		for (size_t j = 0; j < cells.size(); j += 7)
		{
			const glm::vec3 threat = NavGrid::GetCell(cells[j]).floor;

			FleeField field;
			field.Begin(threat, NpcSituationTuning::Get().panic);
			for (int frame = 0; frame < 200 && (field.Busy() || field.Ready() == false); ++frame)
				field.Advance();
			if (field.Ready() == false) continue;

			for (size_t i = 0; i < cells.size(); ++i)
			{
				const glm::vec3 civilian = NavGrid::GetCell(cells[i]).floor;
				const float distance = Flat(civilian, threat);
				if (distance < 4.0f || distance > 8.0f) continue;
				if (ctx.world.HasLineOfSight(civilian + glm::vec3(0.0f, 1.6f, 0.0f), threat + glm::vec3(0.0f, 1.6f, 0.0f)) == false) continue;

				++tried;
				if (field.Step(civilian).state == FleeStep::State::Trapped)
				{
					corner.civilian = civilian;
					corner.threat = threat;
					return true;
				}
			}
		}
		return false;
	}


	// The first time (game time) an NPC said a bark, -1 when it never did; `npcId` "" for anybody.
	inline double BarkTime(const std::string& bark, const std::string& npcId = "", int nth = 0)
	{
		int seen = 0;
		for (const CombatCoordinator::BarkEntry& entry : CombatCoordinator::Get()->BarkLog())
		{
			if (entry.bark == bark && (npcId.empty() || entry.npcId == npcId) && seen++ == nth) return entry.time;
		}
		return -1.0;
	}

	// A combat situation about this subject is open.
	inline bool FightsOver(const std::string& subject)
	{
		return CombatCoordinator::Get()->FindSituation(SituationKind::Combat, subject) != nullptr;
	}

	// The angle in degrees between where an NPC's eyes point and the direction to a point.
	inline float GazeError(const NpcBase& npc, const glm::vec3& point)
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
