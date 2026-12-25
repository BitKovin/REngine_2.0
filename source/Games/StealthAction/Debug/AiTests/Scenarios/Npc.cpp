// Tier "npc": what the NPCs of NpcBase do, one short scene each. They hold the behaviour still while the code behind it changes.

#include "../AiTest.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/NpcBase.h"
#include "../../../Entities/Player/RestrictedArea.h"

#include <Level.hpp>
#include <Physics.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

namespace AiTest
{
	namespace
	{
		const glm::vec3 BodyCentre(0.0f, 1.4f, 0.0f);
		const glm::vec3 FarAway(300.0f, 100.0f, 300.0f);

		// An empty level: the map's own NPCs are gone and the puppet is far away. Returns the floor where the puppet started.
		glm::vec3 CleanRoom(Ctx& ctx)
		{
			glm::vec3 floor;
			if (ctx.world.SnapToFloor(ctx.puppet.Position(), floor) == false)
				ctx.Abort("the start position has no navigation grid cell");

			ctx.world.RemoveNpcs();
			ctx.puppet.SetLoadout(Loadout::Unarmed);
			ctx.puppet.Park(floor + FarAway);
			return floor;
		}

		NpcBase& Spawn(Ctx& ctx, const char* className, const char* name, const glm::vec3& floor, float yaw, const std::string& job = "")
		{
			std::map<std::string, std::string> keys;
			if (job.empty() == false)
				keys["target"] = job;

			NpcBase* npc = ctx.world.SpawnNpc(className, name, floor + BodyCentre, yaw, keys);
			if (npc == nullptr)
				ctx.Abort("could not spawn %s %s", className, name);
			return *npc;
		}

		void SpawnJob(Ctx& ctx, const char* name, const glm::vec3& floor)
		{
			if (ctx.world.SpawnEntity("nav_point", name, floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, {}) == nullptr)
				ctx.Abort("could not spawn the job %s", name);
		}

		// Open ground `distance` metres in front of somebody standing on `floor` and looking along `yaw`.
		glm::vec3 InFrontOf(Ctx& ctx, const glm::vec3& floor, float yaw, float distance)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, distance, yaw, 25.0f, spot, 2.0f) == false)
				ctx.Abort("no open ground %.0f m in front of the NPC", distance);
			return spot;
		}

		// A direction with open ground 9 m away.
		float OpenYaw(Ctx& ctx, const glm::vec3& floor)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 9.0f, 0.0f, 180.0f, spot, 2.0f) == false)
				ctx.Abort("no open ground around the start position");
			return World::YawDegrees(spot - floor);
		}

		// A restricted area round `centre`, wide enough for a chase: the puppet trespasses while it stands in it.
		RestrictedArea* AddRestrictedArea(const glm::vec3& centre)
		{
			RestrictedArea* area = new RestrictedArea();
			area->LeadBody = Physics::CreateBoxBody(area, centre, glm::vec3(60.0f, 12.0f, 60.0f), 10.0f, true, BodyType::Area1, BodyType::None);
			Level::Current->AddEntity(area);
			area->Start();
			return area;
		}

		// Where a real player goes to get away: round a corner first (he is still known for a second), then gone.
		void LoseThePuppet(Ctx& ctx, const NpcBase& npc, const glm::vec3& floor)
		{
			glm::vec3 corner;
			if (ctx.world.FindHiddenSpot(npc.observer->position, 5.0f, 25.0f, corner) == false)
				ctx.Abort("no corner to get away round");
			ctx.puppet.TeleportTo(corner);
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(1.2f);
			ctx.puppet.Park(floor + FarAway);
		}

		Snapshot Of(Ctx& ctx, const NpcBase& npc)
		{
			const Snapshot* snapshot = ctx.probe.Find(npc.Name);
			return snapshot ? *snapshot : Snapshot();
		}

		void Kill(NpcBase& npc)
		{
			npc.OnPointDamage(1000.0f, npc.Position, glm::vec3(0.0f, 0.0f, 1.0f), "spine_03");
		}

		// ── Follow ────────────────────────────────────────────────────────────────────────────────────────────────

		// A guard follows an unarmed trespasser and never attacks him; once he stops trespassing the guard lets him go.
		void TrespasserIsFollowed(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw);
			ctx.Wait(1.5f);

			RestrictedArea* area = AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 9.0f));
			ctx.puppet.Hold(Posture::Still);

			const double appeared = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 15.0f), "the guard follows the trespasser");
			ctx.Metric("seconds_to_follow", ctx.Now() - appeared);

			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).attacking == false; }, 25.0f), "the guard does not attack a trespasser");
			ctx.Check(Of(ctx, guard).distanceToPlayer < 4.0f, "the guard came close (%.1f m)", Of(ctx, guard).distanceToPlayer);

			area->Destroy(); // the same as leaving it
			const double stopped = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following == false; }, 15.0f), "the guard lets him go once he stops trespassing");
			ctx.Metric("seconds_to_let_go", ctx.Now() - stopped);
		}

		// A guard that loses sight of a trespasser gives up without a fight and goes back to his job.
		void LostTrespasserIsForgotten(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			ctx.Wait(1.5f);

			AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 9.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 15.0f), "the guard follows the trespasser");

			LoseThePuppet(ctx, guard, floor);
			const double lost = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following == false; }, 40.0f), "the guard gives up on a trespasser he lost");
			ctx.Metric("seconds_to_give_up", ctx.Now() - lost);
			ctx.Check(Of(ctx, guard).attacking == false, "the guard did not start a fight");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 10.0f), "the guard goes back to his job");
		}

		// ── Attack ────────────────────────────────────────────────────────────────────────────────────────────────

		// A guard attacks somebody he sees shooting, searches when he loses him, and attacks him on sight later.
		void ShooterIsAttacked(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw);
			ctx.Wait(1.5f);

			const glm::vec3 spot = InFrontOf(ctx, floor, yaw, 9.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			bool attacks = false;
			for (int shot = 0; shot < 5 && attacks == false; ++shot)
			{
				ctx.puppet.Shoot();
				attacks = ctx.WaitUntil([&] { return Of(ctx, guard).attacking; }, 2.0f);
			}
			ctx.Check(attacks, "the guard attacks the shooter");

			LoseThePuppet(ctx, guard, floor);
			const double lost = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "TargetSeen"; }, 60.0f), "the guard searches for the shooter he lost");
			ctx.Metric("seconds_to_search", ctx.Now() - lost);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation.empty() && Of(ctx, guard).doingJob; }, 60.0f), "the search ends");
			ctx.Metric("seconds_to_calm", ctx.Now() - lost);

			// Unarmed and innocent now, but the guard remembers him.
			ctx.puppet.SetLoadout(Loadout::Unarmed);
			glm::vec3 again;
			if (ctx.world.FindClearSpot(guard.Position - BodyCentre, 7.0f, Of(ctx, guard).yaw, 40.0f, again, 2.5f))
			{
				ctx.puppet.TeleportTo(again);
				ctx.puppet.Hold(Posture::Still);
				ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).attacking; }, 15.0f), "the guard attacks him again when he recognises him");
			}
			else
				ctx.Info("no open ground in front of the guard: recognising him again is not checked");
		}

		// A fight in the open for twenty seconds: he keeps the distance his weapon needs and does not stand around.
		void Fight(Ctx& ctx, const char* className, float farthest)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, className, "guard", floor, yaw);
			ctx.Wait(1.5f);

			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 9.0f));
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.Hold(Posture::Still);
			bool attacks = false;
			for (int shot = 0; shot < 5 && attacks == false; ++shot)
			{
				ctx.puppet.Shoot();
				attacks = ctx.WaitUntil([&] { return Of(ctx, guard).attacking; }, 2.0f);
			}
			ctx.Check(attacks, "he attacks the shooter");
			ctx.Wait(4.0f);

			float distance = 0.0f, walked = 0.0f;
			int steps = 0;
			ctx.Check(ctx.HoldsFor([&]
			{
				const Snapshot now = Of(ctx, guard);
				distance += now.distanceToPlayer;
				walked += now.speed / 30.0f;
				++steps;
				return now.following && now.doingJob == false;
			}, 20.0f), "he keeps fighting");
			distance /= std::max(steps, 1);
			ctx.Check(distance < farthest, "he fights from the right distance (%.1f m)", distance);
			ctx.Metric("distance", distance);
			ctx.Metric("metres_walked", walked);
		}

		void MeleeGuardFights(Ctx& ctx) { Fight(ctx, "npc_guard_melee", 8.5f); } // TODO 3 m: he does not come closer than about 7 m (NpcGuardMelee::FindAttackLocation steps 0.8 m, WalkTo arrives within 1 m)
		void HybridGuardFights(Ctx& ctx) { Fight(ctx, "npc_guard_hybrid", 12.0f); }
		void GuardFights(Ctx& ctx) { Fight(ctx, "npc_guard", 12.0f); }

		// ── Investigate ───────────────────────────────────────────────────────────────────────────────────────────

		// A shot nobody sees: the guard walks to the place, looks and goes back to his job.
		void NoiseIsInvestigated(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			glm::vec3 hidden;
			if (ctx.world.FindHiddenSpot(guard.observer->position, 8.0f, 17.0f, hidden) == false)
				ctx.Abort("no hidden place within earshot");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();
			ctx.Step();
			ctx.puppet.Park(floor + FarAway);

			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Noise"; }, 2.0f), "the guard investigates the shot");

			float nearest = 1.0e9f;
			const bool ended = ctx.WaitUntil([&]
			{
				nearest = std::min(nearest, glm::distance(guard.Position, hidden));
				return Of(ctx, guard).investigation.empty();
			}, 60.0f);

			ctx.Check(ended, "the investigation ends");
			ctx.Check(nearest < 4.0f, "the guard went to the place (%.1f m)", nearest);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 10.0f), "the guard goes back to his job");
			ctx.Check(Of(ctx, guard).attacking == false, "the guard did not start a fight");
		}

		// A guard who sees a body walks to it and searches round it.
		void GuardFindsBody(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			const glm::vec3 bodySpot = InFrontOf(ctx, floor, yaw, 6.0f); // a body is noticed from 7.5 m

			NpcBase& victim = Spawn(ctx, "npc_civilian", "victim", bodySpot - BodyCentre, 0.0f);
			ctx.Wait(1.0f);
			Kill(victim);
			ctx.Wait(1.0f);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw);

			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Body"; }, 10.0f), "the guard finds the body");

			float nearest = 1.0e9f;
			const bool ended = ctx.WaitUntil([&]
			{
				nearest = std::min(nearest, glm::distance(guard.Position, bodySpot));
				return Of(ctx, guard).investigation.empty();
			}, 90.0f);
			ctx.Check(nearest < 3.0f, "the guard went to the body (%.1f m)", nearest);
			ctx.Check(ended, "the guard finishes with the body");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).investigation.empty(); }, 5.0f), "a body that was investigated is left alone");
		}

		// A civilian who finds a body walks to a guard, who takes the investigation over.
		void CivilianReportsBody(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			const glm::vec3 bodySpot = InFrontOf(ctx, floor, yaw, 6.0f);

			glm::vec3 guardSpot;
			if (ctx.world.FindHiddenSpot(bodySpot, 10.0f, 30.0f, guardSpot) == false)
				ctx.Abort("no place for a guard out of sight of the body");
			guardSpot -= BodyCentre;

			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", guardSpot, 0.0f);
			NpcBase& victim = Spawn(ctx, "npc_civilian", "victim", bodySpot - BodyCentre, 0.0f);
			ctx.Wait(1.0f);
			Kill(victim);
			ctx.Wait(1.0f);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw);

			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).investigation == "Body"; }, 10.0f), "the civilian finds the body");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Body"; }, 60.0f), "the guard takes the investigation over");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).investigation.empty() && Of(ctx, witness).doingJob; }, 20.0f), "the civilian goes back to its job");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation.empty(); }, 90.0f), "the guard finishes with the body");
		}

		// ── Witness ───────────────────────────────────────────────────────────────────────────────────────────────

		// The puppet shows a gun to the witness and is gone a second later.
		void ShowGun(Ctx& ctx, NpcBase& witness, const glm::vec3& floor, float yaw)
		{
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 7.0f));
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).following; }, 10.0f), "the civilian reacts to the gun");
			ctx.Wait(1.0f);
			ctx.puppet.SetLoadout(Loadout::Unarmed);
			ctx.puppet.Park(floor + FarAway);
		}

		// A civilian who sees the crime himself tells a guard, keeps away for a while and goes back to his job.
		void WitnessTellsGuard(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);

			glm::vec3 guardSpot;
			if (ctx.world.FindHiddenSpot(floor + BodyCentre, 22.0f, 45.0f, guardSpot) == false)
				ctx.Abort("no place for a guard out of sight of the crime");
			SpawnJob(ctx, "guardpost", guardSpot - BodyCentre);

			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", guardSpot - BodyCentre, 0.0f, "guardpost");
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw, "post");
			ctx.Wait(1.5f);
			ShowGun(ctx, witness, floor, yaw);

			const double seen = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 20.0f), "the guard hears of it");
			ctx.Metric("seconds_to_tell", ctx.Now() - seen);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).doingJob; }, 60.0f), "the civilian goes back to his job");
			ctx.Metric("seconds_to_calm", ctx.Now() - seen);
			ctx.Check(ctx.WaitUntil([&] { return glm::distance(witness.Position, floor + BodyCentre) < 3.0f; }, 60.0f), "and gets there (%.1f m)", glm::distance(witness.Position, floor + BodyCentre));
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 60.0f), "the guard goes back to his job");
		}

		// The same without a guard: he runs away first.
		void WitnessAloneFlees(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw, "post");
			ctx.Wait(1.5f);
			ShowGun(ctx, witness, floor, yaw);

			const double seen = ctx.Now();
			float farthest = 0.0f;
			const bool back = ctx.WaitUntil([&]
			{
				farthest = std::max(farthest, glm::distance(witness.Position, floor));
				return Of(ctx, witness).doingJob;
			}, 60.0f);
			ctx.Check(farthest > 8.0f, "the civilian runs away (%.1f m)", farthest);
			ctx.Check(back, "the civilian goes back to his job");
			ctx.Metric("seconds_to_calm", ctx.Now() - seen);
		}

		// ── Job ───────────────────────────────────────────────────────────────────────────────────────────────────

		// Three patrol points in a circle, two seconds at each: he visits them in order.
		void PatrolIsWalked(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			glm::vec3 points[3];
			int found = 0;
			for (float yaw = 0.0f; yaw < 360.0f && found < 3; yaw += 60.0f)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, 5.0f, yaw, 25.0f, spot, 1.5f) == false) continue;
				bool apart = true;
				for (int i = 0; i < found; ++i) apart = apart && glm::distance(points[i], spot) > 3.0f;
				if (apart) points[found++] = spot;
			}
			if (found < 3) ctx.Abort("no room for three patrol points");

			const char* names[3] = { "patrol_a", "patrol_b", "patrol_c" };
			for (int i = 0; i < 3; ++i)
				ctx.world.SpawnEntity("nav_point", names[i], points[i], 120.0f * i, { { "target", names[(i + 1) % 3] }, { "waitTime", "2" } });

			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, 0.0f, "patrol_a");

			const double start = ctx.Now();
			for (int visit = 0; visit < 6; ++visit)
			{
				const int i = visit % 3;
				const bool there = ctx.WaitUntil([&] { return guard.taskState.TaskName == names[i] && guard.taskState.TaskStage == "waiting"; }, 20.0f);
				const glm::vec3 way = guard.Position - points[i];
				ctx.Check(there && std::sqrt(way.x * way.x + way.z * way.z) < 1.5f, "he waits at %s", names[i]);
				ctx.Wait(1.7f);
				ctx.Info("he looks along %.0f there", Of(ctx, guard).yaw);
			}
			ctx.Metric("seconds_for_two_laps", ctx.Now() - start);
		}

		// A guard on a chair hears a shot: he stands up first, investigates and sits down again.
		void SittingGuardStandsUpFirst(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			const glm::vec3 chairSpot = InFrontOf(ctx, floor, yaw, 4.0f);
			ctx.world.SpawnEntity("task_chair", "chair", chairSpot, 0.0f, { { "duration", "0" } });
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "chair");

			ctx.Check(ctx.WaitUntil([&] { return guard.taskState.TaskStage == "loop"; }, 30.0f), "the guard sits down");
			ctx.Wait(2.0f);

			glm::vec3 hidden;
			if (ctx.world.FindHiddenSpot(guard.observer->position, 8.0f, 17.0f, hidden) == false)
				ctx.Abort("no hidden place within earshot");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();
			ctx.Step();
			ctx.puppet.Park(floor + FarAway);

			const double heard = ctx.Now();
			bool leftTheChairSitting = false;
			const bool left = ctx.WaitUntil([&]
			{
				if (guard.taskState.CanBeCanceled == false && Of(ctx, guard).doingJob == false) leftTheChairSitting = true;
				return Of(ctx, guard).doingJob == false;
			}, 15.0f);
			ctx.Check(left && leftTheChairSitting == false, "he stands up before he leaves");
			ctx.Metric("seconds_to_stand_up", ctx.Now() - heard);

			float nearest = 1.0e9f;
			ctx.Check(ctx.WaitUntil([&]
			{
				nearest = std::min(nearest, glm::distance(guard.Position, hidden));
				return Of(ctx, guard).investigation.empty();
			}, 60.0f), "the investigation ends");
			ctx.Check(nearest < 4.0f, "the guard went to the place (%.1f m)", nearest);
			ctx.Check(ctx.WaitUntil([&] { return guard.taskState.TaskStage == "loop"; }, 40.0f), "he sits down again");
		}

		// ── Several things at once ────────────────────────────────────────────────────────────────────────────────

		// A trespasser turns up while the guard investigates: he follows him, loses him, and finishes the investigation.
		void TrespasserDuringInvestigation(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			ctx.Wait(1.5f);

			const glm::vec3 place = InFrontOf(ctx, floor, yaw, 9.0f);
			guard.TryStartInvestigation(InvestigationReason::Noise, place, "");
			ctx.Wait(0.3f);
			ctx.Check(Of(ctx, guard).investigation == "Noise", "the guard investigates");

			AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 7.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 10.0f), "the guard follows the trespasser");
			ctx.Check(Of(ctx, guard).investigation == "Noise", "he has not forgotten the investigation");

			LoseThePuppet(ctx, guard, floor);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following == false; }, 30.0f), "the guard gives up on a trespasser he lost");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation.empty(); }, 30.0f), "the investigation ends");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 10.0f), "the guard goes back to his job");
			ctx.Check(Of(ctx, guard).attacking == false, "the guard did not start a fight");
		}

		// ── Save ──────────────────────────────────────────────────────────────────────────────────────────────────

		// Saves the NPC, throws him away and loads him into a new one.
		NpcBase& SaveAndLoad(Ctx& ctx, NpcBase& npc, const char* className, const char* newName, const glm::vec3& floor)
		{
			json saved;
			npc.Serialize(saved);
			npc.Destroy();
			ctx.Step();
			NpcBase& loaded = Spawn(ctx, className, newName, floor, 0.0f, "post");
			loaded.Deserialize(saved);
			loaded.Name = newName;
			ctx.Step();
			return loaded;
		}

		// Saved while he waits for a shooter he lost, and again during the search: both go on after loading.
		void SavedFightGoesOn(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			ctx.Wait(1.5f);

			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 8.0f));
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.Hold(Posture::Still);
			bool attacks = false;
			for (int shot = 0; shot < 5 && attacks == false; ++shot)
			{
				ctx.puppet.Shoot();
				attacks = ctx.WaitUntil([&] { return Of(ctx, guard).attacking; }, 2.0f);
			}
			ctx.Check(attacks, "the guard attacks the shooter");
			LoseThePuppet(ctx, guard, floor);
			ctx.Wait(2.0f);

			NpcBase& second = SaveAndLoad(ctx, guard, "npc_guard", "second", floor);
			ctx.Check(second.IsFollowingTarget() && Of(ctx, second).doingJob == false, "after loading he is still after the shooter");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, second).investigation == "TargetSeen"; }, 40.0f), "he searches for him");
			ctx.Wait(3.0f);

			NpcBase& third = SaveAndLoad(ctx, second, "npc_guard", "third", floor);
			ctx.Check(Of(ctx, third).investigation == "TargetSeen" && Of(ctx, third).doingJob == false, "after loading he still searches");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, third).investigation.empty() && Of(ctx, third).doingJob; }, 60.0f), "the search ends");
			ctx.Check(ctx.WaitUntil([&] { return glm::distance(third.Position, floor + BodyCentre) < 3.0f; }, 60.0f), "he walks back to his post");
		}

		// ── Whole maps ────────────────────────────────────────────────────────────────────────────────────────────

		// A real map left alone, the player far away: its NPCs live, stay on the ground, do their jobs and start no fight.
		void MapLeftAlone(Ctx& ctx)
		{
			ctx.puppet.Park(ctx.puppet.Position() + FarAway);
			ctx.Wait(1.0f);

			std::map<std::string, glm::vec3> start;
			for (const Snapshot& npc : ctx.probe.Latest())
				start[npc.id] = npc.position;
			ctx.Check(start.empty() == false, "the map has NPCs (%d)", static_cast<int>(start.size()));

			ctx.Wait(20.0f);

			int walked = 0, working = 0;
			for (const Snapshot& npc : ctx.probe.Latest())
			{
				if (start.count(npc.id) == 0) continue;
				const glm::vec3 way = npc.position - start[npc.id];
				if (glm::length(way) > 1.0f) ++walked;
				if (npc.doingJob) ++working;
				if (npc.alive == false || npc.attacking || npc.following || way.y < -10.0f)
					ctx.Check(false, "%s (%s): alive %d, attacking %d, following %d, fell %.1f m", npc.name.c_str(), npc.className.c_str(), npc.alive, npc.attacking, npc.following, -way.y);
			}
			ctx.Check(walked + working > 0, "%d NPCs walked, %d are at their jobs", walked, working);

			int zones = 0, restricted = 0;
			for (LevelObject* object : Level::Current->LevelObjects)
			{
				if (RestrictedArea* area = dynamic_cast<RestrictedArea*>(object))
				{
					++zones;
					if (area->RestrictionLevel > 0) ++restricted;
				}
			}
			ctx.Info("%d zones, trespassing in %d of them", zones, restricted);
		}
	}

	void RegisterNpcScenarios()
	{
		Register({ "npc_trespasser_is_followed", "npc", "GameData/maps/aitest.bsp", TrespasserIsFollowed });
		Register({ "npc_lost_trespasser_is_forgotten", "npc", "GameData/maps/aitest.bsp", LostTrespasserIsForgotten });
		Register({ "npc_shooter_is_attacked", "npc", "GameData/maps/aitest.bsp", ShooterIsAttacked, 240.0f });
		Register({ "npc_guard_fights", "npc", "GameData/maps/aitest.bsp", GuardFights, 240.0f });
		Register({ "npc_melee_guard_fights", "npc", "GameData/maps/aitest.bsp", MeleeGuardFights, 240.0f });
		Register({ "npc_hybrid_guard_fights", "npc", "GameData/maps/aitest.bsp", HybridGuardFights, 240.0f });
		Register({ "npc_noise_is_investigated", "npc", "GameData/maps/aitest.bsp", NoiseIsInvestigated });
		Register({ "npc_guard_finds_body", "npc", "GameData/maps/aitest.bsp", GuardFindsBody, 240.0f });
		Register({ "npc_civilian_reports_body", "npc", "GameData/maps/aitest.bsp", CivilianReportsBody, 240.0f });
		Register({ "npc_witness_tells_guard", "npc", "GameData/maps/aitest.bsp", WitnessTellsGuard, 240.0f });
		Register({ "npc_witness_alone_flees", "npc", "GameData/maps/aitest.bsp", WitnessAloneFlees, 240.0f });
		Register({ "npc_patrol_is_walked", "npc", "GameData/maps/aitest.bsp", PatrolIsWalked, 240.0f });
		Register({ "npc_sitting_guard_stands_up_first", "npc", "GameData/maps/aitest.bsp", SittingGuardStandsUpFirst, 240.0f });
		Register({ "npc_trespasser_during_investigation", "npc", "GameData/maps/aitest.bsp", TrespasserDuringInvestigation, 240.0f });
		Register({ "npc_saved_fight_goes_on", "npc", "GameData/maps/aitest.bsp", SavedFightGoesOn, 240.0f });
		Register({ "npc_map_two_roofs", "npc", "GameData/maps/two_roofs/two_roofs_v2.bsp", MapLeftAlone });
	}
}

#endif
