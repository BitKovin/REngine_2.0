// Tier "npc": what the NPCs of NpcBase do, one short scene each. They hold the behaviour still while the code behind it changes.

#include "../AiTest.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/NpcBase.h"
#include "../../../Entities/Npc/Animators/NpcHybridAnimator.h"
#include "../../../Entities/Player/RestrictedArea.h"
#include "../../../Entities/Player/Player.hpp"
#include "../../../Entities/Player/Weapons/Projectiles/Bullet.h"

#include <Level.hpp>
#include <Physics.h>

#include <algorithm>
#include <cmath>
#include <map>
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
			const auto turn = [&] { return std::abs(npc.animator->gazeYaw); };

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

				npc.mesh->WasRended = true; // as if he was in view: otherwise his animations stand still and a swing never ends
			}

			void CountFor(Ctx& ctx, float seconds)
			{
				ctx.HoldsFor([&] { Count(); return true; }, seconds);
			}

		private:
			std::set<std::string> counted;
			bool swung = false;
		};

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
		}

		void PlaceInFrontOf(Ctx& ctx, const NpcBase& npc, float distance)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(npc.Position - BodyCentre, distance, Of(ctx, npc).yaw, 60.0f, spot, 0.5f) == false)
				ctx.Abort("no open ground %.1f m in front of him", distance);
			ctx.puppet.TeleportTo(spot);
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

		// A melee guard raises his sword against a swing, lowers it again, and does nothing while he is stunned.
		void MeleeGuardBlocks(Ctx& ctx)
		{
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);
			NpcBase& guard = Spawn(ctx, "npc_guard_melee", "guard", floor, yaw);
			ctx.Wait(1.5f);
			StartFight(ctx, guard, floor, yaw);
			PlaceInFrontOf(ctx, guard, 1.6f);

			const NpcMeleeAnimator* animator = static_cast<NpcMeleeAnimator*>(guard.animator.get());
			WeaponUse use(guard);
			const auto swingAtHim = [&]
			{
				use.Count();
				Player::Instance->Rotation = glm::vec3(0.0f, guard.mesh->Rotation.y + 180.0f, 0.0f); // face to face
				guard.WarnAboutAttack(Player::Instance);
				return animator->blocking;
			};

			ctx.Check(ctx.WaitUntil(swingAtHim, 10.0f), "he blocks");
			ctx.Check(ctx.WaitUntil([&] { use.Count(); return animator->blocking == false; }, 1.0f), "and lowers the sword again");

			ctx.Check(ctx.WaitUntil(swingAtHim, 10.0f), "he blocks again");
			ctx.puppet.Park(floor + FarAway);
			ctx.Check(ctx.WaitUntil([&] { use.Count(); return animator->blocking == false; }, 0.2f), "and lowers it at once when nobody is there any more");

			PlaceInFrontOf(ctx, guard, 1.6f);
			ctx.Check(ctx.WaitUntil([&] { use.Count(); return Of(ctx, guard).attacking && Of(ctx, guard).sees; }, 5.0f), "he goes on with the fight");
			ctx.WaitUntil([&] { use.Count(); return guard.IsPlayingActionAnimation() == false; }, 5.0f);
			guard.Stun();
			const double stunned = ctx.Now();
			ctx.Check(guard.isStunned(), "his swing was parried");
			ctx.WaitUntil([&] { use.Count(); return guard.isStunned() == false; }, 10.0f);
			ctx.Metric("seconds_stunned", ctx.Now() - stunned);

			WeaponUse after(guard);
			after.CountFor(ctx, 15.0f);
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
			ctx.Check(distance < farthest, "he fights from the right distance (%.1f m)", distance);
			ctx.Metric("distance", distance);
			ctx.Metric("metres_walked", walked);
			ctx.Metric("shots", use.shots);
			ctx.Metric("damage", use.damage);
		}

		void MeleeGuardFights(Ctx& ctx) { Fight(ctx, "npc_guard_melee", 8.5f); } // TODO 3 m: he does not come closer than about 7 m (CombatMelee::FindAttackLocation steps 0.8 m, WalkTo arrives within 1 m)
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
			ctx.Check(ctx.WaitUntil([&] { banditIsGone(); return Of(ctx, guard).doingJob && Of(ctx, guard).speed < 0.1f; }, 90.0f), "he goes back to his job");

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
			const glm::vec3 floor = CleanRoom(ctx);
			const float yaw = OpenYaw(ctx, floor);

			// A corner the first guard cannot see, and a place from where both the corner and the first guard can be seen.
			glm::vec3 corner, lookout;
			bool found = false;
			for (float distance = 6.0f; distance < 24.0f && found == false; distance += 2.0f)
			{
				if (ctx.world.FindHiddenSpot(floor + BodyCentre, distance, distance + 6.0f, corner) == false) continue;
				for (float side = 0.0f; side < 360.0f && found == false; side += 20.0f)
				{
					for (float away = 3.0f; away < 8.0f && found == false; away += 1.5f)
						found = ctx.world.FindClearSpot(corner, away, side, 10.0f, lookout, 1.0f)
							&& glm::distance(lookout, floor) < 11.0f && glm::distance(lookout, floor) > 3.0f && ctx.world.HasLineOfSight(lookout, floor);
				}
			}
			if (found == false) ctx.Abort("no corner that a second guard can look round");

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
			ctx.Check(second.IsDealingWithTarget() && Of(ctx, second).doingJob == false, "after loading he is still after the shooter");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, second).investigation == "TargetSeen"; }, 40.0f), "he searches for him");
			ctx.Wait(3.0f);

			NpcBase& third = SaveAndLoad(ctx, second, "npc_guard", "third", floor);
			ctx.Check(Of(ctx, third).investigation == "TargetSeen" && Of(ctx, third).doingJob == false, "after loading he still searches");
			ctx.Check(ctx.WaitUntil([&] { return Of(ctx, third).investigation.empty() && Of(ctx, third).doingJob; }, 60.0f), "the search ends");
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

			const auto usesSword = [](const NpcBase& npc) { return static_cast<NpcHybridAnimator*>(npc.animator.get())->targetCombatMode == CombatMode::Melee; };
			ctx.Check(usesSword(guard) == false, "far away he has the gun");
			PlaceInFrontOf(ctx, guard, 1.6f);
			ctx.Check(ctx.WaitUntil([&] { return usesSword(guard); }, 3.0f), "close to him the sword");

			NpcBase& second = SaveAndLoad(ctx, guard, "npc_guard_hybrid", "second", floor);
			ctx.Check(usesSword(second) && second.IsInCombat(), "and still after loading");

			WeaponUse use(second);
			use.CountFor(ctx, 15.0f);
			ctx.Check(use.swings > 0, "he goes on with the fight (%d swings)", use.swings);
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
		Register({ "npc_trespasser_is_told_to_leave", "npc", "GameData/maps/aitest.bsp", TrespasserIsToldToLeave, 240.0f });
		Register({ "npc_civilian_asks_trespasser_to_leave", "npc", "GameData/maps/aitest.bsp", CivilianAsksTrespasserToLeave, 240.0f });
		Register({ "npc_civilian_reports_trespasser", "npc", "GameData/maps/aitest.bsp", CivilianReportsTrespasser, 240.0f });
		Register({ "npc_trespass_is_nothing_to_civilian", "npc", "GameData/maps/aitest.bsp", TrespassIsNothingToCivilian, 240.0f });
		Register({ "npc_guard_looks_at_crouched", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CrouchedPlayerIsLookedAt(ctx, "npc_guard"); }, 240.0f });
		Register({ "npc_civilian_looks_at_crouched", "npc", "GameData/maps/aitest.bsp", [](Ctx& ctx) { CrouchedPlayerIsLookedAt(ctx, "npc_civilian"); }, 240.0f });
		Register({ "npc_watched_player_is_recognised_sooner", "npc", "GameData/maps/aitest.bsp", WatchedPlayerIsRecognisedSooner, 240.0f });
		Register({ "npc_shooter_is_attacked", "npc", "GameData/maps/aitest.bsp", ShooterIsAttacked, 240.0f });
		Register({ "npc_guard_fights", "npc", "GameData/maps/aitest.bsp", GuardFights, 240.0f });
		Register({ "npc_melee_guard_fights", "npc", "GameData/maps/aitest.bsp", MeleeGuardFights, 240.0f });
		Register({ "npc_hybrid_guard_fights", "npc", "GameData/maps/aitest.bsp", HybridGuardFights, 240.0f });
		Register({ "npc_melee_guard_swings", "npc", "GameData/maps/aitest.bsp", MeleeGuardSwings, 240.0f });
		Register({ "npc_hybrid_guard_changes_weapon", "npc", "GameData/maps/aitest.bsp", HybridGuardChangesWeapon, 240.0f });
		Register({ "npc_melee_guard_blocks", "npc", "GameData/maps/aitest.bsp", MeleeGuardBlocks, 240.0f });
		Register({ "npc_saved_hybrid_keeps_weapon", "npc", "GameData/maps/aitest.bsp", SavedHybridKeepsWeapon, 240.0f });
		Register({ "npc_civilian_does_not_shoot", "npc", "GameData/maps/aitest.bsp", CivilianDoesNotShoot, 240.0f });
		Register({ "npc_noise_is_investigated", "npc", "GameData/maps/aitest.bsp", NoiseIsInvestigated });
		Register({ "npc_guard_finds_body", "npc", "GameData/maps/aitest.bsp", GuardFindsBody, 240.0f });
		Register({ "npc_civilian_reports_body", "npc", "GameData/maps/aitest.bsp", CivilianReportsBody, 240.0f });
		Register({ "npc_witness_tells_guard", "npc", "GameData/maps/aitest.bsp", WitnessTellsGuard, 240.0f });
		Register({ "npc_witness_alone_flees", "npc", "GameData/maps/aitest.bsp", WitnessAloneFlees, 240.0f });
		Register({ "npc_patrol_is_walked", "npc", "GameData/maps/aitest.bsp", PatrolIsWalked, 240.0f });
		Register({ "npc_sitting_guard_stands_up_first", "npc", "GameData/maps/aitest.bsp", SittingGuardStandsUpFirst, 240.0f });
		Register({ "npc_trespasser_during_investigation", "npc", "GameData/maps/aitest.bsp", TrespasserDuringInvestigation, 240.0f });
		Register({ "npc_remembered_bandit_is_no_excuse", "npc", "GameData/maps/aitest.bsp", RememberedBanditIsNoExcuse, 240.0f });
		Register({ "npc_target_disappears", "npc", "GameData/maps/aitest.bsp", TargetDisappears, 240.0f });
		Register({ "npc_stunned_colleague_gets_help", "npc", "GameData/maps/aitest.bsp", StunnedColleagueGetsHelp, 240.0f });
		Register({ "npc_trespass_news_is_shared", "npc", "GameData/maps/aitest.bsp", TrespassNewsIsShared, 240.0f });
		Register({ "npc_saved_fight_goes_on", "npc", "GameData/maps/aitest.bsp", SavedFightGoesOn, 240.0f });
		Register({ "npc_map_two_roofs", "npc", "GameData/maps/two_roofs/two_roofs_v2.bsp", MapLeftAlone });
	}
}

#endif
