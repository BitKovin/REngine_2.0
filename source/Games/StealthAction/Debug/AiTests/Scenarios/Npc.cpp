// Tier "npc": what the NPCs of NpcBase do, one short scene each. They hold the behaviour still while the code behind it changes.

#include "../AiTest.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/NpcBase.h"
#include "../../../Entities/Npc/Combat/CombatPlaces.h"
#include "../../../Entities/Npc/Combat/NpcCombatCoordinator.h"
#include "../../../Entities/Npc/Investigations/NpcAlert.h"
#include "../../../Entities/Explosion.h"
#include "../../../Entities/Player/RestrictedArea.h"
#include "../../../UI/Player/UiNpcAwareness.h"
#include "../../../Entities/Player/Player.hpp"
#include "../../../Entities/Player/Weapons/Projectiles/Bullet.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <LevelObjectFactory.h>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <RandomHelper.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <chrono>
#include <map>
#include <queue>
#include <set>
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

		NpcBase& Spawn(Ctx& ctx, const char* className, const char* name, const glm::vec3& floor, float yaw, const std::string& job = "",
			std::map<std::string, std::string> keys = {})
		{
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

		// The nearest place around `floor` that suits the scene, not necessarily the start position of the map.
		glm::vec3 FindFloor(Ctx& ctx, const glm::vec3& floor, const std::function<bool(const glm::vec3&)>& suits)
		{
			std::vector<int> cells;
			NavGrid::CellsInRadius(floor, 40.0f, cells, 3.0f);
			std::vector<glm::vec3> floors = { floor };
			for (size_t i = 0; i < cells.size(); i += 5) floors.push_back(NavGrid::GetCell(cells[i]).floor);
			std::stable_sort(floors.begin(), floors.end(), [&](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, floor) < glm::distance(b, floor); });

			const auto found = std::find_if(floors.begin(), floors.end(), suits);
			if (found == floors.end())
			{
				ctx.Step();
				ctx.Abort("the map has no place for this scene");
			}
			return *found;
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
			ctx.WaitUntil([&] { return const_cast<NpcBase&>(npc).KnowsTargetLocation() == false; }, 5.0f);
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

		// A trespasser hides from the guard: 12 seconds later he is hunted, and after the hunt the guard goes back to his job.
		void HidingTrespasserIsHunted(Ctx& ctx)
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
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Hunting"; }, 40.0f), "the guard hunts a trespasser he lost");
			const double hunts = ctx.Now();
			ctx.Metric("seconds_to_hunt", hunts - lost);
			ctx.Check(hunts - lost > 10.0, "not at once (after %.1f s)", hunts - lost);
			ctx.Check(guard.GetKnownTarget(ctx.puppet.Id()).threat == TargetThreat::Arrest, "to arrest him");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 90.0f), "the guard goes back to his job");
			ctx.Metric("seconds_of_hunt", ctx.Now() - hunts);
			ctx.Check(Of(ctx, guard).attacking == false, "the guard did not start a fight");
		}

		// The guard tells him to leave at once and again every ten seconds.
		void TrespasserIsToldToLeave(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw);
			ctx.Wait(1.5f);
			AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 9.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 15.0f), "the guard follows the trespasser");
			ctx.Check(ctx.WaitUntil([&] { return guard.lastPhrace == "leave_area"; }, 0.5f), "and tells him to leave");

			guard.lastPhrace = "";
			const double told = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return guard.lastPhrace == "leave_area"; }, 12.0f), "he tells him again");
			ctx.Metric("seconds_between", ctx.Now() - told);
			ctx.Check(Of(ctx, guard).attacking == false, "and does not attack him");
		}

		// A civilian asks him to leave. He does, and the guard hears nothing of it.
		void CivilianAsksTrespasserToLeave(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			glm::vec3 guardSpot;
			if (ctx.world.FindHiddenSpot(floor + BodyCentre, 22.0f, 45.0f, guardSpot) == false)
				ctx.Abort("no place for a guard out of sight");
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", guardSpot - BodyCentre, 0.0f);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "post");
			ctx.Wait(1.5f);
			RestrictedArea* area = AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, civilian).yaw, 6.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).investigation == "Trespasser"; }, 10.0f), "the civilian minds the trespasser");
			ctx.Check(civilian.lastPhrace == "leave_area", "and asks him to leave");
			ctx.Check(ctx.HoldsFor([&] { return civilian.report_to_guard == false && Of(ctx, civilian).speed < 0.3f; }, 3.0f), "he waits for him to leave");

			area->Destroy(); // the same as leaving it
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).doingJob; }, 3.0f), "he goes back to his job when the trespasser has left");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).doingJob; }, 5.0f), "no guard comes");
		}

		// He stays, and the civilian tells a guard, who comes and follows him.
		void CivilianReportsTrespasser(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			glm::vec3 guardSpot;
			if (ctx.world.FindHiddenSpot(floor + BodyCentre, 22.0f, 45.0f, guardSpot) == false)
				ctx.Abort("no place for a guard out of sight");
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", guardSpot - BodyCentre, 0.0f);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "post");
			ctx.Wait(1.5f);
			AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, civilian).yaw, 6.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).investigation == "Trespasser"; }, 10.0f), "the civilian minds the trespasser");

			const double asked = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return civilian.report_to_guard; }, 10.0f), "he goes to a guard");
			ctx.Metric("seconds_to_leave", ctx.Now() - asked);

			float fastest = 0.0f;
			ctx.Check(ctx.WaitUntil([&]
			{
				fastest = std::max(fastest, Of(ctx, civilian).speed);
				return Of(ctx, guard).investigation == "Trespasser";
			}, 60.0f), "the guard hears of it");
			ctx.Check(fastest < 3.0f, "the civilian walked (%.1f m/s)", fastest);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).doingJob; }, 5.0f), "the civilian goes back to his job");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 60.0f), "the guard finds the trespasser and follows him");
			ctx.Check(Of(ctx, guard).attacking == false && Of(ctx, guard).investigation.empty(), "without attacking him");
		}

		// The map key noticeTrespass 0: it is nothing to him.
		void TrespassIsNothingToCivilian(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "post", { { "noticeTrespass", "0" } });
			ctx.Wait(1.5f);
			AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, civilian).yaw, 6.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).perceives; }, 2.0f), "the civilian sees him");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, civilian).doingJob && Of(ctx, civilian).detection == 0.0f; }, 6.0f), "and does not mind");
		}

		// A crouched player nearby is looked at, nothing more.
		void CrouchedPlayerIsLookedAt(Ctx& ctx, const char* className)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& npc = Spawn(ctx, className, "npc", floor, yaw, "post");
			ctx.Wait(1.5f);

			const auto placeAt = [&](float distance)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, distance, Of(ctx, npc).yaw + 30.0f, 12.0f, spot, 1.0f) == false)
					ctx.Abort("no open ground %.0f m beside where he looks", distance);
				ctx.puppet.TeleportTo(spot);
			};
			const auto turn = [&] { return std::abs(npc.anim.Get<float>("gazeYaw")); };

			placeAt(6.0f);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.HoldsFor([&] { return turn() < 1.0f; }, 2.0f), "nobody looks at him while he stands");

			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Check(ctx.WaitUntil([&] { return turn() > 12.0f; }, 3.0f), "he turns his head to him when he crouches");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, npc).doingJob && Of(ctx, npc).detection == 0.0f && turn() > 12.0f; }, 6.0f), "and only looks");

			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return turn() < 2.0f; }, 4.0f), "he looks away when he stands up");

			placeAt(12.5f);
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Check(ctx.HoldsFor([&] { return turn() < 2.0f; }, 3.0f), "from farther away it is nothing");
		}

		// An NPC that kept an eye on the player recognises him sooner. Nothing on the HUD shows that he did.
		void WatchedPlayerIsRecognisedSooner(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			ctx.Wait(1.5f);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, guard).yaw, 6.0f));

			const auto secondsToFollow = [&]
			{
				RestrictedArea* area = AddRestrictedArea(floor);
				const double started = ctx.Now();
				ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 5.0f), "the guard follows the trespasser");
				const double seconds = ctx.Now() - started;
				area->Destroy();
				ctx.puppet.Hold(Posture::Still);
				ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob && Of(ctx, guard).detection == 0.0f; }, 10.0f), "and lets him go again");
				return seconds;
			};

			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(1.0f);
			const double unwatched = secondsToFollow();

			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).detection == 0.0f && Of(ctx, guard).doingJob; }, 4.0f), "he watches him and nothing shows it");
			const double watched = secondsToFollow();

			ctx.Metric("seconds_unwatched", unwatched);
			ctx.Metric("seconds_watched", watched);
			ctx.Check(watched < unwatched * 0.5, "he recognises him sooner (%.2f s, else %.2f s)", watched, unwatched);
		}

		// ── Suspicious spot ───────────────────────────────────────────────────────────────────────────────────────

		// The puppet stands in front of the NPC, in a restricted area, until he has noticed it this far.
		void TrespassUntilNoticed(Ctx& ctx, NpcBase& npc, const glm::vec3& floor, float distance, float detection)
		{
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, npc).yaw, distance));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return npc.GetKnownTarget(ctx.puppet.Id()).detection_progress > detection; }, 5.0f), "he notices the player (%.0f%%)", detection * 100.0f);
		}

		// The puppet goes round a corner before it is gone. Returns where the NPC saw it last.
		glm::vec3 SlipAway(Ctx& ctx, NpcBase& npc, const glm::vec3& floor)
		{
			glm::vec3 corner;
			if (ctx.world.FindHiddenSpot(npc.observer->position, 5.0f, 25.0f, corner) == false)
				ctx.Abort("no corner to slip away round");

			ctx.puppet.TeleportTo(corner);
			ctx.WaitUntil([&] { return npc.GetKnownTarget(ctx.puppet.Id()).sees == false; }, 1.0f);
			ctx.puppet.Park(floor + FarAway);

			return npc.GetKnownTarget(ctx.puppet.Id()).lastSeenPosition;
		}

		// The NPC walks to the place, looks around there and goes back to his job.
		void SpotIsChecked(Ctx& ctx, NpcBase& npc, const glm::vec3& spot)
		{
			const double started = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, npc).investigation == "Suspicious"; }, 0.5f), "he wants to know what it was");
			ctx.Check(npc.lastPhrace == "suspicious", "and says so");

			float fastest = 0.0f;
			float nearest = 1000.0f;
			ctx.Check(ctx.WaitUntil([&]
			{
				fastest = std::max(fastest, Of(ctx, npc).speed);
				nearest = std::min(nearest, glm::distance(npc.Position, spot));
				return Of(ctx, npc).doingJob && Of(ctx, npc).investigation.empty();
			}, 30.0f), "he goes back to his job");
			ctx.Metric("seconds_of_check", ctx.Now() - started);
			ctx.Check(nearest < 2.0f, "he was at the place (%.1f m)", nearest);
			ctx.Check(fastest < 3.0f, "he walked (%.1f m/s)", fastest);
		}

		// The player hides before the guard has recognised him: the guard looks where he was.
		void HalfNoticedPlayerIsChecked(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, guard, floor, 9.0f, 0.6f);
			SpotIsChecked(ctx, guard, SlipAway(ctx, guard, floor));
			ctx.Check(guard.GetKnownTarget(ctx.puppet.Id()).threat == TargetThreat::None, "and has nothing against him");
		}

		// He was seen too shortly.
		void BarelyNoticedPlayerIsIgnored(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, guard, floor, 9.0f, 0.3f); // grows a little more until the guard has lost sight of him
			SlipAway(ctx, guard, floor);
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).doingJob; }, 5.0f), "the guard stays at his job");
		}

		// The guard sees that he stopped.
		void PlayerWhoStopsInSightIsNotChecked(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			RestrictedArea* area = AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, guard, floor, 9.0f, 0.6f);
			area->Destroy(); // the same as leaving it
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).doingJob; }, 5.0f), "the guard stays at his job");
		}

		// The guard is on his way and sees him again: he lets it be when he does nothing wrong, else he recognises him.
		void SuspectIsSeenAgain(Ctx& ctx, bool isTrespassing)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			RestrictedArea* area = AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, guard, floor, 9.0f, 0.6f);
			SlipAway(ctx, guard, floor);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Suspicious" && Of(ctx, guard).speed > 1.0f; }, 4.0f), "the guard is on his way");

			if (isTrespassing == false)
				area->Destroy();

			ctx.Wait(0.5f);
			ctx.puppet.TeleportTo(InFrontOf(ctx, guard.Position - BodyCentre, Of(ctx, guard).yaw, 5.0f));

			if (isTrespassing)
			{
				ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 4.0f), "he recognises the trespasser");
				ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation.empty(); }, 0.5f), "and has nothing left to look for");
			}
			else
				ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 2.0f), "he sees that it is nothing and goes back to his job");
		}

		// Somebody crouches near the guard and slips away: the guard comes. The HUD never showed anything.
		void CrouchedPlayerSlipsAway(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			float shown = 0.0f;
			const auto show = [&] { shown = std::max(shown, Of(ctx, guard).detection); return false; };

			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, guard).yaw, 6.0f));
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.WaitUntil(show, 2.5f);
			ctx.Check(Of(ctx, guard).doingJob, "the guard only watches him");
			const glm::vec3 spot = SlipAway(ctx, guard, floor);
			ctx.WaitUntil(show, 0.3f);
			SpotIsChecked(ctx, guard, spot);
			show();
			ctx.Check(shown == 0.0f, "the HUD showed nothing (%.2f)", shown);
		}

		// He is still crouching there when the guard comes, and the guard walks up to him until he stands up.
		void CrouchingPlayerIsApproached(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			const glm::vec3 spot = InFrontOf(ctx, floor, Of(ctx, guard).yaw, 7.0f);
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Wait(2.5f);
			SlipAway(ctx, guard, floor);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Suspicious"; }, 0.5f), "the guard wants to know what it was");
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).distanceToPlayer < 2.6f; }, 10.0f), "he walks up to him");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).investigation == "Suspicious" && Of(ctx, guard).perceives; }, 3.0f), "and watches him");
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 3.0f), "he goes back to his job when he stands up");
		}

		// ── Who goes (NpcAlert) ───────────────────────────────────────────────────────────────────────────────────

		// An NPC with a job of his own, 3 metres from `floor`.
		NpcBase& SpawnNearby(Ctx& ctx, const char* className, const char* name, const glm::vec3& floor, float direction, float yaw)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 3.0f, direction, 40.0f, spot, 1.0f) == false)
				ctx.Abort("no place for %s", name);

			const std::string job = std::string(name) + "_post";
			SpawnJob(ctx, job.c_str(), spot);
			return Spawn(ctx, className, name, spot, yaw, job);
		}

		// Three guards notice the player: one goes, two look.
		void OneGuardGoes(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase* guards[] = {
				&Spawn(ctx, "npc_guard", "first", floor, yaw, "post"),
				&SpawnNearby(ctx, "npc_guard", "second", floor, yaw + 90.0f, yaw),
				&SpawnNearby(ctx, "npc_guard", "third", floor, yaw - 90.0f, yaw) };
			ctx.Wait(1.5f);

			const auto count = [&](const char* investigation)
			{
				return std::count_if(std::begin(guards), std::end(guards), [&](NpcBase* guard) { return Of(ctx, *guard).investigation == investigation; });
			};

			AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, *guards[0], floor, 9.0f, 0.6f);
			SlipAway(ctx, *guards[0], floor);
			ctx.Check(ctx.WaitUntil([&] { return count("Suspicious") == 1 && count("LookAt") == 2; }, 0.5f), "one goes and two look");

			int mostWhoWent = 0;
			ctx.Check(ctx.WaitUntil([&]
			{
				mostWhoWent = std::max(mostWhoWent, (int)count("Suspicious"));
				return std::all_of(std::begin(guards), std::end(guards), [&](NpcBase* guard) { return Of(ctx, *guard).doingJob && Of(ctx, *guard).investigation.empty(); });
			}, 30.0f), "all of them go back to their jobs");
			ctx.Check(mostWhoWent == 1, "never more than one went (%d)", mostWhoWent);
		}

		// Only the civilian noticed the player, but there is a guard who can go.
		void GuardGoesForCivilian(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "post");
			ctx.Wait(1.5f);
			const float away = Of(ctx, civilian).yaw + 180.0f;
			glm::vec3 behind;
			if (ctx.world.FindClearSpot(floor, 3.0f, away, 60.0f, behind, 1.0f) == false)
				ctx.Abort("no place for a guard behind the civilian");
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", behind, away);
			guard.desiredLookVector = MathHelper::GetForwardVector(glm::vec3(0.0f, away, 0.0f)); // he looks the other way
			ctx.Wait(0.5f);

			AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, civilian, floor, 9.0f, 0.6f);
			ctx.Check(guard.GetKnownTarget(ctx.puppet.Id()).detection_progress == 0.0f, "the guard has not noticed him");
			const glm::vec3 spot = SlipAway(ctx, civilian, floor);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).investigation == "LookAt"; }, 0.5f), "the civilian looks there");
			SpotIsChecked(ctx, guard, spot);
			ctx.Check(glm::distance(civilian.Position - BodyCentre, floor) < 1.5f, "the civilian did not go there");
		}

		void CivilianAloneGoes(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, civilian, floor, 9.0f, 0.6f);
			SpotIsChecked(ctx, civilian, SlipAway(ctx, civilian, floor));
		}

		// He finds a trespasser at the suspicious spot and asks him to leave.
		void CivilianFindsSuspect(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			AddRestrictedArea(floor);
			TrespassUntilNoticed(ctx, civilian, floor, 9.0f, 0.6f);
			SlipAway(ctx, civilian, floor);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).investigation == "Suspicious" && Of(ctx, civilian).speed > 1.0f; }, 4.0f), "the civilian is on his way");
			ctx.puppet.TeleportTo(InFrontOf(ctx, civilian.Position - BodyCentre, Of(ctx, civilian).yaw, 5.0f));
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).investigation == "Trespasser"; }, 4.0f), "he recognises the trespasser");
			ctx.Check(civilian.lastPhrace == "leave_area", "and asks him to leave");
		}

		// A civilian is on his way to a noise when a guard hears it too.
		void GuardTakesOver(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "post");
			ctx.Wait(1.5f);

			const glm::vec3 place = InFrontOf(ctx, floor, yaw, 9.0f) + BodyCentre;
			NpcAlert::Send(InvestigationReason::Noise, place, ctx.puppet.Id(), place, 20.0f);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).investigation == "Noise" && Of(ctx, civilian).speed > 1.0f; }, 4.0f), "the civilian goes to the noise");

			NpcBase& guard = SpawnNearby(ctx, "npc_guard", "guard", floor, yaw + 180.0f, yaw);
			ctx.Wait(0.5f);
			NpcAlert::Send(InvestigationReason::Noise, place, ctx.puppet.Id(), place, 20.0f);
			ctx.Step();
			ctx.Check(Of(ctx, guard).investigation == "Noise", "the guard goes when he hears it");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, civilian).investigation != "Noise"; }, 3.0f), "the civilian leaves it to him");
			ctx.Check(Of(ctx, guard).investigation == "Noise" && Of(ctx, civilian).doingJob, "and goes back to his job");
		}

		// Somebody is on his way already, too far away to hear the second noise. Nobody else goes.
		void CheckedPlaceIsOccupied(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& first = Spawn(ctx, "npc_guard", "first", floor, yaw, "post");
			ctx.Wait(1.5f);

			const glm::vec3 place = InFrontOf(ctx, floor, yaw, 9.0f) + BodyCentre;
			NpcAlert::Send(InvestigationReason::Noise, place, ctx.puppet.Id(), place, 20.0f);
			NpcBase& second = SpawnNearby(ctx, "npc_guard", "second", floor, yaw + 180.0f, yaw);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, first).investigation == "Noise" && Of(ctx, first).speed > 1.0f; }, 4.0f), "the first guard goes to the noise");

			NpcAlert::Send(InvestigationReason::Noise, place + glm::vec3(2.0f, 0.0f, 0.0f), ctx.puppet.Id(), second.Position, 1.5f);
			ctx.Step();
			ctx.Check(Of(ctx, second).investigation == "LookAt", "the second guard hears it and only looks");
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, second).investigation != "Noise"; }, 2.0f) && Of(ctx, first).investigation == "Noise", "the first one is still the one who goes");
		}

		// The nearest guard has something more important to do, so the other one goes.
		void BusyGuardIsPassedOver(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& busy = Spawn(ctx, "npc_guard", "busy", floor, yaw, "post");
			NpcBase& other = SpawnNearby(ctx, "npc_guard", "other", floor, yaw + 180.0f, yaw);
			ctx.Wait(1.5f);

			const glm::vec3 place = InFrontOf(ctx, floor, yaw, 9.0f) + BodyCentre;
			busy.TryStartInvestigation(InvestigationReason::Explosion, floor + FarAway, "");
			NpcAlert::Send(InvestigationReason::Noise, place, ctx.puppet.Id(), place, 20.0f);
			ctx.Step();
			ctx.Check(Of(ctx, busy).investigation == "Explosion" && Of(ctx, other).investigation == "Noise", "the other guard goes");
		}

		// A wall makes a noise quieter.
		void WallMakesNoiseQuieter(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);

			glm::vec3 hidden;
			if (ctx.world.FindHiddenSpot(guard.observer->position, 6.0f, 17.0f, hidden) == false)
				ctx.Abort("no place behind a wall");

			const float straight = glm::distance(hidden, guard.observer->position);
			const float muffled = AiPerceptionSystem::MuffledDistance(hidden, guard.observer->position);
			ctx.Check(muffled > straight + 3.0f, "there is a wall (%.1f m, sounds like %.1f m)", straight, muffled);

			NpcAlert::Send(InvestigationReason::Noise, hidden, ctx.puppet.Id(), hidden, straight + 1.0f);
			ctx.Step();
			ctx.Check(Of(ctx, guard).investigation.empty(), "he does not hear it through the wall");
			NpcAlert::Send(InvestigationReason::Noise, hidden, ctx.puppet.Id(), hidden, muffled + 1.0f);
			ctx.Step();
			ctx.Check(Of(ctx, guard).investigation == "Noise", "a louder one he does");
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
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Hunting"; }, 60.0f), "the guard hunts the shooter he lost");
			ctx.Metric("seconds_to_hunt", ctx.Now() - lost);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation.empty() && Of(ctx, guard).doingJob; }, 90.0f), "the hunt ends");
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

		// What an NPC does with his weapons, counted step by step.
		struct WeaponUse
		{
			NpcBase& npc;
			int shots = 0;
			int swings = 0;
			float damage = 0.0f; // what the player lost to anybody

			WeaponUse(NpcBase& npc) : npc(npc) {}

			void Count()
			{
				for (LevelObject* object : Level::Current->LevelObjects)
				{
					Bullet* bullet = dynamic_cast<Bullet*>(object);
					if (bullet && bullet->owner == &npc && counted.insert(bullet->Id).second) ++shots;
				}

				const bool swings_now = npc.IsPlayingActionAnimation();
				if (swings_now && swung == false) ++swings;
				swung = swings_now;

				damage += 100.0f - Player::Instance->Health; // the puppet heals him on every step

				npc.mesh->WasRended = true; // as if he was in view: the pose is worked out too
			}

			void CountFor(Ctx& ctx, float seconds)
			{
				ctx.HoldsFor([&] { Count(); return true; }, seconds);
			}

		private:
			std::set<std::string> counted;
			bool swung = false;
		};

		// Guards behind the player's back shoot past him.
		void LookAt(const NpcBase& npc)
		{
			Player::Instance->cameraRotation.y = World::YawDegrees(npc.Position - Player::Instance->Position);
		}

		// The puppet, with a gun, shoots in front of him until he attacks.
		void StartFight(Ctx& ctx, NpcBase& guard, const glm::vec3& floor, float yaw)
		{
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
			LookAt(guard);
		}

		void PlaceInFrontOf(Ctx& ctx, const NpcBase& npc, float distance)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(npc.Position - BodyCentre, distance, Of(ctx, npc).yaw, 60.0f, spot, 0.5f) == false)
				ctx.Abort("no open ground %.1f m in front of him", distance);
			ctx.puppet.TeleportTo(spot);
			Player::Instance->cameraRotation.y = World::YawDegrees(npc.Position - spot);
		}

		// A melee guard with the player within his reach.
		void MeleeGuardSwings(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard_melee", "guard", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, guard, floor, yaw);
			PlaceInFrontOf(ctx, guard, 1.6f);

			WeaponUse use{ guard };
			use.CountFor(ctx, 20.0f);
			ctx.Check(use.swings > 2, "he swings (%d times)", use.swings);
			ctx.Check(use.damage > 0.0f, "and hits (%.0f damage)", use.damage);
			ctx.Check(use.shots == 0, "he has no gun");
			ctx.Metric("swings", use.swings);
			ctx.Metric("damage", use.damage);
		}

		// A hybrid guard shoots, takes the sword when the player comes close and the gun again when he is gone.
		void HybridGuardChangesWeapon(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard_hybrid", "guard", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, guard, floor, yaw);

			WeaponUse far{ guard };
			far.CountFor(ctx, 8.0f);
			ctx.Check(far.shots > 0 && far.swings == 0, "far away he shoots (%d shots, %d swings)", far.shots, far.swings);

			PlaceInFrontOf(ctx, guard, 1.6f);
			ctx.Wait(0.5f);
			WeaponUse close{ guard };
			close.Count();
			close.shots = 0; // they were in the air already
			close.CountFor(ctx, 15.0f);
			ctx.Check(close.swings > 0 && close.shots <= 1, "close to him he swings (%d swings, %d shots)", close.swings, close.shots);

			PlaceInFrontOf(ctx, guard, 12.0f);
			WeaponUse again{ guard };
			again.CountFor(ctx, 10.0f);
			ctx.Check(again.shots > 0, "far away again he shoots (%d shots)", again.shots);
			ctx.Metric("shots_far", far.shots);
			ctx.Metric("swings_close", close.swings);
			ctx.Metric("shots_again", again.shots);
		}

		// He turns with the player until just before the hit. Whoever steps aside then is not hit.
		void SwingCanBeDodged(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard_melee", "guard", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, guard, floor, yaw);

			int dodged = 0, hits = 0;
			float turned = 0.0f;
			for (int i = 0; i < 5; ++i)
			{
				PlaceInFrontOf(ctx, guard, 1.5f);
				WeaponUse use{ guard };
				if (ctx.WaitUntil([&] { use.Count(); return guard.IsPlayingActionAnimation() && guard.movementLockDelay.Wait() == false; }, 8.0f) == false) break;
				if (ctx.WaitUntil([&] { use.Count(); return guard.movementLockDelay.Wait(); }, 2.0f) == false) break;

				const float committed = guard.mesh->Rotation.y;
				const glm::vec3 side = MathHelper::GetRightVector(guard.mesh->Rotation) * (i % 2 ? 1.4f : -1.4f);
				ctx.puppet.TeleportTo(guard.Position - BodyCentre + side);
				use.damage = 0.0f;
				ctx.WaitUntil([&] { use.Count(); if (guard.movementLockDelay.Wait()) turned = std::max(turned, std::abs(std::remainder(guard.mesh->Rotation.y - committed, 360.0f))); return guard.IsPlayingActionAnimation() == false; }, 3.0f);
				(use.damage > 0.0f ? hits : dodged)++;
			}
			ctx.Metric("turned_after_commit", turned);
			ctx.Check(dodged == 5 && hits == 0, "he misses who steps aside (%d of 5)", dodged);
			ctx.Check(turned < 4.0f, "and does not turn after him in the swing (%.1f degrees)", turned);
		}

		// A blow with a sword stuns him, a bullet does not, and after it he goes on.
		void BlowStuns(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard_melee", "guard", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, guard, floor, yaw);

			Entity bullet, sword;
			bullet.ClassName = "bullet";
			sword.ClassName = "weapon_sword";
			WeaponUse use(guard);

			guard.OnPointDamage(5.0f, guard.Position, glm::vec3(0, 0, 1), "spine_02", Player::Instance, &bullet);
			ctx.Check(guard.isStunned() == false, "a bullet does not stun him");

			PlaceInFrontOf(ctx, guard, 1.6f);
			ctx.WaitUntil([&] { use.Count(); return guard.IsPlayingActionAnimation(); }, 5.0f);
			guard.OnPointDamage(5.0f, guard.Position, glm::vec3(0, 0, 1), "spine_02", Player::Instance, &sword);
			const double stunned = ctx.Now();
			ctx.Check(guard.isStunned(), "a blow does, also in the middle of his swing");
			use.damage = 0.0f;
			ctx.WaitUntil([&] { use.Count(); return guard.isStunned() == false; }, 10.0f);
			ctx.Check(use.damage == 0.0f, "and the swing does not hit any more");
			ctx.Check(ctx.Now() - stunned > 0.5 && ctx.Now() - stunned < 4.0, "for as long as the animation goes on (%.1f s)", ctx.Now() - stunned);
			ctx.Metric("seconds_stunned", ctx.Now() - stunned);

			WeaponUse after(guard);
			after.CountFor(ctx, 10.0f);
			ctx.Check(after.swings > 0, "after that he swings again (%d times)", after.swings);
		}

		// A cornered civilian who stands still and sees the shooter: he has no weapon.
		void CivilianDoesNotShoot(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, civilian, floor, yaw);

			WeaponUse use{ civilian };
			ctx.HoldsFor([&]
			{
				civilian.movementLockDelay.AddDelay(0.5f);
				use.Count();
				return true;
			}, 8.0f);
			ctx.Check(use.shots == 0, "he does not shoot (%d shots)", use.shots);
		}

		// A fight in the open for twenty seconds: he keeps the distance his weapon needs and does not stand around.
		void Fight(Ctx& ctx, const char* className, float farthest)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, className, "guard", floor, yaw);
			ctx.Wait(1.5f);

			StartFight(ctx, guard, floor, yaw);
			ctx.Wait(4.0f);

			WeaponUse use{ guard };

			float distance = 0.0f, walked = 0.0f;
			int steps = 0;
			ctx.Check(ctx.HoldsFor([&]
			{
				const Snapshot now = Of(ctx, guard);
				use.Count();
				distance += now.distanceToPlayer;
				walked += now.speed / 30.0f;
				++steps;
				return now.following && now.doingJob == false;
			}, 20.0f), "he keeps fighting");
			distance /= std::max(steps, 1);
			ctx.Check(distance > 1.0f && distance < farthest, "he fights from the right distance (%.1f m)", distance);
			ctx.Metric("distance", distance);
			ctx.Metric("metres_walked", walked);
			ctx.Metric("shots", use.shots);
			ctx.Metric("damage", use.damage);
		}

		void MeleeGuardFights(Ctx& ctx) { Fight(ctx, "npc_guard_melee", 3.0f); }
		void HybridGuardFights(Ctx& ctx) { Fight(ctx, "npc_guard_hybrid", 12.0f); }
		void GuardFights(Ctx& ctx) { Fight(ctx, "npc_guard", 12.0f); }

		// ── Investigate ───────────────────────────────────────────────────────────────────────────────────────────

		// A shot nobody sees: the guard runs to the place, searches there and goes back to his job.
		void ShotIsInvestigated(Ctx& ctx)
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

			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "WeaponFire"; }, 2.0f), "the guard investigates the shot");

			float nearest = 1.0e9f;
			float fastest = 0.0f;
			const bool ended = ctx.WaitUntil([&]
			{
				nearest = std::min(nearest, glm::distance(guard.Position, hidden));
				fastest = std::max(fastest, Of(ctx, guard).speed);
				return Of(ctx, guard).investigation.empty();
			}, 60.0f);

			ctx.Check(ended, "the investigation ends");
			ctx.Check(nearest < 4.0f, "the guard went to the place (%.1f m)", nearest);
			ctx.Check(fastest > 4.0f, "he ran (%.1f m/s)", fastest);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 10.0f), "the guard goes back to his job");
			ctx.Check(Of(ctx, guard).attacking == false, "the guard did not start a fight");
		}

		// Every guard who hears a shot runs there. A civilian does not, he runs to a guard.
		void ShotBringsAllGuards(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& first = Spawn(ctx, "npc_guard", "first", floor, yaw, "post");
			NpcBase& second = SpawnNearby(ctx, "npc_guard", "second", floor, yaw + 90.0f, yaw);
			NpcBase& civilian = SpawnNearby(ctx, "npc_civilian", "civilian", floor, yaw - 90.0f, yaw);
			ctx.Wait(1.5f);

			glm::vec3 hidden;
			if (ctx.world.FindSpotHiddenFromAll({ first.observer->position, second.observer->position, civilian.observer->position }, floor, 6.0f, 13.0f, hidden) == false)
				ctx.Abort("no hidden place within earshot");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Shoot();
			ctx.Step();
			ctx.puppet.Park(floor + FarAway);

			ctx.Check(Of(ctx, first).investigation == "WeaponFire" && Of(ctx, second).investigation == "WeaponFire", "both guards investigate the shot");
			ctx.Check(Of(ctx, civilian).investigation == "WeaponFire" && civilian.report_to_guard, "the civilian reports it to a guard");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).doingJob; }, 60.0f), "and goes back to his job");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, first).doingJob && Of(ctx, second).doingJob; }, 60.0f), "the guards go back too");
		}

		// Without a job he stands the way he was placed in the map.
		void PlacedAngleIsKept(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			for (float yaw = -150.0f; yaw < 180.0f; yaw += 60.0f)
			{
				NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw);
				ctx.Wait(2.0f);
				const float off = std::remainder(Of(ctx, guard).yaw - yaw, 360.0f);
				ctx.Check(std::abs(off) < 3.0f, "placed at %.0f he looks to %.0f", yaw, Of(ctx, guard).yaw);
				guard.Destroy();
				ctx.Step();
			}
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
			SlipAway(ctx, witness, floor);
		}

		// A guard who does not see the crime at `floor`.
		NpcBase& SpawnHiddenGuard(Ctx& ctx, const glm::vec3& floor)
		{
			glm::vec3 spot;
			if (ctx.world.FindHiddenSpot(floor + BodyCentre, 22.0f, 45.0f, spot) == false)
				ctx.Abort("no place for a guard out of sight of the crime");
			SpawnJob(ctx, "guardpost", spot - BodyCentre);
			return Spawn(ctx, "npc_guard", "guard", spot - BodyCentre, 0.0f, "guardpost");
		}

		// A civilian who sees the crime himself hides, then tells a guard, who hunts him, and goes back to his job.
		void WitnessTellsGuard(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);

			NpcBase& guard = SpawnHiddenGuard(ctx, floor);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw, "post");
			ctx.Wait(1.5f);
			ShowGun(ctx, witness, floor, yaw);
			ctx.Check(witness.IsWitnessAgainst(ctx.puppet.Id()), "the HUD marks him while he runs");

			const double seen = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return witness.GetTellingProgress() > 0.0f; }, 50.0f), "he comes to the guard");
			const double begins = ctx.Now();
			ctx.Check(witness.IsWitnessAgainst(ctx.puppet.Id()), "and is still marked");
			ctx.Step();
			ctx.Check(Of(ctx, guard).investigation == "LookAt", "the guard listens");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Hunting"; }, 5.0f), "then he hunts him");
			ctx.Check(std::abs(ctx.Now() - begins - 2.0) < 0.3, "after two seconds (%.1f)", ctx.Now() - begins);
			ctx.Check(guard.GetKnownTarget(ctx.puppet.Id()).threat != TargetThreat::None, "he knows who it was");
			ctx.Check(glm::distance(guard.GetKnownTarget(ctx.puppet.Id()).lastSeenPosition, witness.GetKnownTarget(ctx.puppet.Id()).lastSeenPosition) < 0.1f, "and where he was seen");
			ctx.Step();
			ctx.Check(witness.IsWitnessAgainst(ctx.puppet.Id()) == false, "the witness is not marked any more");
			ctx.Metric("seconds_to_tell", ctx.Now() - seen);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).doingJob; }, 30.0f), "the civilian goes back to his job");
			ctx.Metric("seconds_to_calm", ctx.Now() - seen);
			ctx.Check(ctx.WaitUntil([&] { return glm::distance(witness.Position, floor + BodyCentre) < 3.0f; }, 60.0f), "and gets there (%.1f m)", glm::distance(witness.Position, floor + BodyCentre));
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 90.0f), "the guard goes back to his job");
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

		// The player gets him in the middle of the sentence.
		void WitnessIsSilenced(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = SpawnHiddenGuard(ctx, floor);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw);
			ctx.Wait(1.5f);
			ShowGun(ctx, witness, floor, yaw);
			ctx.Check(ctx.WaitUntil([&] { return witness.GetTellingProgress() > 0.7f; }, 50.0f), "he has almost told it");
			Kill(witness);
			ctx.Check(ctx.HoldsFor([&] { return guard.GetKnownTarget(ctx.puppet.Id()).threat == TargetThreat::None && Of(ctx, guard).investigation != "Hunting"; }, 5.0f), "the guard knows nothing");
			ctx.Check(witness.IsWitnessAgainst(ctx.puppet.Id()) == false || witness.ShowsAwareness() == false, "the marker is gone");
		}

		// He has heard a shot and seen nobody: he tells a guard where it was, but there is nobody he could describe.
		void HeardShotIsNoWitness(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = SpawnHiddenGuard(ctx, floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw);
			ctx.Wait(1.5f);
			civilian.TryStartInvestigation(InvestigationReason::WeaponFire, InFrontOf(ctx, floor, yaw, 8.0f) + BodyCentre, ctx.puppet.Id());
			bool wasMarked = false;
			ctx.Check(ctx.WaitUntil([&] { wasMarked |= civilian.IsWitnessAgainst(ctx.puppet.Id()); return Of(ctx, guard).investigation == "WeaponFire"; }, 60.0f), "the guard hears of the shot");
			ctx.Check(wasMarked == false, "the HUD did not mark him");
			ctx.Check(guard.GetKnownTarget(ctx.puppet.Id()).threat == TargetThreat::None, "the guard does not know who it was");
		}

		// The guard stands next to him with his back to the player. He does not know it at once, and the civilian goes on running afterwards.
		void WitnessTellsGuardNextToHim(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = SpawnNearby(ctx, "npc_guard", "guard", floor, yaw + 180.0f, yaw + 180.0f);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw);
			ctx.Wait(1.5f);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 7.0f));
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).following; }, 10.0f), "the civilian recognises him");
			ctx.Wait(0.3f);
			ctx.Check(guard.GetKnownTarget(ctx.puppet.Id()).threat == TargetThreat::None, "the guard does not know it at once");
			ctx.puppet.SetLoadout(Loadout::Unarmed);
			SlipAway(ctx, witness, floor);
			ctx.Check(ctx.WaitUntil([&] { return guard.GetKnownTarget(ctx.puppet.Id()).threat != TargetThreat::None; }, 60.0f), "then he is told");
			ctx.Metric("seconds_to_tell_next_to_him", ctx.Now());
		}

		// The guards have seen him later than the witness: he has nothing to tell and does not send them on another hunt.
		void OldNewsIsNotTold(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = SpawnHiddenGuard(ctx, floor);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw, "post");
			ctx.Wait(1.5f);
			ShowGun(ctx, witness, floor, yaw);
			ctx.Wait(3.0f);
			ctx.Check(witness.IsWitnessAgainst(ctx.puppet.Id()), "he is a witness");

			TargetInfo& known = guard.GetKnownTarget(ctx.puppet.Id()); // the guard remembers a fight with him that is over
			known.threat = TargetThreat::Attack;
			known.lastSeenTime = (float)ctx.Now();
			ctx.Wait(0.2f);
			ctx.Check(witness.IsWitnessAgainst(ctx.puppet.Id()) == false, "he is not marked any more");
			float nearest = 1000.0f;
			ctx.Check(ctx.WaitUntil([&] { nearest = std::min(nearest, glm::distance(witness.Position, guard.Position)); return Of(ctx, witness).doingJob; }, 60.0f), "he goes back to his job");
			ctx.Check(Of(ctx, guard).doingJob, "the guard stays at his job");
		}

		// Two saw it. The one who is faster tells it, the other one has nothing to tell any more.
		void SecondWitnessGivesUp(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = SpawnHiddenGuard(ctx, floor);
			NpcBase& first = Spawn(ctx, "npc_civilian", "first", floor, yaw, "post");
			NpcBase& second = SpawnNearby(ctx, "npc_civilian", "second", floor, yaw + 90.0f, yaw);
			ctx.Wait(1.5f);
			ShowGun(ctx, first, floor, yaw);
			ctx.Check(ctx.WaitUntil([&] { return first.IsWitnessAgainst(ctx.puppet.Id()) && second.IsWitnessAgainst(ctx.puppet.Id()); }, 2.0f), "both are marked");
			ctx.Check(ctx.WaitUntil([&] { return guard.IsHunting(ctx.puppet.Id()); }, 60.0f), "the guard hears of it");
			ctx.Wait(0.2f);
			ctx.Check(first.IsWitnessAgainst(ctx.puppet.Id()) == false && second.IsWitnessAgainst(ctx.puppet.Id()) == false, "nobody is marked any more");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, first).doingJob && Of(ctx, second).doingJob; }, 60.0f), "both go back to their jobs");
		}

		// Saved on the way to the guard: after loading he still tells it.
		void SavedWitnessTellsGuard(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = SpawnHiddenGuard(ctx, floor);
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw, "post");
			ctx.Wait(1.5f);
			ShowGun(ctx, witness, floor, yaw);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, witness).investigation == "Hunting"; }, 40.0f), "he is on his way to the guard");
			ctx.Wait(0.5f);
			NpcBase& loaded = SaveAndLoad(ctx, witness, "npc_civilian", "loaded", floor);
			ctx.Check(ctx.WaitUntil([&] { return loaded.IsWitnessAgainst(ctx.puppet.Id()); }, 1.0f), "he is still marked after loading");
			ctx.Check(ctx.WaitUntil([&] { return guard.IsHunting(ctx.puppet.Id()); }, 40.0f), "and tells the guard");
		}

		// ── Panic ─────────────────────────────────────────────────────────────────────────────────────────────────

		// What a civilian does while he panics, watched step by step.
		struct Flight
		{
			NpcBase& npc;
			glm::vec3 danger; // on the height of a body
			float nearest = 1000.0f; // to the danger
			float farthest = 0.0f;
			float seenTime = 0.0f; // so long he could be seen from there
			float fastest = 0.0f;

			Flight(NpcBase& npc, const glm::vec3& danger) : npc(npc), danger(danger) {}

			float Distance() const { return glm::length(MathHelper::XZ(npc.Position - danger)); }
			bool IsHidden(Ctx& ctx) const { return ctx.world.HasLineOfSight(danger, npc.Position + glm::vec3(0.0f, 0.2f, 0.0f)) == false; }

			void Watch(Ctx& ctx)
			{
				nearest = std::min(nearest, Distance());
				farthest = std::max(farthest, Distance());
				fastest = std::max(fastest, Of(ctx, npc).speed);
				if (IsHidden(ctx) == false) seenTime += StepSeconds;
			}

			void WatchFor(Ctx& ctx, float seconds) { ctx.WaitUntil([&] { Watch(ctx); return false; }, seconds); }
		};

		// A shot in the open: he screams, runs away, hides out of its sight and calms down after 20 seconds.
		void ShotPanicsCivilian(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw + 180.0f, "post"); // he only hears it
			ctx.Wait(1.5f);

			const glm::vec3 spot = InFrontOf(ctx, floor, yaw, 9.0f) + BodyCentre;
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Shoot();
			const double shot = ctx.Now();
			ctx.Step();
			ctx.puppet.Park(floor + FarAway);

			ctx.Check(civilian.panic->IsScared() && civilian.panic->IsActive() == false, "he needs a moment to react");
			ctx.Check(ctx.WaitUntil([&] { return civilian.panic->IsActive(); }, 1.5f), "then he panics");
			ctx.Metric("seconds_to_react", ctx.Now() - shot);
			ctx.Check(civilian.lastPhrace == "scream", "and screams");

			Flight flight(civilian, spot);
			flight.WatchFor(ctx, 14.0f);
			ctx.Metric("seconds_in_sight", flight.seenTime);
			ctx.Metric("metres_away", flight.Distance());
			ctx.Check(flight.fastest > 4.0f, "he runs (%.1f m/s)", flight.fastest);
			ctx.Check(flight.nearest > 7.0f, "not towards the shot (%.1f m)", flight.nearest);
			ctx.Check(flight.Distance() > 15.0f && flight.IsHidden(ctx), "he hides (%.1f m away)", flight.Distance());
			ctx.Check(Of(ctx, civilian).speed < 0.3f, "and stays there");

			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).doingJob; }, 20.0f), "he calms down");
			ctx.Check(ctx.Now() - shot > 19.0, "after 20 seconds (%.1f)", ctx.Now() - shot);
		}

		// Somebody is killed silently. The one who finds the body screams: a guard comes, and another civilian panics but does not scream.
		void ScreamIsHeard(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& victim = Spawn(ctx, "npc_civilian", "victim", InFrontOf(ctx, floor, yaw, 6.0f), yaw); // a body is noticed from 7.5 m
			ctx.Wait(1.0f);
			Kill(victim);
			ctx.Wait(1.0f);
			// These two look the other way.
			NpcBase& guard = SpawnNearby(ctx, "npc_guard", "guard", floor, yaw + 120.0f, yaw + 180.0f);
			NpcBase& other = SpawnNearby(ctx, "npc_civilian", "other", floor, yaw - 120.0f, yaw + 180.0f);
			ctx.Wait(1.0f);
			ctx.Check(Of(ctx, guard).investigation.empty() && other.panic->IsScared() == false, "nobody has seen the body");
			NpcBase& witness = Spawn(ctx, "npc_civilian", "witness", floor, yaw);

			ctx.Check(ctx.WaitUntil([&] { return witness.panic->IsActive(); }, 10.0f), "the civilian panics when he sees the body");
			ctx.Check(witness.lastPhrace == "scream", "and screams");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Scream"; }, 0.5f), "the guard hears it");
			ctx.Check(ctx.WaitUntil([&] { return other.panic->IsActive(); }, 1.5f), "the other civilian panics too");
			ctx.Check(other.lastPhrace != "scream", "but does not scream");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "Body"; }, 20.0f), "the guard finds the body");
			ctx.Check(ctx.WaitUntil([&] { return witness.panic->IsScared() == false && other.panic->IsScared() == false; }, 40.0f), "they calm down");
		}

		// He has heard nothing, but he sees somebody who panics. They must not scare each other for ever.
		void PanicIsCaughtBySight(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& first = Spawn(ctx, "npc_civilian", "first", InFrontOf(ctx, floor, yaw, 6.0f), yaw);
			NpcBase& second = Spawn(ctx, "npc_civilian", "second", floor, yaw);
			ctx.Wait(1.0f);

			first.panic->Scare(Danger{ "somebody", first.Position + MathHelper::GetForwardVector(glm::vec3(0.0f, yaw, 0.0f)) * 6.0f }, true); // told, so he does not scream
			const double started = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return second.panic->IsActive(); }, 4.0f), "the second one panics too");
			ctx.Check(second.panic->GetDanger().id == "somebody", "he runs from the same danger");
			ctx.Check(ctx.WaitUntil([&] { return first.panic->IsScared() == false && second.panic->IsScared() == false; }, 40.0f), "both calm down");
			ctx.Metric("seconds_of_panic", ctx.Now() - started);
			ctx.Check(ctx.HoldsFor([&] { return first.panic->IsScared() == false && second.panic->IsScared() == false; }, 10.0f), "and stay calm");
		}

		// Many of them run from one shooter: away from him, not over each other, and further with every shot.
		void CrowdPanics(Ctx& ctx, int size)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			std::vector<Flight> crowd;
			for (int i = 0; i < 400 && (int)crowd.size() < size; ++i)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, 4.0f + (i % 9) * 1.5f, i * 47.0f, 20.0f, spot, 1.0f) == false) continue;
				if (std::any_of(crowd.begin(), crowd.end(), [&](const Flight& other) { return glm::distance(other.npc.Position - BodyCentre, spot) < 1.2f; })) continue;
				crowd.push_back(Flight(Spawn(ctx, "npc_civilian", ("civilian" + std::to_string(i)).c_str(), spot, i * 40.0f), floor + BodyCentre));
			}
			ctx.Metric("civilians", (double)crowd.size());
			ctx.Wait(1.0f);

			ctx.puppet.TeleportTo(floor + BodyCentre);
			ctx.puppet.Hold(Posture::Still); // he stays there
			ctx.puppet.Shoot();
			const double shot = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return std::all_of(crowd.begin(), crowd.end(), [](const Flight& one) { return one.npc.panic->IsActive(); }); }, 3.0f), "all of them panic");

			const auto& crowds = NpcCombatCoordinator::Get()->GetCrowds();
			ctx.Check(crowds.size() == 1 && crowds[0].GetSize() == (int)crowd.size(), "they are one crowd");
			ctx.Check(ctx.WaitUntil([&] { return crowds.size() == 1 && crowds[0].GetMap().IsReady(); }, 3.0f), "with one map");
			ctx.Metric("seconds_until_map", ctx.Now() - shot);

			float together = 0.0f;
			double worstStep = 0.0;
			ctx.WaitUntil([&]
			{
				for (size_t a = 0; a < crowd.size(); ++a)
				{
					crowd[a].Watch(ctx);
					for (size_t b = a + 1; b < crowd.size(); ++b)
						if (glm::distance(crowd[a].npc.Position, crowd[b].npc.Position) < 0.45f) together += StepSeconds;
				}
				PanicCrowd copy = crowds[0];
				const auto start = std::chrono::steady_clock::now();
				copy.Update();
				worstStep = std::max(worstStep, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
				return false;
			}, 14.0f);

			int away = 0, hidden = 0, crossed = 0;
			for (const Flight& one : crowd)
			{
				away += one.Distance() > 15.0f;
				hidden += one.IsHidden(ctx);
				crossed += one.nearest < 2.5f;
			}
			ctx.Metric("milliseconds_worst_frame", worstStep);
			ctx.Metric("hidden", hidden);
			ctx.Metric("seconds_together", together);
			ctx.Check(away >= (int)crowd.size() * 9 / 10, "they get away (%d of %d)", away, (int)crowd.size());
			ctx.Check(hidden >= (int)crowd.size() * 8 / 10, "and hide (%d of %d)", hidden, (int)crowd.size());
			ctx.Check(crossed == 0, "nobody runs past him (%d)", crossed);
			ctx.Check(together < 1.0f * crowd.size(), "they don't stand in each other (%.1f s)", together);

			const float before = crowds[0].GetSafeDistance();
			for (Flight& one : crowd)
				one.npc.TryStartInvestigation(InvestigationReason::WeaponFire, floor + BodyCentre, ctx.puppet.Id());
			ctx.Wait(0.3f);
			ctx.Check(crowds.size() == 1 && crowds[0].GetSafeDistance() > before, "another shot drives them further (%.0f m, was %.0f m)", crowds.empty() ? 0.0f : crowds[0].GetSafeDistance(), before);
		}

		// The only guard is on the other side of the shooter: he does not run past him, he waits until it is safe.
		void PanickedCivilianDoesNotPassDanger(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			const glm::vec3 danger = InFrontOf(ctx, floor, yaw, 6.0f);
			glm::vec3 guardSpot;
			if (ctx.world.FindClearSpot(danger, 8.0f, World::YawDegrees(danger - floor), 60.0f, guardSpot, 3.0f) == false)
				ctx.Abort("no place for a guard behind the danger");
			Spawn(ctx, "npc_guard", "guard", guardSpot, 0.0f);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw);
			ctx.Wait(1.0f);

			civilian.TryStartInvestigation(InvestigationReason::WeaponFire, danger + BodyCentre, "somebody");
			Flight flight(civilian, danger + BodyCentre);
			flight.WatchFor(ctx, 10.0f);
			ctx.Check(flight.nearest > 4.5f, "he does not run past the danger (%.1f m)", flight.nearest);
			ctx.Check(flight.Distance() > 12.0f, "he runs away from it (%.1f m)", flight.Distance());
			ctx.Check(civilian.HasNewsForGuard(), "he has not forgotten what he has to tell");
			ctx.Check(ctx.WaitUntil([&] { return civilian.HasNewsForGuard() == false; }, 60.0f), "later he tells the guard");
		}

		// A guard comes to where he hides.
		void HidingCivilianTellsGuard(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, OpenYaw(ctx, floor));
			ctx.Wait(1.0f);
			const glm::vec3 danger = InFrontOf(ctx, floor, Of(ctx, civilian).yaw, 7.0f) + BodyCentre;
			civilian.TryStartInvestigation(InvestigationReason::WeaponFire, danger, "somebody");
			ctx.Wait(8.0f);
			ctx.Check(civilian.panic->IsActive() && civilian.HasNewsForGuard(), "he hides and has something to tell");

			glm::vec3 spot;
			bool found = false;
			for (float distance = 3.0f; distance < 9.0f && found == false; distance += 1.0f)
				found = ctx.world.FindClearSpot(civilian.Position - BodyCentre, distance, 0.0f, 180.0f, spot, 1.0f);
			if (found == false) ctx.Abort("no place for a guard near him");
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", spot, 0.0f);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "WeaponFire"; }, 5.0f), "he tells it to the guard who comes");
			ctx.Check(civilian.panic->IsActive(), "and is still scared");
		}

		// The player aims at him: he does not wait until he knows what that is about.
		void AimingAtCivilianPanicsHim(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, OpenYaw(ctx, floor));
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.Wait(1.5f);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, Of(ctx, civilian).yaw, 6.0f));
			ctx.puppet.Hold(Posture::Still);
			Player::Instance->cameraRotation.y = World::YawDegrees(civilian.Position - ctx.puppet.Position());
			const double aimed = ctx.Now();
			ctx.Check(ctx.WaitUntil([&] { return civilian.panic->IsScared(); }, 3.0f), "he is scared");
			ctx.Metric("seconds_to_scare", ctx.Now() - aimed);
			ctx.Metric("detection", civilian.GetKnownTarget(ctx.puppet.Id()).detection_progress);
			ctx.Check(civilian.GetKnownTarget(ctx.puppet.Id()).detection_progress < 1.0f, "before he has recognised him");
		}

		// Everybody hears an explosion: guards look, civilians run.
		void ExplosionIsHeard(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = SpawnNearby(ctx, "npc_guard", "guard", floor, yaw + 90.0f, yaw);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw);
			ctx.Wait(1.0f);

			Explosion* explosion = new Explosion();
			explosion->Position = InFrontOf(ctx, floor, yaw, 12.0f) + BodyCentre;
			explosion->Radius = 1.0f;
			explosion->LoadAssetsIfNeeded();
			Level::Current->AddEntity(explosion);
			explosion->Start();
			ctx.Step();
			ctx.Check(Of(ctx, guard).investigation == "Explosion", "the guard investigates it");
			ctx.Check(civilian.panic->IsScared(), "the civilian is scared");
		}

		// Saved while he panics: after loading he goes on.
		void SavedPanicGoesOn(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			SpawnJob(ctx, "post", floor);
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, OpenYaw(ctx, floor), "post");
			ctx.Wait(1.5f);
			const glm::vec3 danger = InFrontOf(ctx, floor, Of(ctx, civilian).yaw, 7.0f) + BodyCentre;
			civilian.TryStartInvestigation(InvestigationReason::WeaponFire, danger, "somebody");
			ctx.Wait(6.0f);
			ctx.Check(civilian.panic->IsActive(), "he panics");

			NpcBase& loaded = SaveAndLoad(ctx, civilian, "npc_civilian", "loaded", floor);
			ctx.Check(loaded.panic->IsActive() && loaded.panic->GetDanger().id == "somebody", "he still panics after loading");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, loaded).doingJob; }, 25.0f), "and calms down");
		}

		// Loaded while he sits on a chair, he still sits on it.
		void SavedSittingStays(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			ctx.world.SpawnEntity("task_chair", "chair", InFrontOf(ctx, floor, yaw, 4.0f), 0.0f, { { "duration", "0" } });
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "chair");
			ctx.Check(ctx.WaitUntil([&] { return civilian.taskState.TaskStage == "loop"; }, 30.0f), "he sits down");
			ctx.Wait(2.0f);

			const auto hips = [&](NpcBase& npc)
			{
				npc.mesh->WasRended = true; // as if he was in view: the pose is worked out
				ctx.Step();
				return npc.mesh->GetBoneMatrixWorld("pelvis")[3].y - npc.mesh->Position.y;
			};
			const float before = hips(civilian);
			const float time = civilian.anim.PlayingIn("Task").Time();

			NpcBase& loaded = SaveAndLoad(ctx, civilian, "npc_civilian", "loaded", floor);
			const float after = hips(loaded);
			ctx.Check(loaded.anim.IsPlaying("sitting_idle") && std::abs(loaded.anim.PlayingIn("Task").Time() - time) < 0.1f, "his animation goes on where it was (%.2f s, %.2f s before)", loaded.anim.PlayingIn("Task").Time(), time);
			ctx.Check(before < 0.8f && std::abs(after - before) < 0.03f, "he sits as before, at once (hips %.2f m up, %.2f m before)", after, before);
		}

		// He sits and hears somebody scream: he stands up before he runs. Later he sits down again.
		void SittingCivilianPanics(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			ctx.world.SpawnEntity("task_chair", "chair", InFrontOf(ctx, floor, yaw, 4.0f), 0.0f, { { "duration", "0" } });
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", floor, yaw, "chair");
			ctx.Check(ctx.WaitUntil([&] { return civilian.taskState.TaskStage == "loop"; }, 30.0f), "he sits down");
			ctx.Wait(2.0f);

			civilian.TryStartInvestigation(InvestigationReason::Scream, floor + BodyCentre, "somebody");
			ctx.Check(ctx.WaitUntil([&] { return civilian.panic->IsActive(); }, 1.5f), "he panics");
			ctx.Check(ctx.WaitUntil([&] { return civilian.taskState.CanBeCanceled; }, 10.0f), "he stands up");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, civilian).speed > 4.0f; }, 3.0f), "and runs");
			ctx.Check(ctx.WaitUntil([&] { return civilian.taskState.TaskStage == "loop"; }, 60.0f), "later he sits down again");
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

		// A trespasser turns up while the guard investigates: he follows him until he leaves, and finishes the investigation.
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

			RestrictedArea* area = AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 7.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 10.0f), "the guard follows the trespasser");
			ctx.Check(Of(ctx, guard).investigation == "Noise", "he has not forgotten the investigation");

			area->Destroy(); // the same as leaving it
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following == false; }, 10.0f), "the guard lets him go");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation.empty(); }, 30.0f), "the investigation ends");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 10.0f), "the guard goes back to his job");
			ctx.Check(Of(ctx, guard).attacking == false, "the guard did not start a fight");
		}

		// Moves an NPC the way loading a save does.
		void MoveNpc(NpcBase& npc, const glm::vec3& position)
		{
			json saved;
			npc.Serialize(saved);
			npc.Position = position;
			json moved;
			npc.Serialize(moved);
			saved["Position"] = moved["Position"];
			npc.Deserialize(saved);
		}

		// The guard once fought a bandit who got away. A trespasser in front of him is still his business.
		void RememberedBanditIsNoExcuse(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			NpcBase& bandit = Spawn(ctx, "npc_bandit", "bandit", InFrontOf(ctx, floor, yaw, 5.0f) - BodyCentre, yaw);
			guard.Health = bandit.Health = 100000.0f;
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).attacking; }, 10.0f), "the guard fights the bandit");

			const auto banditIsGone = [&] { MoveNpc(bandit, floor + FarAway); };
			banditIsGone();
			ctx.Wait(1.5f);
			ctx.Check(ctx.WaitUntil([&] { banditIsGone(); return Of(ctx, guard).doingJob && Of(ctx, guard).speed < 0.1f && glm::distance(guard.Position, floor + BodyCentre) < 3.0f; }, 120.0f), "he goes back to his post");
			ctx.Wait(1.0f);

			AddRestrictedArea(floor);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(guard.Position - BodyCentre, 5.0f, Of(ctx, guard).yaw, 40.0f, spot, 2.5f) == false)
				ctx.Abort("no open ground in front of the guard");
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { banditIsGone(); return Of(ctx, guard).following; }, 10.0f), "the guard follows the trespasser");
			ctx.Check(Of(ctx, guard).attacking == false, "and does not attack him");
		}

		// The target is removed from the level in the middle of the fight.
		void TargetDisappears(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			NpcBase& bandit = Spawn(ctx, "npc_bandit", "bandit", InFrontOf(ctx, floor, yaw, 5.0f) - BodyCentre, yaw);
			guard.Health = bandit.Health = 100000.0f;
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).attacking; }, 10.0f), "the guard fights the bandit");
			bandit.Destroy();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).doingJob; }, 10.0f), "the guard goes back to his job");
		}

		// A guard sees a colleague go down: he goes there.
		void StunnedColleagueGetsHelp(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			SpawnJob(ctx, "post", floor);
			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw, "post");
			ctx.Wait(1.5f); // he turns to where he looks at his post
			const float look = Of(ctx, guard).yaw;
			NpcBase& colleague = Spawn(ctx, "npc_guard", "colleague", InFrontOf(ctx, floor, look, 6.0f) - BodyCentre, look);
			ctx.Wait(3.0f); // far from the camera hitboxes follow the body only every 2 s, and the ragdoll starts from them
			colleague.StartStunnedRagdoll();
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).investigation == "NpcInTrouble"; }, 3.0f), "the guard sees that he needs help");

			float nearest = 1.0e9f;
			ctx.Check(ctx.WaitUntil([&]
			{
				nearest = std::min(nearest, glm::distance(guard.Position, colleague.Position));
				return Of(ctx, guard).doingJob;
			}, 20.0f), "the guard goes back to his job");
			ctx.Check(nearest < 3.0f, "he went to him (%.1f m)", nearest);
		}

		// One guard follows a trespasser and loses him behind a corner. Another one sees him there, outside the zone: the first hears of it.
		void TrespassNewsIsShared(Ctx& ctx)
		{
			// A corner the first guard cannot see, and a place from where both the corner and the first guard can be seen.
			glm::vec3 corner, lookout;
			const glm::vec3 floor = FindFloor(ctx, CleanRoom(ctx), [&](const glm::vec3& floor)
			{
				glm::vec3 open;
				if (ctx.world.FindClearSpot(floor, 9.0f, 0.0f, 180.0f, open, 2.0f) == false) return false;
				for (float distance = 4.0f; distance < 14.0f; distance += 2.0f)
				{
					if (ctx.world.FindHiddenSpot(floor + BodyCentre, distance, distance + 6.0f, corner) == false) continue;
					for (float side = 0.0f; side < 360.0f; side += 20.0f)
						for (float away = 3.0f; away < 8.0f; away += 1.5f)
							if (ctx.world.FindClearSpot(corner, away, side, 10.0f, lookout, 1.0f)
								&& glm::distance(lookout, floor) < 6.0f && glm::distance(lookout, floor) > 3.0f && ctx.world.HasLineOfSight(lookout, floor)) return true;
				}
				return false;
			});
			const float yaw = OpenYaw(ctx, floor);

			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", floor, yaw);
			ctx.Wait(1.0f);
			RestrictedArea* area = AddRestrictedArea(floor);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, yaw, 5.0f));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, guard).following; }, 10.0f), "the first guard follows the trespasser");

			area->Destroy();
			ctx.puppet.TeleportTo(corner);
			Spawn(ctx, "npc_guard", "second", lookout, World::YawDegrees(corner - lookout));

			const double left = ctx.Now();
			bool sawHimself = false;
			ctx.Check(ctx.WaitUntil([&]
			{
				sawHimself = sawHimself || (ctx.Now() - left > 0.2 && Of(ctx, guard).perceives);
				return Of(ctx, guard).following == false;
			}, 10.0f), "the first guard lets him go");
			ctx.Check(sawHimself == false, "because he was told, not because he saw it");
			ctx.Metric("seconds_to_hear", ctx.Now() - left);
			ctx.Check(ctx.HoldsFor([&] { return Of(ctx, guard).investigation.empty(); }, 2.0f), "and he does not go to look for him");
		}

		// ── Calling guards ────────────────────────────────────────────────────────────────────────────────────────

		// A guard who fights with the player, and another one who looks the other way and knows nothing. Nobody else makes a noise:
		// the player has no weapon and the shots of guards are nothing to other guards.
		struct Call
		{
			glm::vec3 floor;
			NpcBase* caller = nullptr;
			NpcBase* listener = nullptr;
			double recognised = 0.0; // when the caller did

			bool KnowsHim(Ctx& ctx) const { return listener->GetKnownTarget(ctx.puppet.Id()).threat != TargetThreat::None; }
			bool Comes(Ctx& ctx) const { return Of(ctx, *listener).investigation == "NpcInTrouble"; }

			// He fights from where he stands, so the way between the two stays as it is.
			bool CallerStays() const { caller->movementLockDelay.AddDelay(0.5f); return true; }
		};

		Call StartCall(Ctx& ctx, const std::function<bool(const glm::vec3& floor, glm::vec3& spot)>& findListener, TargetThreat threat = TargetThreat::Attack)
		{
			Call call;
			glm::vec3 spot;
			call.floor = FindFloor(ctx, CleanRoom(ctx), [&](const glm::vec3& floor)
			{
				glm::vec3 open;
				return ctx.world.FindClearSpot(floor, 9.0f, 0.0f, 180.0f, open, 2.0f) && findListener(floor, spot);
			});
			const float yaw = OpenYaw(ctx, call.floor);
			call.caller = &Spawn(ctx, "npc_guard", "caller", call.floor, yaw);
			ctx.Wait(1.0f);

			call.listener = &Spawn(ctx, "npc_guard", "listener", spot - BodyCentre, World::YawDegrees(spot - call.floor));
			ctx.Wait(0.5f);

			call.caller->GetKnownTarget(ctx.puppet.Id()).threat = threat;
			ctx.puppet.TeleportTo(InFrontOf(ctx, call.floor, yaw, 5.0f));
			ctx.puppet.Hold(Posture::Still);
			if (ctx.WaitUntil([&] { return call.CallerStays() && call.caller->IsDealingWith(ctx.puppet.Id()); }, 5.0f) == false)
				ctx.Abort("the guard does not recognise him");
			call.recognised = ctx.Now();
			return call;
		}

		// 16 m away in the open: he hears the call, runs to the caller wherever that one goes, is told there and joins the fight.
		void CalledGuardComes(Ctx& ctx)
		{
			Call call = StartCall(ctx, [&](const glm::vec3& floor, glm::vec3& spot) { return ctx.world.FindClearSpot(floor, 16.0f, 0.0f, 180.0f, spot, 2.0f); });

			ctx.Check(ctx.HoldsFor([&] { return call.CallerStays() && Of(ctx, *call.listener).investigation.empty(); }, 1.3f), "nobody hears anything at first");
			ctx.Check(ctx.WaitUntil([&] { return call.CallerStays() && call.Comes(ctx); }, 1.0f), "then the other one is called");
			ctx.Metric("seconds_to_call", ctx.Now() - call.recognised);
			ctx.Check(call.caller->lastPhrace == "call_guards", "he shouts");
			ctx.Check(call.KnowsHim(ctx) == false, "who comes does not know yet what it is about");

			float behind = 0.0f, toldFrom = -1.0f;
			bool seesHimself = false;
			ctx.Check(ctx.WaitUntil([&]
			{
				if (call.KnowsHim(ctx))
				{
					toldFrom = glm::distance(call.caller->Position, call.listener->Position);
					return true;
				}
				seesHimself |= Of(ctx, *call.listener).perceives;
				if (call.listener->currentInvestigation) behind = std::max(behind, glm::distance(call.listener->currentInvestigation->TargetLocation, call.caller->Position));
				return false;
			}, 12.0f), "he is told when he is there");
			ctx.Metric("told_from", toldFrom);
			ctx.Metric("seconds_to_join", ctx.Now() - call.recognised);
			ctx.Check(toldFrom < 7.5f, "and not from further away (%.1f m)", toldFrom);
			ctx.Check(behind < 1.0f, "he goes to where the caller is now (%.1f m)", behind);
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, *call.listener).attacking; }, 1.0f), "and he fights too");
		}

		// Behind a wall he only hears it from close by.
		void CallThroughWall(Ctx& ctx, float minDistance, float maxDistance, bool hears)
		{
			Call call = StartCall(ctx, [&](const glm::vec3& floor, glm::vec3& spot) { return ctx.world.FindHiddenSpot(floor + BodyCentre, minDistance, maxDistance, spot); });
			ctx.Metric("distance", glm::distance(call.caller->Position, call.listener->Position));

			if (hears)
				ctx.Check(ctx.WaitUntil([&] { return call.CallerStays() && call.Comes(ctx); }, 2.5f), "he is called");
			else
				ctx.Check(ctx.HoldsFor([&] { return call.CallerStays() && Of(ctx, *call.listener).investigation.empty() && call.KnowsHim(ctx) == false; }, 8.0f), "he does not hear it");
		}

		// Next to him: he tells it after a moment.
		bool FindNextTo(Ctx& ctx, const glm::vec3& floor, glm::vec3& spot)
		{
			return ctx.world.FindClearSpot(floor, 5.0f, 0.0f, 180.0f, spot, 1.0f);
		}

		void SharingTakesAMoment(Ctx& ctx)
		{
			Call call = StartCall(ctx, [&](const glm::vec3& floor, glm::vec3& spot) { return FindNextTo(ctx, floor, spot); });
			ctx.Check(ctx.WaitUntil([&] { return call.CallerStays() && call.KnowsHim(ctx); }, 4.0f), "the guard next to him is told");
			const double seconds = ctx.Now() - call.recognised;
			ctx.Metric("seconds_to_share", seconds);
			ctx.Check(seconds > 1.4 && seconds < 2.2, "after a moment (%.2f s)", seconds);
		}

		// Whoever is faster than that has nobody else after him.
		void QuickKillTellsNobody(Ctx& ctx)
		{
			Call call = StartCall(ctx, [&](const glm::vec3& floor, glm::vec3& spot) { return FindNextTo(ctx, floor, spot); });
			ctx.HoldsFor([&] { return call.CallerStays(); }, 1.0f);
			Kill(*call.caller);
			ctx.puppet.Park(call.floor + FarAway);
			ctx.Check(ctx.HoldsFor([&] { return call.KnowsHim(ctx) == false && Of(ctx, *call.listener).investigation != "NpcInTrouble"; }, 5.0f), "nobody knows about him");
		}

		// A warning is no fight. When it is over and he attacks, he calls.
		void WarningCallsNobody(Ctx& ctx)
		{
			Call call = StartCall(ctx, [&](const glm::vec3& floor, glm::vec3& spot) { return ctx.world.FindClearSpot(floor, 12.0f, 0.0f, 180.0f, spot, 2.0f); }, TargetThreat::Arrest);
			const bool calledInFight = ctx.WaitUntil([&] { return call.Comes(ctx); }, 25.0f) && call.caller->IsInCombat();
			ctx.Metric("seconds_to_call", ctx.Now() - call.recognised);
			ctx.Check(calledInFight, "he calls in the fight");
			ctx.Check(ctx.Now() - call.recognised > 9.0, "not while he warns him (%.1f s)", ctx.Now() - call.recognised);
		}

		// He was only told about the player and does not see him: he does not call others, or one fight would bring the whole map.
		void ToldGuardDoesNotCall(Ctx& ctx)
		{
			Call call = StartCall(ctx, [&](const glm::vec3& floor, glm::vec3& spot) { return ctx.world.FindClearSpot(floor, 12.0f, 0.0f, 180.0f, spot, 2.0f); });
			glm::vec3 hidden;
			if (ctx.world.FindSpotHiddenFromAll({ call.caller->observer->position, call.listener->observer->position }, call.floor, 5.0f, 40.0f, hidden) == false)
				ctx.Abort("no place to hide");
			ctx.puppet.TeleportTo(hidden);
			ctx.Check(ctx.HoldsFor([&] { return call.CallerStays() && call.caller->IsInCombat() && Of(ctx, *call.listener).investigation.empty(); }, 5.0f), "nobody is called");
		}

		// ── Save ──────────────────────────────────────────────────────────────────────────────────────────────────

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
			ctx.Check(second.IsDealingWithTarget() && Of(ctx, second).doingJob == false, "after loading he is still after the shooter");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, second).investigation == "Hunting"; }, 40.0f), "he hunts him");
			ctx.Wait(3.0f);

			NpcBase& third = SaveAndLoad(ctx, second, "npc_guard", "third", floor);
			ctx.Check(Of(ctx, third).investigation == "Hunting" && Of(ctx, third).doingJob == false, "after loading he still hunts");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, third).investigation.empty() && Of(ctx, third).doingJob; }, 90.0f), "the hunt ends");
			ctx.Check(ctx.WaitUntil([&] { return glm::distance(third.Position, floor + BodyCentre) < 3.0f; }, 60.0f), "he walks back to his post");
		}

		// A hybrid guard with the sword in his hand keeps it when the game is loaded.
		void SavedHybridKeepsWeapon(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard_hybrid", "guard", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, guard, floor, yaw);

			const auto usesSword = [](const NpcBase& npc) { return npc.weaponPose == WeaponPose::Sword || npc.weaponPose == WeaponPose::SwordHeld; };
			ctx.Check(usesSword(guard) == false, "far away he has the gun");
			PlaceInFrontOf(ctx, guard, 1.6f);
			ctx.Check(ctx.WaitUntil([&] { return usesSword(guard); }, 3.0f), "close to him the sword");

			NpcBase& second = SaveAndLoad(ctx, guard, "npc_guard_hybrid", "second", floor);
			ctx.Check(usesSword(second) && second.IsInCombat(), "and still after loading");

			WeaponUse use(second);
			use.CountFor(ctx, 15.0f);
			ctx.Check(use.swings > 0, "he goes on with the fight (%d swings)", use.swings);
		}

		// ── Squads ────────────────────────────────────────────────────────────────────────────────────────────────

		// Several guards around the player who fight with him, and what they were seen doing.
		struct Squad
		{
			std::vector<NpcBase*> guards;
			std::vector<WeaponUse> use;
			glm::vec3 floor{}; // of the player

			std::map<CombatRole, int> given; // how often somebody got the role
			std::map<std::string, CombatRole> lastRole;
			int mostOfOneRole = 0; // at the same time. Attack does not count
			int mostWhoAimToHit = 0;
			int mostSwordsmen = 0; // with the right to swing
			float runsBackwards = 0.0f; // seconds
			float standsTogether = 0.0f; // seconds in which two of them were in the same spot

			const CombatMember* Find(const NpcBase& npc) const
			{
				for (const CombatSquad& squad : NpcCombatCoordinator::Get()->GetSquads())
					for (const CombatMember& member : squad.members)
						if (member.report.npcId == npc.Id) return &member;
				return nullptr;
			}

			bool Has(CombatRole role) const
			{
				return std::any_of(guards.begin(), guards.end(), [&](NpcBase* guard) { const CombatMember* member = Find(*guard); return member && member->order.role == role; });
			}

			int Shots() const { int shots = 0; for (const WeaponUse& one : use) shots += one.shots; return shots; }
			int Swings() const { int swings = 0; for (const WeaponUse& one : use) swings += one.swings; return swings; }
			float Damage() const { return use.empty() ? 0.0f : use[0].damage; } // everybody counts the same player

			void Watch(Ctx& ctx)
			{
				std::map<CombatRole, int> now;
				int aimToHit = 0, maySwing = 0;

				for (size_t i = 0; i < guards.size(); ++i)
				{
					NpcBase& guard = *guards[i];
					use[i].Count();

					const Snapshot snapshot = Of(ctx, guard);
					const glm::vec3 forward = MathHelper::GetForwardVector(guard.mesh->Rotation);
					const glm::vec3 velocity = MathHelper::XZ(guard.controller->GetVelocity());
					if (glm::length(velocity) > 3.5f && glm::dot(glm::normalize(velocity), forward) < 0.0f) runsBackwards += StepSeconds;

					for (size_t j = i + 1; j < guards.size(); ++j)
						if (glm::distance(MathHelper::XZ(guard.Position), MathHelper::XZ(guards[j]->Position)) < 0.8f) standsTogether += StepSeconds;

					const CombatMember* member = Find(guard);
					if (member == nullptr) { lastRole.erase(guard.Id); continue; }

					const CombatRole role = member->order.role;
					if (lastRole.count(guard.Id) == 0 || lastRole[guard.Id] != role) ++given[role];
					lastRole[guard.Id] = role;
					++now[role];
					if (member->order.aimsToHit) ++aimToHit;
					if (member->order.maySwing) ++maySwing;
				}

				for (const auto& [role, count] : now)
					if (role != CombatRole::Attack) mostOfOneRole = std::max(mostOfOneRole, count);
				mostWhoAimToHit = std::max(mostWhoAimToHit, aimToHit);
				mostSwordsmen = std::max(mostSwordsmen, maySwing);
			}

			void WatchFor(Ctx& ctx, float seconds)
			{
				ctx.HoldsFor([&] { Watch(ctx); return true; }, seconds);
			}

			bool WatchUntil(Ctx& ctx, const std::function<bool()>& condition, float timeout)
			{
				return ctx.WaitUntil([&] { Watch(ctx); return condition(); }, timeout);
			}

			void Metrics(Ctx& ctx) const
			{
				for (CombatRole role : { CombatRole::Flank, CombatRole::Push, CombatRole::WalkUp, CombatRole::Check, CombatRole::KeepSight })
					ctx.Metric(std::string("given_") + GetCombatRoleName(role), given.count(role) ? given.at(role) : 0);
				ctx.Metric("shots", Shots());
				ctx.Metric("swings", Swings());
				ctx.Metric("damage", Damage());
				ctx.Metric("seconds_running_backwards", runsBackwards);
				ctx.Metric("seconds_in_the_same_spot", standsTogether);
			}
		};

		// `count` guards in a circle around the player. He shoots, and all of them attack him.
		Squad StartSquadFight(Ctx& ctx, int count, const char* className)
		{
			Squad squad;
			squad.floor = CleanRoom(ctx);

			std::vector<glm::vec3> spots;
			for (float distance : { 11.0f, 9.0f, 7.0f, 13.0f })
				for (float yaw = 0.0f; yaw < 360.0f && (int)spots.size() < count; yaw += 20.0f)
				{
					glm::vec3 spot;
					if (ctx.world.FindClearSpot(squad.floor, distance, yaw, 8.0f, spot, 1.0f) == false) continue;
					if (std::all_of(spots.begin(), spots.end(), [&](const glm::vec3& other) { return glm::distance(spot, other) > 3.0f; }))
						spots.push_back(spot);
				}
			if ((int)spots.size() < count)
				ctx.Abort("no space for %d guards around the start position", count);

			for (int i = 0; i < count; ++i)
			{
				const std::string name = "guard_" + std::to_string(i);
				squad.guards.push_back(&Spawn(ctx, className, name.c_str(), spots[i], World::YawDegrees(squad.floor - spots[i])));
				squad.use.emplace_back(*squad.guards.back());
			}
			ctx.Wait(1.5f);

			ctx.puppet.TeleportTo(squad.floor);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.Hold(Posture::Still);
			LookAt(*squad.guards[0]);

			bool attack = false;
			for (int shot = 0; shot < 5 && attack == false; ++shot)
			{
				ctx.puppet.Shoot();
				attack = squad.WatchUntil(ctx, [&] { return std::all_of(squad.guards.begin(), squad.guards.end(), [](NpcBase* guard) { return guard->IsInCombat(); }); }, 2.0f);
			}
			ctx.Check(attack, "all %d attack him", count);
			return squad;
		}

		// Five guards with guns: two of them can hit him, one goes around, one comes closer, and they are not in each other's way.
		void SquadFights(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 5, "npc_guard");
			const float before = squad.Damage();
			squad.WatchFor(ctx, 40.0f);
			squad.Metrics(ctx);

			const float damage = squad.Damage() - before;
			ctx.Check(squad.mostWhoAimToHit == 2, "two of them aim to hit (%d)", squad.mostWhoAimToHit);
			ctx.Check(damage > 0.0f && damage < 12.0f * 40.0f, "they hit him, but he can survive it (%.1f damage a second)", damage / 40.0f);
			ctx.Check(squad.mostOfOneRole == 1, "every other role has only one of them (%d)", squad.mostOfOneRole);
			ctx.Check(squad.given[CombatRole::Push] > 0, "one comes closer");
			ctx.Check(squad.runsBackwards < 1.0f, "nobody runs backwards (%.1f s)", squad.runsBackwards);
			ctx.Check(squad.standsTogether < 2.0f, "nobody stands in somebody else (%.1f s)", squad.standsTogether);
			for (const WeaponUse& use : squad.use)
				ctx.Check(use.shots > 0, "%s shoots (%d)", use.npc.Name.c_str(), use.shots);
		}

		// He gets away from all of them, round one corner after another until nobody knows where he is, then he is gone.
		glm::vec3 LoseThePuppet(Ctx& ctx, Squad& squad)
		{
			const auto isLost = [&] { return std::none_of(squad.guards.begin(), squad.guards.end(), [](NpcBase* guard) { return guard->KnowsTargetLocation(); }); };
			glm::vec3 hidden = squad.floor;
			for (int i = 0; i < 10 && isLost() == false; ++i)
			{
				std::vector<glm::vec3> eyes;
				for (NpcBase* guard : squad.guards) eyes.push_back(guard->observer->position);
				if (ctx.world.FindSpotHiddenFromAll(eyes, squad.floor, 3.0f, 30.0f, hidden) == false)
					ctx.Abort("no place to hide");
				ctx.puppet.TeleportTo(hidden);
				ctx.puppet.Hold(Posture::Still);
				squad.WatchUntil(ctx, isLost, 1.6f);
			}
			ctx.Check(isLost(), "he gets away");
			ctx.puppet.Park(squad.floor + FarAway);
			return hidden;
		}

		bool AllHunt(Ctx& ctx, const Squad& squad)
		{
			return std::all_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return Of(ctx, *guard).investigation == "Hunting" && Of(ctx, *guard).following == false; });
		}

		// `count` guards who fought him and hunt him now.
		Squad StartHunt(Ctx& ctx, int count)
		{
			Squad squad = StartSquadFight(ctx, count, "npc_guard");
			squad.WatchFor(ctx, 3.0f);
			LoseThePuppet(ctx, squad);
			ctx.Check(squad.WatchUntil(ctx, [&] { return AllHunt(ctx, squad); }, 45.0f), "all of them hunt him");
			squad.WatchFor(ctx, 0.1f); // they report for the first time
			if (NpcCombatCoordinator::Get()->GetHunts().empty())
				ctx.Abort("there is no hunt");
			return squad;
		}

		// He hides: they shoot at the place, one keeps it in sight and one goes there. When he is gone all of them run around and
		// look for him for a while, and then hunt him.
		void SquadLosesPlayer(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 4, "npc_guard");
			squad.WatchFor(ctx, 6.0f);

			const int shotsBefore = squad.Shots();
			LoseThePuppet(ctx, squad);
			const double gone = ctx.Now();

			ctx.Check(squad.WatchUntil(ctx, [&] { return squad.Has(CombatRole::Check); }, 4.0f), "one goes and looks (after %.1f s)", ctx.Now() - gone);
			ctx.Check(squad.WatchUntil(ctx, [&] { return squad.Has(CombatRole::KeepSight); }, 2.0f), "one keeps the place in sight");
			ctx.Check(squad.WatchUntil(ctx, [&] { return squad.Has(CombatRole::Search); }, 20.0f), "then they look for him around there (after %.1f s)", ctx.Now() - gone);
			const double searches = ctx.Now();
			ctx.Check(NpcStatusBanner::Read(ctx.puppet.Id()).isCombat && NpcStatusBanner::Read(ctx.puppet.Id()).timeLeft > 0.9f, "the HUD shows a fight");
			squad.WatchFor(ctx, 5.0f);
			ctx.Check(NpcStatusBanner::Read(ctx.puppet.Id()).isCombat && NpcStatusBanner::Read(ctx.puppet.Id()).timeLeft < 0.7f, "and that it is ending (%.2f)", NpcStatusBanner::Read(ctx.puppet.Id()).timeLeft);
			float walked = 0.0f, looked = 0.0f;
			ctx.Check(squad.WatchUntil(ctx, [&]
			{
				for (NpcBase* guard : squad.guards) walked += glm::length(MathHelper::XZ(guard->controller->GetVelocity())) * StepSeconds;
				for (const CombatSquad& one : NpcCombatCoordinator::Get()->GetSquads()) looked = one.GetSearchMap().GetLookedPart(20.0f);
				return AllHunt(ctx, squad);
			}, 25.0f), "and then all of them hunt him (after %.1f s)", ctx.Now() - gone);
			const double searched = ctx.Now() - searches;
			ctx.Metric("seconds_to_hunt", ctx.Now() - gone);
			ctx.Metric("seconds_of_search", searched);
			ctx.Metric("metres_a_second_in_the_search", walked / searched / squad.guards.size());
			ctx.Metric("looked_at_in_the_search", looked);
			ctx.Check(searched > 14.0 && searched < 18.0, "they look for him for 15 seconds (%.1f)", searched);
			ctx.Check(looked > 0.4f, "and see much of the ground around (%.0f %%)", looked * 100.0f);
			ctx.Check(squad.Shots() > shotsBefore, "they shot at the place (%d)", squad.Shots() - shotsBefore);
			ctx.Check(squad.WatchUntil(ctx, [&] { return NpcCombatCoordinator::Get()->GetSquads().empty(); }, 1.0f), "and the squad is over");
			squad.Metrics(ctx);
		}

		// Four guards hunt him for a minute: they walk, stay apart, see new ground, and stop all together.
		void HuntCoversGround(Ctx& ctx)
		{
			Squad squad = StartHunt(ctx, 4);
			const double started = ctx.Now();

			ctx.Check(NpcCombatCoordinator::Get()->GetHunts().size() == 1, "it is one hunt (%d)", (int)NpcCombatCoordinator::Get()->GetHunts().size());
			const float lookedBefore = NpcCombatCoordinator::Get()->GetHunts()[0].map.GetLookedPart(30.0f);

			float looked = 0.0f, fastest = 0.0f, together = 0.0f, stands = 0.0f, stares = 0.0f;
			std::vector<float> walked(squad.guards.size()), farthest(squad.guards.size());
			std::vector<double> ended(squad.guards.size(), 0.0);
			double samples = 0.0;
			std::set<std::pair<int, int>> ground; // squares of 3 m somebody was in
			std::vector<float> stand(squad.guards.size());
			float longestStand = 0.0f;

			ctx.WaitUntil([&]
			{
				squad.Watch(ctx);
				for (size_t i = 0; i < squad.guards.size(); ++i)
				{
					NpcBase& guard = *squad.guards[i];
					if (Of(ctx, guard).investigation != "Hunting") { if (ended[i] == 0.0) ended[i] = ctx.Now(); continue; }

					const float speed = glm::length(MathHelper::XZ(guard.controller->GetVelocity()));
					walked[i] += speed * StepSeconds;
					farthest[i] = std::max(farthest[i], glm::distance(MathHelper::XZ(guard.Position), MathHelper::XZ(squad.floor)));
					if (ctx.Now() - started > 2.0) fastest = std::max(fastest, speed);
					samples += StepSeconds;
					ground.insert({ (int)std::floor(guard.Position.x / 3.0f), (int)std::floor(guard.Position.z / 3.0f) });
					stand[i] = speed < 0.3f ? stand[i] + StepSeconds : 0.0f;
					longestStand = std::max(longestStand, stand[i]);

					if (speed < 0.3f)
					{
						stands += StepSeconds;
						const glm::vec3 eye = guard.observer->position;
						const auto wall = Physics::LineTrace(eye, eye + guard.observer->forward * 2.0f, BodyType::WorldOpaque);
						if (wall.hasHit) stares += StepSeconds;
					}
					for (size_t j = i + 1; j < squad.guards.size(); ++j)
						if (glm::distance(guard.Position, squad.guards[j]->Position) < 3.0f) together += StepSeconds;
				}
				if (NpcCombatCoordinator::Get()->GetHunts().empty() == false) looked = NpcCombatCoordinator::Get()->GetHunts()[0].map.GetLookedPart(30.0f);
				return std::all_of(ended.begin(), ended.end(), [](double one) { return one > 0.0; });
			}, 90.0f);

			const auto [first, last] = std::minmax_element(ended.begin(), ended.end());
			ctx.Metric("seconds_of_hunt", *last - started);
			ctx.Metric("looked_at_before", lookedBefore);
			ctx.Metric("looked_at_after", looked);
			ctx.Metric("part_standing", stands / samples);
			ctx.Metric("longest_stand", longestStand);
			ctx.Metric("squares_walked", (double)ground.size());
			ctx.Metric("seconds_facing_a_wall", stares);
			ctx.Metric("seconds_together", together);
			for (size_t i = 0; i < walked.size(); ++i)
			{
				ctx.Metric("walked_" + std::to_string(i), walked[i]);
				ctx.Check(walked[i] > 25.0f, "guard %d walks around (%.0f m, up to %.0f m away)", (int)i, walked[i], farthest[i]);
			}
			ctx.Check(*first > 0.0 && *last - *first < 0.5, "they stop together");
			ctx.Check(*last - started > 50.0 && *last - started < 66.0, "after a minute (%.1f s)", *last - started);
			ctx.Check(fastest < 3.0f, "they don't run (%.1f m/s)", fastest);
			ctx.Check(longestStand < 13.0f, "nobody stands around (%.1f s, watching a doorway included)", longestStand);
			ctx.Check(looked > 0.75f, "they have seen most of the ground around (%.0f %%)", looked * 100.0f);
			ctx.Check(ctx.WaitUntil([&] { return std::all_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return Of(ctx, *guard).doingJob; }); }, 5.0f), "and go back to their jobs");
			ctx.Check(ctx.WaitUntil([&] { return NpcCombatCoordinator::Get()->GetHunts().empty(); }, 0.5f), "the hunt is over");
		}

		// One of them sees him during the hunt: he recognises him quickly, attacks and calls the others.
		void HunterFindsPlayer(Ctx& ctx)
		{
			Squad squad = StartHunt(ctx, 3);
			squad.WatchFor(ctx, 4.0f);

			// a place in front of one of them that the others don't see
			NpcBase* found = nullptr;
			glm::vec3 spot;
			squad.WatchUntil(ctx, [&]
			{
				for (NpcBase* guard : squad.guards)
				{
					if (ctx.world.FindClearSpot(guard->Position - BodyCentre, 4.0f + 6.0f * RandomHelper::RandomFloat(), World::YawDegrees(guard->movingDirection), 30.0f, spot, 1.0f) == false) continue;
					const glm::vec3 chest = spot + BodyCentre;
					const auto sees = [&](NpcBase* one) { return Physics::LineTrace(one->observer->position, chest, BodyType::WorldOpaque).hasHit == false; };
					const auto near = [&](NpcBase* one) { return glm::distance(one->Position, guard->Position) < 24.0f; };
					if (sees(guard) == false || std::any_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* other) { return other != guard && (sees(other) || near(other) == false); })) continue;
					found = guard;
					return true;
				}
				return false;
			}, 40.0f);
			if (found == nullptr)
			{
				ctx.Info("there was never a place only one of them sees");
				return;
			}

			NpcBase& finder = *found;
			ctx.puppet.SetLoadout(Loadout::Unarmed);
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);
			const double appeared = ctx.Now();

			ctx.Check(squad.WatchUntil(ctx, [&] { return Of(ctx, finder).attacking; }, 4.0f), "the guard who sees him attacks");
			ctx.Metric("seconds_to_find", ctx.Now() - appeared);
			ctx.Check(ctx.Now() - appeared < 1.5, "he recognises him quickly (%.2f s)", ctx.Now() - appeared);
			ctx.Check(squad.WatchUntil(ctx, [&] { return std::all_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return Of(ctx, *guard).attacking; }); }, 3.0f), "the others join him");
			ctx.Metric("seconds_to_join", ctx.Now() - appeared);
		}

		// Who waits for his turn holds his sword up now and then: blows from the front do nothing to him, but the third one breaks his guard.
		void SwordsmanBlocks(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 3, "npc_guard_melee");
			Entity sword;
			sword.ClassName = "weapon_sword";

			NpcBase* blocker = nullptr;
			const auto findBlocker = [&]
			{
				blocker = nullptr;
				for (NpcBase* guard : squad.guards)
					if (guard->anim.Get<bool>("blocking") && guard->isStunned() == false && Of(ctx, *guard).distanceToPlayer < 4.0f) blocker = guard;
				return blocker != nullptr;
			};
			const auto hit = [&](NpcBase& guard) { guard.OnPointDamage(5.0f, guard.Position, glm::vec3(0, 0, 1), "spine_02", Player::Instance, &sword); };

			if (squad.WatchUntil(ctx, findBlocker, 30.0f) == false) { ctx.Check(false, "somebody raises his sword"); return; }

			const float health = blocker->Health;
			blocker->mesh->Rotation.y = World::YawDegrees(ctx.puppet.Position() - blocker->Position);
			hit(*blocker);
			hit(*blocker);
			ctx.Check(blocker->Health == health && blocker->isStunned() == false, "two blows from the front do nothing to him");
			hit(*blocker);
			ctx.Check(blocker->Health == health && blocker->isStunned(), "the third one stuns him");

			if (squad.WatchUntil(ctx, findBlocker, 30.0f) == false) { ctx.Check(false, "somebody raises his sword again"); return; }

			blocker->mesh->Rotation.y = World::YawDegrees(blocker->Position - ctx.puppet.Position());
			const float before = blocker->Health;
			hit(*blocker);
			ctx.Check(blocker->Health < before && blocker->isStunned(), "a blow from behind hurts and stuns him");
		}

		// The best place to hide between 12 and 30 m away: the one that is seen from the fewest places around it, and by nobody now.
		bool FindHidingPlace(const Squad& squad, const glm::vec3& from, glm::vec3& best)
		{
			std::vector<int> cells;
			NavGrid::CellsInRadius(from, 30.0f, cells, 3.0f);
			int fewest = INT_MAX;
			for (int attempt = 0; attempt < 60 && cells.empty() == false; ++attempt)
			{
				const glm::vec3 floor = NavGrid::GetCell(cells[RandomHelper::RandomInt() % cells.size()]).floor;
				const glm::vec3 chest = floor + BodyCentre;
				if (glm::distance(floor, from) < 12.0f) continue;
				const auto isSeenFrom = [&](const glm::vec3& eye) { return Physics::LineTrace(eye, chest, BodyType::WorldOpaque).hasHit == false; };
				if (std::any_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return isSeenFrom(guard->observer->position)
					|| isSeenFrom(guard->observer->position + guard->movingDirection * 5.0f); })) continue; // nor in a second

				std::vector<int> around;
				NavGrid::CellsInRadius(floor, 18.0f, around, 3.0f);
				int seen = 0;
				for (size_t i = 0; i < around.size(); i += 5) seen += isSeenFrom(NavGrid::GetCell(around[i]).floor + glm::vec3(0.0f, 1.6f, 0.0f));
				if (seen < fewest) { fewest = seen; best = floor; }
			}
			return fewest != INT_MAX;
		}

		// He gets away and hides not far from there without moving. How long does it take them? They may find him, but not at once.
		void HiddenPlayerIsLookedFor(Ctx& ctx, int count)
		{
			Squad squad = StartSquadFight(ctx, count, "npc_guard");
			squad.WatchFor(ctx, 3.0f);

			const glm::vec3 corner = LoseThePuppet(ctx, squad);
			squad.WatchFor(ctx, 3.0f);

			glm::vec3 hidden;
			if (squad.WatchUntil(ctx, [&] { return FindHidingPlace(squad, corner, hidden); }, 10.0f) == false)
				ctx.Abort("no place to hide");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			const double hides = ctx.Now();

			float nearest = 1000.0f;
			const auto seen = [&] { return std::any_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return Of(ctx, *guard).sees && Of(ctx, *guard).attacking; }); };
			squad.WatchUntil(ctx, [&]
			{
				for (NpcBase* guard : squad.guards) nearest = std::min(nearest, Of(ctx, *guard).distanceToPlayer);
				return seen() || std::all_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return Of(ctx, *guard).doingJob; });
			}, 100.0f);

			ctx.Metric("found", seen() ? 1.0 : 0.0);
			ctx.Metric("after_seconds", ctx.Now() - hides);
			ctx.Metric("nearest", nearest);
			ctx.Check(ctx.Now() - hides > 1.0, "they don't know at once where he is (%.1f s)", ctx.Now() - hides);
			ctx.Check(nearest < 18.0f || seen(), "but they come near or find him (%.1f m)", nearest);
			ctx.Metric("distance_from_corner", glm::distance(corner, hidden));
		}

		// Guards search and civilians flee on the cells of the NavGrid. A way through a door has to be about as long there as it really is.
		void GridKnowsTheDoors(Ctx& ctx)
		{
			ctx.world.RemoveNpcs();
			ctx.Wait(0.5f);

			int compared = 0, tooLong = 0;
			float worst = 1.0f;
			for (int attempt = 0; attempt < 400 && compared < 60; ++attempt)
			{
				const int from = RandomHelper::RandomInt() % NavGrid::CellCount();
				std::vector<int> nearCells;
				NavGrid::CellsInRadius(NavGrid::GetCell(from).floor, 15.0f, nearCells, 2.0f);
				const int to = nearCells[RandomHelper::RandomInt() % nearCells.size()];
				const float walk = GetWalkDistance(NavGrid::GetCell(from).floor, NavGrid::GetCell(to).floor);
				if (walk < 5.0f || walk > 40.0f) continue;

				std::vector<float> distances(NavGrid::CellCount(), 1.0e9f);
				using Step = std::pair<float, int>;
				std::priority_queue<Step, std::vector<Step>, std::greater<Step>> open;
				distances[from] = 0.0f;
				open.push({ 0.0f, from });
				while (open.empty() == false && open.top().second != to)
				{
					const auto [distance, cell] = open.top();
					open.pop();
					if (distance > distances[cell]) continue;
					for (int next : NavGrid::GetCell(cell).link)
					{
						if (next < 0) continue;
						const float further = distance + glm::distance(NavGrid::GetCell(cell).floor, NavGrid::GetCell(next).floor);
						if (further < distances[next]) { distances[next] = further; open.push({ further, next }); }
					}
				}
				++compared;
				const float ratio = std::min(distances[to] / walk, 100.0f);
				worst = std::max(worst, ratio);
				if (ratio > 1.6f) ++tooLong;
			}
			ctx.Metric("cells", NavGrid::CellCount());
			ctx.Metric("ways", compared);
			ctx.Metric("much_longer", tooLong);
			ctx.Metric("worst", worst);
			ctx.Check(compared > 20 && tooLong == 0, "the grid knows the short ways (%d of %d are much longer)", tooLong, compared);
		}

		// How well somebody who lost him goes after him: to where he was seen last, and from there to where he is.
		struct Pursuit
		{
			std::vector<NpcBase*> guards;
			glm::vec3 lastSeen; // on the floor
			double begin = 0.0;

			double firstThere = -1.0; // seconds until somebody was at that place
			double foundAfter = -1.0; // seconds until somebody saw him
			std::vector<float> distancesAtBegin; // of each guard to that place
			int comeAlong = 0; // guards who were there too or much nearer than before when the first one was there
			bool comeAlongCounted = false;
			float standing = 0.0f; // seconds they stood still before somebody was there, all of them together
			float startDistance = 0.0f; // to him
			float nearest = 1000.0f;

			void Watch(Ctx& ctx)
			{
				if (begin == 0.0) { begin = ctx.Now(); startDistance = glm::distance(lastSeen + BodyCentre, ctx.puppet.Position()); }

				for (NpcBase* guard : guards)
				{
					const Snapshot now = Of(ctx, *guard);
					if (firstThere < 0.0 && glm::length(MathHelper::XZ(guard->Position - lastSeen)) < 2.0f) firstThere = ctx.Now() - begin;
					if (firstThere < 0.0 && now.speed < 0.5f) standing += StepSeconds;
					nearest = std::min(nearest, now.distanceToPlayer);
					if (foundAfter < 0.0 && now.sees && now.attacking) foundAfter = ctx.Now() - begin;
				}

				for (size_t i = 0; i < guards.size(); ++i)
				{
					const float distance = glm::length(MathHelper::XZ(guards[i]->Position - lastSeen));
					if (distancesAtBegin.size() < guards.size()) distancesAtBegin.push_back(distance);
					if (firstThere >= 0.0 && comeAlongCounted == false && (distance < 8.0f || distance < distancesAtBegin[i] - 5.0f)) ++comeAlong;
				}
				comeAlongCounted = firstThere >= 0.0;
			}

			void Metrics(Ctx& ctx) const
			{
				ctx.Metric("seconds_until_at_last_seen", firstThere);
				ctx.Metric("seconds_standing", standing / guards.size());
				ctx.Metric("distance_he_had", startDistance);
				ctx.Metric("nearest_to_him", nearest);
				ctx.Metric("found_after", foundAfter);
				ctx.Metric("guards_who_come_along", comeAlong);
			}

			void Checks(Ctx& ctx) const
			{
				const bool seenOnTheWay = foundAfter >= 0.0 && firstThere < 0.0;
				ctx.Check(seenOnTheWay || (firstThere >= 0.0 && firstThere < 10.0), "somebody is where he was seen last after %.1f s", firstThere);
				ctx.Check(seenOnTheWay || comeAlong + 1 >= (int)guards.size(), "and the others come along (%d of %d)", comeAlong, (int)guards.size());
				ctx.Check(foundAfter >= 0.0 || nearest < std::max(startDistance * 0.6f, 8.0f), "then they find him or come nearer (%.1f m of %.1f m)", nearest, startDistance);
			}
		};

		// He runs on and hides at least so far away. All guards run to where he was seen last and look for him in his direction.
		void LostPlayerIsFollowed(Ctx& ctx, float runsOn)
		{
			Squad squad = StartSquadFight(ctx, 3, "npc_guard");
			squad.WatchFor(ctx, 3.0f);
			const glm::vec3 corner = LoseThePuppet(ctx, squad);

			std::vector<glm::vec3> eyes;
			for (NpcBase* guard : squad.guards) eyes.push_back(guard->observer->position);
			eyes.push_back(corner);
			glm::vec3 hidden;
			if (ctx.world.FindSpotHiddenFromAll(eyes, corner, runsOn, 60.0f, hidden) == false)
				ctx.Abort("no place to hide far away");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);

			Pursuit pursuit{ squad.guards, corner - BodyCentre };
			ctx.WaitUntil([&] { squad.Watch(ctx); pursuit.Watch(ctx); return pursuit.foundAfter >= 0.0; }, 25.0f);
			pursuit.Metrics(ctx);
			pursuit.Checks(ctx);
		}

		// He hides 10 m further on. While they still fight one of them comes close to him, and nobody stands around.
		void SearchPressesOn(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 3, "npc_guard");
			squad.WatchFor(ctx, 3.0f);
			const glm::vec3 corner = LoseThePuppet(ctx, squad);
			squad.WatchFor(ctx, 1.5f); // nobody sees him, they still know the place

			std::vector<glm::vec3> eyes;
			for (NpcBase* guard : squad.guards) eyes.push_back(guard->observer->position);
			glm::vec3 hidden;
			eyes.push_back(corner);
			if (ctx.world.FindSpotHiddenFromAll(eyes, corner, 10.0f, 35.0f, hidden) == false)
				ctx.Abort("no place to hide");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);

			const double lost = ctx.Now();
			double reached = -1.0;
			float nearest = 1000.0f;
			float longestStand = 0.0f;
			std::map<const NpcBase*, float> stand;
			int watchers = 0;
			squad.WatchUntil(ctx, [&]
			{
				int now = 0;
				for (NpcBase* guard : squad.guards)
				{
					const Snapshot snapshot = Of(ctx, *guard);
					nearest = std::min(nearest, snapshot.distanceToPlayer);
					if ((nearest < 6.0f || (snapshot.sees && snapshot.attacking)) && reached < 0.0) reached = ctx.Now() - lost;
					const CombatMember* member = squad.Find(*guard);
					if (member == nullptr || member->order.role != CombatRole::Search) { stand[guard] = 0.0f; continue; }
					const bool stands = member->order.search.isDoorway == false && Of(ctx, *guard).speed < 0.3f;
					stand[guard] = stands ? stand[guard] + StepSeconds : 0.0f;
					longestStand = std::max(longestStand, stand[guard]);
					if (member->order.search.isDoorway) ++now;
				}
				watchers = std::max(watchers, now);
				return reached >= 0.0 || AllHunt(ctx, squad);
			}, 25.0f);

			ctx.Metric("seconds_to_reach_him", reached);
			ctx.Metric("distance_he_had", glm::distance(hidden, corner));
			ctx.Metric("nearest_to_him", nearest);
			ctx.Metric("longest_stand", longestStand);
			ctx.Metric("watchers", watchers);
			ctx.Check(reached >= 0.0, "somebody finds him or comes within 6 m during the fight (%.1f s)", reached);
			ctx.Check(longestStand < 1.6f, "nobody stands for longer than a look around (%.1f s)", longestStand);
		}

		// Six guards lose him: at most two of them watch doorways, the others go on through the rooms.
		void BigSquadSearches(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 6, "npc_guard");
			squad.WatchFor(ctx, 3.0f);
			LoseThePuppet(ctx, squad);
			ctx.puppet.Park(squad.floor + FarAway);

			const auto searches = [&] { return squad.Has(CombatRole::Search); };
			ctx.Check(squad.WatchUntil(ctx, searches, 15.0f), "they search");
			squad.WatchFor(ctx, 2.0f);

			std::vector<glm::vec3> early;
			for (NpcBase* guard : squad.guards) early.push_back(guard->Position);
			std::vector<float> walked(squad.guards.size());
			int mostWatchers = 0;
			float notAtDoorway = 0.0f;
			ctx.HoldsFor([&]
			{
				squad.Watch(ctx);
				int watchers = 0;
				for (size_t i = 0; i < squad.guards.size(); ++i)
				{
					walked[i] += Of(ctx, *squad.guards[i]).speed * StepSeconds;
					const CombatMember* member = squad.Find(*squad.guards[i]);
					if (member == nullptr || member->order.search.isDoorway == false) continue;
					++watchers;
					if (glm::distance(member->order.search.place, member->order.search.look) > 3.0f) notAtDoorway += StepSeconds;
				}
				mostWatchers = std::max(mostWatchers, watchers);
				return true;
			}, 8.0f);

			const int goOn = (int)std::count_if(walked.begin(), walked.end(), [](float one) { return one > 8.0f; });
			ctx.Metric("watchers", mostWatchers);
			ctx.Metric("guards_who_go_on", goOn);
			ctx.Check(mostWatchers >= 1 && mostWatchers <= 2, "one or two watch a doorway (%d)", mostWatchers);
			ctx.Check(notAtDoorway == 0.0f, "they stand next to it");
			ctx.Check(goOn >= 4, "the others go on (%d of 6)", goOn);
		}

		// Two guards hear where he was a moment ago. He hides far away from there.
		void HuntersGoToLastSeenPlace(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& first = Spawn(ctx, "npc_guard", "first", floor, yaw);
			NpcBase& second = SpawnNearby(ctx, "npc_guard", "second", floor, yaw + 180.0f, yaw);
			ctx.Wait(1.0f);

			glm::vec3 place, hidden;
			if (ctx.world.FindHiddenSpot(floor + BodyCentre, 20.0f, 35.0f, place) == false)
				ctx.Abort("no place he could have been at");
			if (ctx.world.FindSpotHiddenFromAll({ floor + BodyCentre, place }, place, 30.0f, 50.0f, hidden) == false)
				ctx.Abort("no place to hide far away");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);

			for (NpcBase* guard : { &first, &second })
			{
				TargetInfo& target = guard->GetKnownTarget(ctx.puppet.Id());
				target.threat = TargetThreat::Attack;
				target.lastSeenPosition = place;
				target.lastSeenTime = (float)ctx.Now();
				guard->TryStartInvestigation(InvestigationReason::Hunting, place, ctx.puppet.Id());
			}
			ctx.Step();

			Pursuit pursuit{ { &first, &second }, place - BodyCentre };
			ctx.WaitUntil([&] { pursuit.Watch(ctx); return pursuit.foundAfter >= 0.0 || Of(ctx, first).doingJob; }, 70.0f);
			pursuit.Metrics(ctx);
			pursuit.Checks(ctx);
		}

		// He shoots during the hunt and nobody sees him: they know where that was and go there.
		void HuntersHearShot(Ctx& ctx)
		{
			Squad squad = StartHunt(ctx, 3);
			squad.WatchFor(ctx, 4.0f);

			std::vector<glm::vec3> eyes;
			for (NpcBase* guard : squad.guards) eyes.push_back(guard->observer->position);
			glm::vec3 hidden;
			const bool canHide = squad.WatchUntil(ctx, [&]
			{
				eyes.clear();
				for (NpcBase* guard : squad.guards) eyes.push_back(guard->observer->position);
				return std::any_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard)
				{
					if (ctx.world.FindSpotHiddenFromAll(eyes, guard->Position - BodyCentre, 5.0f, 18.0f, hidden) == false) return false;

					return std::any_of(eyes.begin(), eyes.end(), [&](const glm::vec3& ears) { return AiPerceptionSystem::MuffledDistance(hidden, ears) < 20.0f; }); // one of them hears it
				});
			}, 30.0f);
			if (canHide == false)
				ctx.Abort("no place to hide");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Shoot();
			ctx.Step();
			ctx.puppet.Park(squad.floor + FarAway);

			ctx.Check(squad.WatchUntil(ctx, [&] { return std::any_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return Of(ctx, *guard).attacking; }); }, 2.0f), "they are in a fight again");
			ctx.Check(squad.WatchUntil(ctx, [&] { return std::any_of(squad.guards.begin(), squad.guards.end(), [&](NpcBase* guard) { return glm::distance(MathHelper::XZ(guard->Position), MathHelper::XZ(hidden)) < 3.0f; }); }, 20.0f), "one of them comes to the place");
			ctx.Check(squad.WatchUntil(ctx, [&] { return AllHunt(ctx, squad); }, 45.0f), "and they hunt him again");
		}

		// Civilians hide from a fight for as long as it goes on.
		void FightPanicsCivilians(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 2, "npc_guard");
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(squad.floor, 14.0f, 0.0f, 180.0f, spot, 1.0f) == false)
				ctx.Abort("no place near the fight");
			NpcBase& civilian = Spawn(ctx, "npc_civilian", "civilian", spot, World::YawDegrees(spot - squad.floor)); // he looks the other way
			ctx.Check(squad.WatchUntil(ctx, [&] { return civilian.panic->IsActive(); }, 25.0f), "the shots of the guards scare him");
			ctx.Check(civilian.panic->GetDanger().id == ctx.puppet.Id(), "he runs from the one they fight");
			squad.WatchFor(ctx, 30.0f);
			ctx.Check(civilian.panic->IsActive(), "he is still scared half a minute later");
			ctx.Check(NpcCombatCoordinator::Get()->GetCrowds().size() == 1, "there is one crowd");
		}

		// Three guards with swords: one swings at a time and does not correct a swing, the others wait all around him.
		void SwordsmenTakeTurns(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 3, "npc_guard_melee");
			squad.WatchFor(ctx, 5.0f);

			int together = 0;
			float waitingDistance = 0.0f;
			int waiting = 0;
			float surrounded = 0.0f; // seconds in which two who wait stand on different sides of him
			float raised = 0.0f; // seconds
			std::map<const NpcBase*, double> swingStart;
			double lastStart = -100.0, smallestGap = 100.0;
			for (int i = 0; i < int(30.0f / StepSeconds); ++i)
			{
				ctx.Step();
				squad.Watch(ctx);
				int swinging = 0;
				std::vector<glm::vec3> around;
				for (NpcBase* guard : squad.guards)
				{
					const CombatMember* member = squad.Find(*guard);
					if (member == nullptr) continue;
					if (guard->anim.Get<bool>("blocking")) raised += StepSeconds;
					if (member->report.isSwinging)
					{
						++swinging;
						if (swingStart.count(guard) == 0)
						{
							swingStart[guard] = ctx.Now();
							if (i > 0) // else he started before this
							{
								smallestGap = std::min(smallestGap, ctx.Now() - lastStart);
								lastStart = ctx.Now();
							}
						}
					}
					else
						swingStart.erase(guard);
					if (member->order.maySwing == false && member->report.isSwinging == false)
					{
						waitingDistance += Of(ctx, *guard).distanceToPlayer;
						++waiting;
						around.push_back(glm::normalize(MathHelper::XZ(guard->Position - ctx.puppet.Position())));
					}
				}
				if (swinging > 1) ++together;
				if (around.size() == 2 && glm::dot(around[0], around[1]) < 0.35f) surrounded += StepSeconds;
			}
			ctx.Metric("smallest_gap", smallestGap);
			ctx.Metric("seconds_surrounded", surrounded);
			ctx.Metric("seconds_sword_raised", raised);
			ctx.Check(smallestGap > 1.1, "there is a gap between two swings (%.1f s)", smallestGap);
			ctx.Check(surrounded > 15.0f, "they stand on different sides of him (%.0f of 30 s)", surrounded);
			ctx.Check(raised > 2.0f, "who waits raises his sword now and then (%.0f s)", raised);
			squad.Metrics(ctx);
			waitingDistance /= std::max(waiting, 1);
			ctx.Metric("distance_of_the_others", waitingDistance);
			ctx.Check(squad.mostSwordsmen == 1, "one has the turn (%d)", squad.mostSwordsmen);
			ctx.Check(together == 0, "never two swing at once (%d steps)", together);
			ctx.Check(squad.Swings() > 3 && squad.Damage() > 0.0f, "they swing and hit (%d swings, %.0f damage)", squad.Swings(), squad.Damage());
			ctx.Check(waitingDistance > 2.0f && waitingDistance < 5.0f, "the others wait next to him (%.1f m)", waitingDistance);
		}

		// A guard at a low cover: he ducks between his bursts for a few seconds and does not shoot while he is down.
		void GuardDucks(Ctx& ctx)
		{
			const glm::vec3 start = CleanRoom(ctx);

			glm::vec3 floor, cover;
			bool found = false;
			std::vector<int> spots, covers;
			NavGrid::CellsInRadius(start, 25.0f, spots, 2.0f);
			for (size_t i = 0; i < spots.size() && found == false; i += 7)
			{
				floor = NavGrid::GetCell(spots[i]).floor;
				covers.clear();
				NavGrid::CellsInRadius(floor, 14.0f, covers, 1.0f);
				for (int cell : covers)
				{
					cover = NavGrid::GetCell(cell).floor;
					if (glm::distance(cover, floor) < 9.0f || HasLowCover(cover, floor + glm::vec3(0.0f, 0.9f, 0.0f)) == false) continue;
					if (IsShotBlocked(cover + glm::vec3(0.0f, 1.3f, 0.0f), floor + glm::vec3(0.0f, 0.9f, 0.0f))) continue;
					found = true;
					break;
				}
			}
			if (found == false)
				ctx.Abort("no low cover around the start position");

			NpcBase& guard = Spawn(ctx, "npc_guard", "guard", cover, World::YawDegrees(floor - cover));
			ctx.Wait(1.5f);
			ctx.puppet.TeleportTo(floor);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();
			ctx.Check(ctx.WaitUntil([&] { return guard.IsInCombat(); }, 5.0f), "he attacks");
			LookAt(guard);

			WeaponUse use(guard);
			int ducks = 0, shotsWhileDown = 0;
			float down = 0.0f, shortest = 100.0f, longest = 0.0f;
			glm::vec3 place{};
			const auto placeNow = [&] { const CombatSquad* squad = NpcCombatCoordinator::Get()->GetSquads().empty() ? nullptr : &NpcCombatCoordinator::Get()->GetSquads()[0]; return squad ? squad->members[0].order.place : glm::vec3(); };
			for (int i = 0; i < int(60.0f / StepSeconds); ++i)
			{
				const int shotsBefore = use.shots;
				if (down == 0.0f) place = placeNow();
				ctx.Step();
				use.Count();
				if (guard.controller->isCrouched)
				{
					down += StepSeconds;
					if (down > 0.2f) shotsWhileDown += use.shots - shotsBefore;
				}
				else if (down > 0.0f)
				{
					++ducks;
					if (placeNow() == place) shortest = std::min(shortest, down); // otherwise he had to go
					longest = std::max(longest, down);
					down = 0.0f;
				}
			}
			ctx.Metric("ducks", ducks);
			ctx.Metric("shortest", shortest);
			ctx.Metric("longest", longest);
			ctx.Metric("shots", use.shots);
			ctx.Check(ducks > 2, "he ducks (%d times)", ducks);
			ctx.Check(shortest > 2.8f && longest < 5.3f, "for a few seconds (%.1f to %.1f)", shortest, longest);
			ctx.Check(shotsWhileDown == 0, "and does not shoot from there (%d)", shotsWhileDown);
			ctx.Check(use.shots > 5, "he shoots in between (%d)", use.shots);

			if (ctx.WaitUntil([&] { use.Count(); return guard.controller->isCrouched; }, 30.0f) == false) return;
			ctx.Wait(0.3f);
			const glm::vec3 feet = guard.Position - glm::vec3(0.0f, guard.controller->height * 0.5f, 0.0f);
			NpcBase& loaded = SaveAndLoad(ctx, guard, "npc_guard", "loaded", start);
			ctx.Wait(1.5f);
			const glm::vec3 feetAfter = loaded.Position - glm::vec3(0.0f, loaded.controller->height * 0.5f, 0.0f);
			ctx.Check(glm::distance(feet, feetAfter) < 0.7f && std::abs(feet.y - feetAfter.y) < 0.15f, "saved while he is down: he is still there (%.2f m away, %.2f m higher)", glm::distance(feet, feetAfter), feetAfter.y - feet.y);
			ctx.Check(loaded.IsInCombat(), "and goes on with the fight");
		}

		// He is where nobody can walk to: they shoot, but nobody runs around under him.
		void PlayerOutOfReach(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 4, "npc_guard");
			const auto flyFor = [&](float seconds, const std::function<void()>& check)
			{
				for (int i = 0; i < int(seconds / StepSeconds); ++i)
				{
					ctx.puppet.Park(squad.floor + glm::vec3(0.0f, 5.0f, 0.0f)); // on every step, he would fall
					ctx.Step();
					squad.Watch(ctx);
					check();
				}
			};
			flyFor(6.0f, [] {});

			const int shotsBefore = squad.Shots();
			bool someoneGoes = false;
			flyFor(20.0f, [&] { someoneGoes |= squad.Has(CombatRole::Flank) || squad.Has(CombatRole::Push); });
			squad.Metrics(ctx);
			ctx.Check(someoneGoes == false, "nobody goes around or closer");
			ctx.Check(squad.Shots() > shotsBefore, "they shoot at him (%d)", squad.Shots() - shotsBefore);
		}

		// Something is in front of a gun: another place first, and when that does not help he goes up to the target.
		void BlockedGuardWalksUp(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			ctx.puppet.TeleportTo(InFrontOf(ctx, floor, OpenYaw(ctx, floor), 11.0f));
			ctx.puppet.Hold(Posture::Still);

			CombatSquad squad(ctx.puppet.Id(), "citizen");
			CombatOrder order;
			const auto report = [&](bool isShotBlocked, float seconds)
			{
				for (int i = 0; i < int(seconds / StepSeconds); ++i)
				{
					CombatReport report;
					report.npcId = "somebody";
					report.position = floor;
					report.seesTarget = true;
					report.targetPosition = Player::Instance->Position;
					report.lastSeenTime = Time::GameTime;
					report.isShotBlocked = isShotBlocked && i == 0;
					squad.Report(report);
					ctx.Step();
					squad.Update(StepSeconds);
					order = squad.members[0].order;
				}
			};

			report(false, 2.0f);
			ctx.Check(order.role == CombatRole::Attack && order.hasPlace, "he has a place");
			const glm::vec3 first = order.place;
			report(true, 3.0f);
			ctx.Check(order.role == CombatRole::Attack && order.place != first, "blocked once: he gets another one");
			report(true, 1.0f);
			ctx.Check(order.role == CombatRole::WalkUp, "blocked again: he goes up to the target");
			ctx.Check(order.hasPlace == false || glm::distance(MathHelper::XZ(order.place), MathHelper::XZ(Player::Instance->Position)) < 2.0f, "right in front of it");
		}

		// The same way the level does it.
		void SaveAndLoadCoordinator(Ctx& ctx)
		{
			NpcCombatCoordinator* saved = NpcCombatCoordinator::Get();
			json data;
			saved->Serialize(data);
			const std::string id = saved->Id;
			saved->Destroy();
			Level::Current->RemoveEntity(saved);
			data = json::parse(data.dump()); // as from the file

			Entity* loaded = LevelObjectFactory::instance().create("npc_combat_coordinator");
			loaded->Id = id;
			loaded->Name = data["Name"].get<std::string>();
			Level::Current->AddEntity(loaded);
			loaded->Start();
			loaded->Deserialize(data);
			ctx.Check(NpcCombatCoordinator::Get() == loaded, "the loaded one is used");
		}

		// The game is saved during a hunt: the time and the ground they have seen are kept.
		void SavedHuntGoesOn(Ctx& ctx)
		{
			Squad squad = StartHunt(ctx, 3);
			const NpcStatusBanner banner = NpcStatusBanner::Read(ctx.puppet.Id());
			ctx.Check(std::string(banner.textKey) == "PLAYER_HUD_STATUS_HUNTED" && banner.isCombat == false && banner.timeLeft > 0.9f, "the HUD shows the hunt (%.2f)", banner.timeLeft);
			squad.WatchFor(ctx, 15.0f);

			const Hunt& hunt = NpcCombatCoordinator::Get()->GetHunts()[0];
			const float timeBefore = hunt.GetTimeLeft();
			const float lookedBefore = hunt.map.GetLookedPart(30.0f);
			std::map<std::string, glm::vec3> before;
			for (const Hunter& hunter : hunt.hunters) before[hunter.report.npcId] = hunter.order.search.place;

			SaveAndLoadCoordinator(ctx);
			squad.WatchFor(ctx, 0.2f);

			const std::vector<Hunt>& hunts = NpcCombatCoordinator::Get()->GetHunts();
			ctx.Check(hunts.size() == 1 && hunts[0].hunters.size() == 3, "it is the same hunt");
			if (hunts.empty()) return;
			ctx.Check(std::abs(hunts[0].GetTimeLeft() - timeBefore) < 0.02f, "with the same time left (%.2f, was %.2f)", hunts[0].GetTimeLeft(), timeBefore);
			ctx.Check(std::abs(hunts[0].map.GetLookedPart(30.0f) - lookedBefore) < 0.05f, "they know what they have seen (%.2f, was %.2f)", hunts[0].map.GetLookedPart(30.0f), lookedBefore);
			int same = 0;
			for (const Hunter& hunter : hunts[0].hunters) same += before[hunter.report.npcId] == hunter.order.search.place;
			ctx.Check(same >= 2, "and where they were going (%d of 3)", same);
			ctx.Check(AllHunt(ctx, squad), "all of them still hunt");
		}

		// The coordinator is saved with the level and there is only one of it.
		void SavedSquadKeepsRoles(Ctx& ctx)
		{
			Squad squad = StartSquadFight(ctx, 5, "npc_guard");
			squad.WatchUntil(ctx, [&] { return squad.Has(CombatRole::Push); }, 15.0f);

			std::map<std::string, CombatRole> before;
			for (const CombatMember& member : NpcCombatCoordinator::Get()->GetSquads()[0].members) before[member.report.npcId] = member.order.role;

			SaveAndLoadCoordinator(ctx);
			ctx.Step();
			int same = 0;
			const std::vector<CombatSquad>& squads = NpcCombatCoordinator::Get()->GetSquads();
			ctx.Check(squads.size() == 1 && squads[0].members.size() == before.size(), "with the same squad (%d of %d guards)", squads.empty() ? 0 : (int)squads[0].members.size(), (int)before.size());
			if (squads.empty()) return;
			for (const CombatMember& member : squads[0].members) same += before.count(member.report.npcId) && before[member.report.npcId] == member.order.role;
			ctx.Check(same >= (int)before.size() - 1, "they keep their roles (%d of %d)", same, (int)before.size());

			const int shots = squad.Shots();
			squad.WatchFor(ctx, 8.0f);
			ctx.Check(squad.Shots() > shots, "and go on with the fight");

			int coordinators = 0;
			for (LevelObject* object : Level::Current->LevelObjects) coordinators += dynamic_cast<NpcCombatCoordinator*>(object) != nullptr;
			ctx.Check(coordinators == 1, "there is one coordinator (%d)", coordinators);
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
		Register({ "npc_hiding_trespasser_is_hunted", "npc", "GameData/maps/aitest.bsp", HidingTrespasserIsHunted, 240.0f });
		Register({ "npc_trespasser_is_told_to_leave", "npc", "GameData/maps/aitest.bsp", TrespasserIsToldToLeave, 240.0f });
		Register({ "npc_civilian_asks_trespasser_to_leave", "npc", "GameData/maps/aitest.bsp", CivilianAsksTrespasserToLeave, 240.0f });
		Register({ "npc_civilian_reports_trespasser", "npc", "GameData/maps/aitest.bsp", CivilianReportsTrespasser, 240.0f });
		Register({ "npc_trespass_is_nothing_to_civilian", "npc", "GameData/maps/aitest.bsp", TrespassIsNothingToCivilian, 240.0f });
		Register({ "npc_guard_looks_at_crouched", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CrouchedPlayerIsLookedAt(ctx, "npc_guard"); }, 240.0f });
		Register({ "npc_civilian_looks_at_crouched", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CrouchedPlayerIsLookedAt(ctx, "npc_civilian"); }, 240.0f });
		Register({ "npc_watched_player_is_recognised_sooner", "npc", "GameData/maps/aitest.bsp", WatchedPlayerIsRecognisedSooner, 240.0f });
		Register({ "npc_half_noticed_player_is_checked", "npc", "GameData/maps/aitest.bsp", HalfNoticedPlayerIsChecked, 240.0f });
		Register({ "npc_barely_noticed_player_is_ignored", "npc", "GameData/maps/aitest.bsp", BarelyNoticedPlayerIsIgnored, 240.0f });
		Register({ "npc_player_who_stops_in_sight_is_not_checked", "npc", "GameData/maps/aitest.bsp", PlayerWhoStopsInSightIsNotChecked, 240.0f });
		Register({ "npc_innocent_suspect_is_seen_again", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { SuspectIsSeenAgain(ctx, false); }, 240.0f });
		Register({ "npc_trespassing_suspect_is_seen_again", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { SuspectIsSeenAgain(ctx, true); }, 240.0f });
		Register({ "npc_crouched_player_slips_away", "npc", "GameData/maps/aitest.bsp", CrouchedPlayerSlipsAway, 240.0f });
		Register({ "npc_crouching_player_is_approached", "npc", "GameData/maps/aitest.bsp", CrouchingPlayerIsApproached, 240.0f });
		Register({ "npc_one_guard_goes", "npc", "GameData/maps/aitest.bsp", OneGuardGoes, 240.0f });
		Register({ "npc_guard_goes_for_civilian", "npc", "GameData/maps/aitest.bsp", GuardGoesForCivilian, 240.0f });
		Register({ "npc_civilian_alone_goes", "npc", "GameData/maps/aitest.bsp", CivilianAloneGoes, 240.0f });
		Register({ "npc_civilian_finds_suspect", "npc", "GameData/maps/aitest.bsp", CivilianFindsSuspect, 240.0f });
		Register({ "npc_guard_takes_over", "npc", "GameData/maps/aitest.bsp", GuardTakesOver, 240.0f });
		Register({ "npc_checked_place_is_occupied", "npc", "GameData/maps/aitest.bsp", CheckedPlaceIsOccupied, 240.0f });
		Register({ "npc_busy_guard_is_passed_over", "npc", "GameData/maps/aitest.bsp", BusyGuardIsPassedOver, 240.0f });
		Register({ "npc_wall_makes_noise_quieter", "npc", "GameData/maps/aitest.bsp", WallMakesNoiseQuieter, 240.0f });
		Register({ "npc_shooter_is_attacked", "npc", "GameData/maps/aitest.bsp", ShooterIsAttacked, 240.0f });
		Register({ "npc_guard_fights", "npc", "GameData/maps/aitest.bsp", GuardFights, 240.0f });
		Register({ "npc_melee_guard_fights", "npc", "GameData/maps/aitest.bsp", MeleeGuardFights, 240.0f });
		Register({ "npc_hybrid_guard_fights", "npc", "GameData/maps/aitest.bsp", HybridGuardFights, 240.0f });
		Register({ "npc_melee_guard_swings", "npc", "GameData/maps/aitest.bsp", MeleeGuardSwings, 240.0f });
		Register({ "npc_hybrid_guard_changes_weapon", "npc", "GameData/maps/aitest.bsp", HybridGuardChangesWeapon, 240.0f });
		Register({ "npc_swing_can_be_dodged", "npc", "GameData/maps/aitest.bsp", SwingCanBeDodged, 240.0f });
		Register({ "npc_blow_stuns", "npc", "GameData/maps/aitest.bsp", BlowStuns, 240.0f });
		Register({ "npc_swordsman_blocks", "npc", "GameData/maps/aitest.bsp", SwordsmanBlocks, 240.0f });
		Register({ "npc_saved_hybrid_keeps_weapon", "npc", "GameData/maps/aitest.bsp", SavedHybridKeepsWeapon, 240.0f });
		Register({ "npc_civilian_does_not_shoot", "npc", "GameData/maps/aitest.bsp", CivilianDoesNotShoot, 240.0f });
		Register({ "npc_squad_fights", "npc", "GameData/maps/aitest.bsp", SquadFights, 240.0f });
		Register({ "npc_squad_loses_player", "npc", "GameData/maps/aitest.bsp", SquadLosesPlayer, 240.0f });
		Register({ "npc_hunt_covers_ground", "npc", "GameData/maps/aitest.bsp", HuntCoversGround, 240.0f });
		Register({ "npc_hunter_finds_player", "npc", "GameData/maps/aitest.bsp", HunterFindsPlayer, 240.0f });
		Register({ "npc_hidden_player_two_guards", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { HiddenPlayerIsLookedFor(ctx, 2); }, 240.0f });
		Register({ "npc_grid_knows_the_doors", "npc", "GameData/maps/aitest.bsp", GridKnowsTheDoors, 240.0f });
		Register({ "npc_grid_knows_the_doors_night", "npc", "GameData/maps/night.bsp", GridKnowsTheDoors, 240.0f });
		Register({ "npc_grid_knows_the_doors_proto2", "npc", "GameData/maps/proto2.bsp", GridKnowsTheDoors, 240.0f });
		Register({ "npc_grid_knows_the_doors_lvl2", "npc", "GameData/maps/lvl2.bsp", GridKnowsTheDoors, 240.0f });
		Register({ "npc_lost_player_is_followed", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { LostPlayerIsFollowed(ctx, 10.0f); }, 240.0f });
		Register({ "npc_lost_player_is_followed_far", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { LostPlayerIsFollowed(ctx, 30.0f); }, 240.0f });
		Register({ "npc_big_squad_searches", "npc", "GameData/maps/aitest.bsp", BigSquadSearches, 240.0f });
		Register({ "npc_search_presses_on", "npc", "GameData/maps/aitest.bsp", SearchPressesOn, 240.0f });
		Register({ "npc_hunters_go_to_last_seen_place", "npc", "GameData/maps/aitest.bsp", HuntersGoToLastSeenPlace, 240.0f });
		Register({ "npc_hidden_player_four_guards", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { HiddenPlayerIsLookedFor(ctx, 4); }, 240.0f });
		Register({ "npc_hunters_hear_shot", "npc", "GameData/maps/aitest.bsp", HuntersHearShot, 240.0f });
		Register({ "npc_saved_hunt_goes_on", "npc", "GameData/maps/aitest.bsp", SavedHuntGoesOn, 240.0f });
		Register({ "npc_swordsmen_take_turns", "npc", "GameData/maps/aitest.bsp", SwordsmenTakeTurns, 240.0f });
		Register({ "npc_guard_ducks", "npc", "GameData/maps/aitest.bsp", GuardDucks, 240.0f });
		Register({ "npc_player_out_of_reach", "npc", "GameData/maps/aitest.bsp", PlayerOutOfReach, 240.0f });
		Register({ "npc_blocked_guard_walks_up", "npc", "GameData/maps/aitest.bsp", BlockedGuardWalksUp, 240.0f });
		Register({ "npc_saved_squad_keeps_roles", "npc", "GameData/maps/aitest.bsp", SavedSquadKeepsRoles, 240.0f });
		Register({ "npc_shot_is_investigated", "npc", "GameData/maps/aitest.bsp", ShotIsInvestigated });
		Register({ "npc_shot_brings_all_guards", "npc", "GameData/maps/aitest.bsp", ShotBringsAllGuards, 240.0f });
		Register({ "npc_placed_angle_is_kept", "npc", "GameData/maps/aitest.bsp", PlacedAngleIsKept, 240.0f });
		Register({ "npc_guard_finds_body", "npc", "GameData/maps/aitest.bsp", GuardFindsBody, 240.0f });
		Register({ "npc_civilian_reports_body", "npc", "GameData/maps/aitest.bsp", CivilianReportsBody, 240.0f });
		Register({ "npc_witness_tells_guard", "npc", "GameData/maps/aitest.bsp", WitnessTellsGuard, 240.0f });
		Register({ "npc_witness_alone_flees", "npc", "GameData/maps/aitest.bsp", WitnessAloneFlees, 240.0f });
		Register({ "npc_witness_is_silenced", "npc", "GameData/maps/aitest.bsp", WitnessIsSilenced, 240.0f });
		Register({ "npc_heard_shot_is_no_witness", "npc", "GameData/maps/aitest.bsp", HeardShotIsNoWitness, 240.0f });
		Register({ "npc_witness_tells_guard_next_to_him", "npc", "GameData/maps/aitest.bsp", WitnessTellsGuardNextToHim, 240.0f });
		Register({ "npc_old_news_is_not_told", "npc", "GameData/maps/aitest.bsp", OldNewsIsNotTold, 240.0f });
		Register({ "npc_second_witness_gives_up", "npc", "GameData/maps/aitest.bsp", SecondWitnessGivesUp, 240.0f });
		Register({ "npc_saved_witness_tells_guard", "npc", "GameData/maps/aitest.bsp", SavedWitnessTellsGuard, 240.0f });
		Register({ "npc_shot_panics_civilian", "npc", "GameData/maps/aitest.bsp", ShotPanicsCivilian, 240.0f });
		Register({ "npc_scream_is_heard", "npc", "GameData/maps/aitest.bsp", ScreamIsHeard, 240.0f });
		Register({ "npc_panic_is_caught_by_sight", "npc", "GameData/maps/aitest.bsp", PanicIsCaughtBySight, 240.0f });
		Register({ "npc_crowd_panics", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CrowdPanics(ctx, 16); }, 240.0f });
		Register({ "npc_big_crowd_panics", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CrowdPanics(ctx, 60); }, 240.0f });
		Register({ "npc_panicked_civilian_does_not_pass_danger", "npc", "GameData/maps/aitest.bsp", PanickedCivilianDoesNotPassDanger, 240.0f });
		Register({ "npc_hiding_civilian_tells_guard", "npc", "GameData/maps/aitest.bsp", HidingCivilianTellsGuard, 240.0f });
		Register({ "npc_aiming_at_civilian_panics_him", "npc", "GameData/maps/aitest.bsp", AimingAtCivilianPanicsHim, 240.0f });
		Register({ "npc_fight_panics_civilians", "npc", "GameData/maps/aitest.bsp", FightPanicsCivilians, 240.0f });
		Register({ "npc_explosion_is_heard", "npc", "GameData/maps/aitest.bsp", ExplosionIsHeard, 240.0f });
		Register({ "npc_sitting_civilian_panics", "npc", "GameData/maps/aitest.bsp", SittingCivilianPanics, 240.0f });
		Register({ "npc_saved_panic_goes_on", "npc", "GameData/maps/aitest.bsp", SavedPanicGoesOn, 240.0f });
		Register({ "npc_saved_sitting_stays", "npc", "GameData/maps/aitest.bsp", SavedSittingStays, 240.0f });
		Register({ "npc_patrol_is_walked", "npc", "GameData/maps/aitest.bsp", PatrolIsWalked, 240.0f });
		Register({ "npc_sitting_guard_stands_up_first", "npc", "GameData/maps/aitest.bsp", SittingGuardStandsUpFirst, 240.0f });
		Register({ "npc_trespasser_during_investigation", "npc", "GameData/maps/aitest.bsp", TrespasserDuringInvestigation, 240.0f });
		Register({ "npc_remembered_bandit_is_no_excuse", "npc", "GameData/maps/aitest.bsp", RememberedBanditIsNoExcuse, 240.0f });
		Register({ "npc_target_disappears", "npc", "GameData/maps/aitest.bsp", TargetDisappears, 240.0f });
		Register({ "npc_stunned_colleague_gets_help", "npc", "GameData/maps/aitest.bsp", StunnedColleagueGetsHelp, 240.0f });
		Register({ "npc_called_guard_comes", "npc", "GameData/maps/aitest.bsp", CalledGuardComes, 240.0f });
		Register({ "npc_call_through_wall", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CallThroughWall(ctx, 3.0f, 7.5f, true); }, 240.0f });
		Register({ "npc_call_through_wall_far", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CallThroughWall(ctx, 9.0f, 18.0f, false); }, 240.0f });
		Register({ "npc_sharing_takes_a_moment", "npc", "GameData/maps/aitest.bsp", SharingTakesAMoment, 240.0f });
		Register({ "npc_quick_kill_tells_nobody", "npc", "GameData/maps/aitest.bsp", QuickKillTellsNobody, 240.0f });
		Register({ "npc_warning_calls_nobody", "npc", "GameData/maps/aitest.bsp", WarningCallsNobody, 240.0f });
		Register({ "npc_told_guard_does_not_call", "npc", "GameData/maps/aitest.bsp", ToldGuardDoesNotCall, 240.0f });
		Register({ "npc_trespass_news_is_shared", "npc", "GameData/maps/aitest.bsp", TrespassNewsIsShared, 240.0f });
		Register({ "npc_saved_fight_goes_on", "npc", "GameData/maps/aitest.bsp", SavedFightGoesOn, 240.0f });
		Register({ "npc_map_two_roofs", "npc", "GameData/maps/two_roofs/two_roofs_v2.bsp", MapLeftAlone });
	}
}

#endif
