// Tier "civilians": the civilians and the VIP (NPC_AI_DESIGN.md §14, Phase H). What frightens a civilian and by how much (the fixed
// fear rules), what each degree of fear does (uneasy, scared, panic, cower), who is a witness and how a witness tells a guard in
// person (both stand, the guard learns what was seen and where, never where the culprit is now, nothing is told when the witness
// is killed first), what a spared NPC does later, and a VIP with its bodyguards (the formation, the evacuation to a safe room,
// the search for a VIP that is missing). The invariant of the tier (no knowledge without perception) is checked by the runner.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/Brain/NpcSounds.h"
#include "../../../Entities/Npc/SafeRoom.h"
#include "../../../Entities/Npc/Spatial/PostQuery.h"
#include "../../../Entities/Player/Player.hpp"

#include <AiPerception/AiPerceptionSystem.h>
#include <Physics.h>
#include <Navigation/NavGrid.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace AiTest
{
	namespace
	{
		using Kit::CentreOffset;
		using Kit::FloorOf;
		using Kit::Flat;

		// A civilian-kind NPC of a profile, with the squad and the start task the map keys would give it.
		Npc& Spawn(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const char* profile, const char* squad = "", const std::string& task = "")
		{
			std::map<std::string, std::string> keys;
			keys["profile"] = profile;
			if (squad[0] != '\0')
				keys["squad"] = squad;
			if (task.empty() == false)
				keys["target"] = task;

			Npc* npc = dynamic_cast<Npc*>(ctx.world.SpawnNpc("npc", name, floor + CentreOffset, yaw, keys));
			if (npc == nullptr)
				ctx.Abort("could not spawn the npc %s", name);
			return *npc;
		}

		// An empty level. The puppet is moved away before anybody is there to see where it started.
		glm::vec3 Room(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(floor + Kit::FarAway); // at once, and unarmed: what it looks like at the first step frightens nobody
			ctx.puppet.SetLoadout(Loadout::Unarmed);
			return floor;
		}

		// A floor point `distance` from `from` toward `yaw` (within `tolerance` degrees) where a body lying there is in plain view of an eye
		// at `from` (a low wall hides a body that an eye-high line of sight clears).
		bool FindBodySpot(Ctx& ctx, const glm::vec3& from, float distance, float yaw, float tolerance, glm::vec3& floorOut)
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

		float Yaw(const glm::vec3& from, const glm::vec3& to)
		{
			return World::YawDegrees(glm::vec3(to.x - from.x, 0.0f, to.z - from.z));
		}

		// The puppet looks from `from` toward `to` (the way its aim points).
		void Aim(Ctx& ctx, const glm::vec3& from, const glm::vec3& to)
		{
			if (Player* player = ctx.puppet.GetPlayer())
				player->cameraRotation.y = Yaw(from, to);
		}

		// Violence the player's hands do without a sound (a blade): what a witness sees. A shot is ctx.puppet.Shoot().
		void Strike(Ctx& ctx)
		{
			ctx.puppet.GetPlayer()->violanceCrimeActiveDelay.AddDelay(6.0f);
		}

		// Kills an NPC the way a hit of the player does.
		void Slay(Ctx& ctx, Npc& npc)
		{
			npc.OnDamage(npc.Health + 1000.0f, ctx.puppet.GetPlayer(), nullptr);
		}

		int Barks(const std::string& bark, const std::string& npcId)
		{
			int count = 0;
			for (const NpcDirector::BarkEntry& entry : NpcDirector::Get()->BarkLog())
			{
				if (entry.bark == bark && entry.npcId == npcId) ++count;
			}
			return count;
		}

		std::string Skill(const Npc& npc)
		{
			return npc.CurrentSkillId();
		}

		// The Told records an NPC holds (what it was told by somebody who met it).
		int ToldRecords(const Npc& npc)
		{
			int count = 0;
			for (const NpcRecord& record : npc.GetMind().memory.Records())
			{
				if (record.source == NpcRecordSource::Told) ++count;
			}
			return count;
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
			Npc* civilian = nullptr;
			Npc* guard = nullptr;
			Npc* victim = nullptr;      // when asked for: a guard standing in the civilian's view, to be killed
		};

		Scene Stage(Ctx& ctx, float guardDistance, float guardAngle, float puppetDistance, float puppetAngle, bool withVictim = false)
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

			scene.civilian = &Spawn(ctx, "civilian", scene.floor, scene.yaw, "civilian");
			scene.guard = &Spawn(ctx, "guard", scene.guardFloor, Yaw(scene.floor, scene.guardFloor), "guard");

			ctx.Wait(3.0f);

			// The victim comes after the others, and the player is far away: a body made of it is where it fell.
			if (withVictim)
			{
				glm::vec3 bodySpot;
				if (FindBodySpot(ctx, scene.floor, 5.0f, scene.yaw, 30.0f, bodySpot) == false)
					ctx.Abort("no place 5 m ahead of the civilian where a body lies in plain view");
				scene.victim = &Spawn(ctx, "victim", bodySpot, 0.0f, "guard");
			}

			ctx.Wait(1.0f);

			// A guard is made out by its uniform from where it stands in view (15.1): nobody told the civilian where it is.
			ctx.Check(scene.civilian->GetMind().NearestAuthority(scene.civilian->Position, Time::GameTime) != nullptr,
				"the civilian knows where the guard is (%.0f m away)", Flat(scene.floor, scene.guardFloor));
			return scene;
		}

		// The player is where the stage says, in view of the civilian.
		void Appear(Ctx& ctx, const Scene& scene)
		{
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(scene.puppetFloor);
			ctx.puppet.Hold(Posture::Still);
			Aim(ctx, scene.puppetFloor, scene.floor);
		}

		// The two stand and talk: for how long both of them were in the talking state, and how fast they moved meanwhile.
		struct Talk
		{
			double began = -1.0;
			double ended = -1.0;
			float fastest = 0.0f;
			bool both = false;

			void Observe(Ctx& ctx, const Npc& teller, const Npc& listener)
			{
				const bool now = teller.GetMind().Talking(Time::GameTime) && listener.GetMind().Talking(Time::GameTime);
				if (now == false) return;

				if (began < 0.0) began = ctx.Now();
				ended = ctx.Now();
				both = true;

				// The first moments are the last steps of the one that was running.
				if (ctx.Now() - began < 0.5) return;

				for (const Npc* npc : { &teller, &listener })
				{
					if (const Snapshot* snapshot = ctx.probe.Find(npc->Name))
						fastest = std::max(fastest, snapshot->speed);
				}
			}

			double Seconds() const { return began < 0.0 ? 0.0 : ended - began; }
		};

		// ── The fixed fear rules (§14.1) ─────────────────────────────────────────────────────────────────────────────

		// A gunshot within 25 m is +0.6, one farther off is heard and frightens nobody; the civilian that is scared backs away from it.
		void FearGunshot(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Npc& civilian = Spawn(ctx, "civilian", floor, 0.0f, "civilian");
			ctx.Wait(2.0f);
			civilian.TestMind().fear = 0.0f; // what it may have made out of the player at the very first step is not what is measured

			const NpcFearRules& rules = civilian.GetProfile().fear;

			glm::vec3 near, far;
			if (ctx.world.FindClearSpot(floor, rules.alarmRange * 0.5f, 0.0f, 180.0f, near, 2.0f) == false)
				ctx.Abort("no open ground %.0f m from the civilian", rules.alarmRange * 0.5f);
			if (ctx.world.FindHiddenSpot(civilian.Position, rules.alarmRange + 4.0f, rules.alarmRange + 12.0f, far) == false)
				ctx.Abort("no place %.0f to %.0f m from the civilian", rules.alarmRange + 4.0f, rules.alarmRange + 12.0f);

			const float before = civilian.GetMind().fear;
			const double farShot = ctx.Now();
			NpcSounds::Emit(NpcSoundType::Gunshot, far, "shooter_far");
			ctx.Wait(0.6f);

			const float farGain = civilian.GetMind().fear - before;
			ctx.Metric("fear_gain_far", farGain);
			ctx.Check(civilian.GetMind().memory.Find("sound:gunshot:shooter_far", NpcRecordKind::Event) != nullptr, "the far shot (%.0f m) is heard", Flat(floor, far));

			// The place a sound is heard from is blurred by how far it came: the rule is about where it was heard.
			const NpcRecord* heard = civilian.GetMind().memory.Find("sound:gunshot:shooter_far", NpcRecordKind::Event);
			const bool inRange = heard != nullptr && Flat(heard->position, civilian.Position) <= rules.alarmRange;
			ctx.Check(std::abs(farGain - (inRange ? rules.alarmSound : 0.0f)) < 0.05f, "but it frightens only when it is heard within %.0f m: fear %+.2f (heard %.0f m away)", rules.alarmRange, farGain,
				heard != nullptr ? Flat(heard->position, civilian.Position) : -1.0f);

			civilian.TestMind().fear = 0.0f; // what the far shot did is not what the near one adds to
			const float nearBefore = civilian.GetMind().fear;
			NpcSounds::Emit(NpcSoundType::Gunshot, near, "shooter_near");
			ctx.Wait(0.6f);

			const float gain = civilian.GetMind().fear - nearBefore;
			ctx.Metric("fear_gain_near", gain);
			ctx.Check(std::abs(gain - rules.alarmSound) < 0.03f, "a shot %.0f m away is +%.2f fear (%+.2f)", Flat(floor, near), rules.alarmSound, gain);
			ctx.Check(civilian.GetMind().Morale() == NpcMorale::Shaken, "which is scared, not yet panic (fear %.2f)", civilian.GetMind().fear);

			const bool away = ctx.WaitUntil([&] { return Skill(civilian) == "afraid"; }, 1.0f);
			ctx.Check(away, "and it gives ground (skill %s)", Skill(civilian).c_str());
			ctx.Check(civilian.GetMind().ReportDue() == false, "a shot it only heard makes it no witness");
			(void)farShot;
		}

		// A stranger with a weapon drawn in view: +0.4 once, +0.1 a second while it stays; no crime, so no witness and no culprit.
		void FearWeaponDrawn(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 5.0f, 30.0f);
			Npc& civilian = *scene.civilian;
			const NpcFearRules& rules = civilian.GetProfile().fear;

			Appear(ctx, scene);
			Aim(ctx, scene.floor, scene.puppetFloor); // looking away: nothing is aimed at it

			const double seen = ctx.Now();
			float early = -1.0f;
			bool afraid = false;
			while (ctx.Now() - seen < 3.0)
			{
				ctx.Step();
				if (early < 0.0f && civilian.GetMind().fear > 0.0f) early = civilian.GetMind().fear;
				afraid |= Skill(civilian) == "afraid";
			}

			const float expected = rules.weaponDrawn + rules.weaponDrawnRate * 3.0f;
			ctx.Metric("fear_first", early);
			ctx.Metric("fear_after_3_s", civilian.GetMind().fear);
			ctx.Check(early >= rules.weaponDrawn && early <= rules.weaponDrawn + 0.1f, "+%.1f once when it comes into view (%.2f at first)", rules.weaponDrawn, early);
			ctx.Check(std::abs(civilian.GetMind().fear - expected) < 0.12f, "and +%.1f a second while it stays: %.2f after 3 s (%.2f expected)", rules.weaponDrawnRate, civilian.GetMind().fear, expected);
			ctx.Check(afraid, "it is uneasy, then scared, and gives ground");
			ctx.Check(civilian.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr || civilian.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person)->detail != "hostile",
				"a stranger is no culprit: nothing hostile in its memory");
			ctx.Check(civilian.GetMind().ReportDue() == false, "and the civilian is no witness");
		}

		// A gun aimed at it from under 10 m: scared at once, hands up, and it backs away.
		void FearAimed(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 30.0f);
			Npc& civilian = *scene.civilian;
			const NpcFearRules& rules = civilian.GetProfile().fear;

			Appear(ctx, scene);
			const double at = ctx.Now();
			double scared = -1.0;
			bool handsUp = false;

			while (ctx.Now() - at < 4.0)
			{
				Aim(ctx, scene.puppetFloor, civilian.Position);
				ctx.Step();
				if (scared < 0.0 && civilian.GetMind().fear >= rules.aimed) scared = ctx.Now() - at;
				handsUp |= civilian.GetBody().Scared();
			}

			ctx.Metric("seconds_to_scared", scared);
			ctx.Check(scared >= 0.0 && scared <= 0.5, "scared at once: fear %.2f after %.2f s", civilian.GetMind().fear, scared);
			ctx.Check(handsUp, "hands up while the gun is on it");
			ctx.Check(Flat(civilian.Position, scene.puppetFloor) > Flat(scene.floor, scene.puppetFloor) + 1.5f, "and it backs away (%.1f m from the gun, was %.1f)",
				Flat(civilian.Position, scene.puppetFloor), Flat(scene.floor, scene.puppetFloor));

			// He lowers it: the hands come down.
			Aim(ctx, scene.puppetFloor, scene.floor + glm::vec3(0.0f, 0.0f, 0.0f));
			Aim(ctx, civilian.Position, scene.puppetFloor);
			ctx.Wait(1.0f);
			ctx.Check(civilian.GetBody().Scared() == false, "the hands come down when the gun is turned away");
		}

		// Violence seen (+1.0): panic. One scream, the culprit is known, and the civilian runs to a real place and stays out of sight.
		void FearViolencePanic(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 60.0f);
			Npc& civilian = *scene.civilian;
			const NpcMoraleTuning& morale = civilian.GetProfile().morale;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);

			const double at = ctx.Now();
			double broke = -1.0, fled = -1.0;
			float fastest = 0.0f;
			while (ctx.Now() - at < 3.0)
			{
				ctx.Step();
				if (broke < 0.0 && civilian.GetMind().Morale() == NpcMorale::Broken) broke = ctx.Now() - at;
				if (fled < 0.0 && Skill(civilian) == "flee") fled = ctx.Now() - at;
				if (const Snapshot* snapshot = ctx.probe.Find(civilian.Name)) fastest = std::max(fastest, snapshot->speed);
			}

			ctx.Metric("seconds_to_panic", broke);
			ctx.Metric("seconds_to_flee", fled);
			ctx.Metric("flee_speed", fastest);
			ctx.Check(broke >= 0.0 && broke <= 0.5, "violence seen is panic at once (%.2f s)", broke);
			ctx.Check(civilian.GetMind().fear >= morale.breakAt, "fear is %.2f", civilian.GetMind().fear);

			const NpcRecord* culprit = civilian.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(culprit != nullptr && culprit->detail == "hostile", "the culprit is known to it");
			ctx.Check(civilian.GetMind().ReportDue(), "and it is a witness");
			ctx.Check(Barks("scream", civilian.Id) == 1, "it screams once (%d)", Barks("scream", civilian.Id));
			ctx.Check(fled >= 0.0 && fled <= 0.8, "and it runs within %.2f s", fled);
			ctx.Check(fastest >= morale.fleeSpeed * 0.8f, "at %.1f m/s (the data says %.1f)", fastest, morale.fleeSpeed);

			// The culprit goes. The place it ran to is a real one, and out of his sight or far from where he was.
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);
			ctx.Wait(8.0f);
			ctx.Check(NavGrid::FindCell(civilian.Position, 2.0f) >= 0, "it ended on the navigation grid");
			const bool away = Flat(civilian.Position, scene.puppetFloor) >= morale.fleeMinDistance - 1.5f || ctx.world.HasLineOfSight(civilian.Position, scene.puppetFloor + CentreOffset) == false;
			ctx.Check(away, "out of his sight or %.0f m from where he stood (%.1f m)", morale.fleeMinDistance, Flat(civilian.Position, scene.puppetFloor));
			ctx.Check(Barks("scream", civilian.Id) == 1, "and it has screamed only once (%d)", Barks("scream", civilian.Id));
		}

		// A body seen: +0.8, a scream, and it keeps 10 m from it facing it. A drained one is +1.0: panic.
		void BodySeen(Ctx& ctx, NpcBodyCause cause)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 spot;
			if (FindBodySpot(ctx, floor, 5.0f, 0.0f, 180.0f, spot) == false)
				ctx.Abort("no place 5 m from the civilian where a body lies in plain view");

			Npc& civilian = Spawn(ctx, "civilian", floor, Yaw(floor, spot), "civilian");
			Npc& victim = Spawn(ctx, "victim", spot, 0.0f, "guard");
			ctx.Wait(2.0f);

			const NpcFearRules& rules = civilian.GetProfile().fear;
			const glm::vec3 body = victim.Position;
			victim.Kill(cause);

			const bool drained = cause == NpcBodyCause::Drained;
			const double at = ctx.Now();
			while (ctx.Now() - at < 6.0 && civilian.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) == nullptr)
				ctx.Step();
			ctx.Metric("seconds_to_find", ctx.Now() - at);

			const float expected = drained ? rules.bodyDrained : rules.body;
			const float fear = civilian.GetMind().fear;
			ctx.Metric("fear_body", fear);
			ctx.Check(fear >= std::min(1.0f, expected) - 0.03f && fear <= expected + 0.05f, "a %s body seen is +%.1f fear (%.2f)", drained ? "drained" : "dead", expected, fear);
			ctx.Check(civilian.GetMind().ReportDue(), "and it is a witness");
			if (drained == false)
				ctx.Check(Barks("body_dead", civilian.Id) == 1, "it cries out (%d)", Barks("body_dead", civilian.Id));

			ctx.Wait(8.0f);
			const float distance = Flat(civilian.Position, body);
			ctx.Metric("distance_from_body", distance);

			if (drained)
			{
				ctx.Check(civilian.GetMind().Morale() == NpcMorale::Broken || civilian.GetMind().fear >= civilian.GetProfile().morale.rallyAt, "it is in a panic (fear %.2f)", civilian.GetMind().fear);
				ctx.Check(Barks("scream", civilian.Id) == 1, "and screams (%d)", Barks("scream", civilian.Id));
				return;
			}

			ctx.Check(distance >= civilian.GetProfile().afraid.scaredDistance - 1.0f, "it keeps away from it: %.1f m (the data says %.0f)", distance, civilian.GetProfile().afraid.scaredDistance);
			ctx.Check(civilian.GetMind().Morale() != NpcMorale::Broken, "scared, not in a panic");
		}

		void FearBody(Ctx& ctx) { BodySeen(ctx, NpcBodyCause::Blade); }
		void FearBodyDrained(Ctx& ctx) { BodySeen(ctx, NpcBodyCause::Drained); }

		// Out cold is no scream: it tells a guard, it does not cry out.
		void FearBodyUnconscious(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 spot;
			if (FindBodySpot(ctx, floor, 5.0f, 0.0f, 180.0f, spot) == false)
				ctx.Abort("no place 5 m from the civilian where a body lies in plain view");

			Npc& civilian = Spawn(ctx, "civilian", floor, Yaw(floor, spot), "civilian");
			Npc& sleeper = Spawn(ctx, "sleeper", spot, 0.0f, "guard");
			ctx.Wait(2.0f);

			sleeper.KnockOut();
			ctx.WaitUntil([&] { return civilian.GetMind().memory.Find(sleeper.Id, NpcRecordKind::Body) != nullptr; }, 6.0f);
			ctx.Check(civilian.GetMind().memory.Find(sleeper.Id, NpcRecordKind::Body) != nullptr, "it found the one who lies out cold");
			ctx.Check(Barks("scream", civilian.Id) == 0 && Barks("body_dead", civilian.Id) == 0, "and does not cry out");
			ctx.Check(civilian.GetMind().ReportDue(), "but it has to tell a guard");
			ctx.Check(civilian.GetMind().fear >= civilian.GetProfile().fear.body - 0.03f, "and it is afraid (%.2f)", civilian.GetMind().fear);
		}


		// A scream carries 15 m and frightens by distance: panic close by, scared, uneasy, nothing at the edge; a guard is not frightened.
		void ScreamByDistance(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Npc& screamer = Spawn(ctx, "screamer", floor, 0.0f, "civilian");

			const float radius = NpcSituationTuning::Get().messages.shout.radius;
			const std::vector<float> distances = { 3.0f, 7.0f, 11.0f, 14.0f, 19.0f };

			std::vector<Npc*> listeners;
			std::vector<float> startDistance;
			for (size_t i = 0; i < distances.size(); ++i)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, distances[i], 72.0f * static_cast<float>(i), 180.0f, spot, 1.0f) == false)
					ctx.Abort("no open ground %.0f m from the screamer", distances[i]);

				const std::string name = "listener_" + std::to_string(i);
				listeners.push_back(&Spawn(ctx, name.c_str(), FloorOf(spot), Yaw(FloorOf(spot), floor), "civilian"));
				startDistance.push_back(Flat(FloorOf(spot), floor));
			}

			glm::vec3 guardSpot;
			if (ctx.world.FindClearSpot(floor, 5.0f, 200.0f, 90.0f, guardSpot, 1.0f) == false)
				ctx.Abort("no open ground 5 m from the screamer for a guard");
			Npc& guard = Spawn(ctx, "guard", FloorOf(guardSpot), Yaw(FloorOf(guardSpot), floor), "guard");

			ctx.Wait(2.0f);
			for (Npc* listener : listeners)
				listener->TestMind().fear = 0.0f;

			// It breaks: the scream goes out when its fear passes the break level.
			screamer.TestMind().fear = 1.0f;

			std::vector<float> gain(listeners.size(), -1.0f);
			std::vector<float> measured(listeners.size(), 0.0f);
			const double at = ctx.Now();
			while (ctx.Now() - at < 2.0)
			{
				ctx.Step();
				for (size_t i = 0; i < listeners.size(); ++i)
				{
					if (gain[i] < 0.0f && listeners[i]->GetMind().fear > 0.02f)
					{
						ctx.Info("listener %d (%.1f m) fear %.2f skill %s alert %d t %.2f", (int)i, startDistance[i], listeners[i]->GetMind().fear, Skill(*listeners[i]).c_str(), (int)listeners[i]->GetMind().alert, ctx.Now());
						gain[i] = listeners[i]->GetMind().fear;
						measured[i] = static_cast<float>(ctx.Now());
					}
				}
			}

			const float scream = screamer.GetProfile().fear.scream;
			for (size_t i = 0; i < listeners.size(); ++i)
			{
				const float expected = std::clamp(scream * std::max(0.0f, 1.0f - startDistance[i] / radius), 0.0f, 1.0f);
				const std::string metric = "fear_at_" + std::to_string(static_cast<int>(distances[i])) + "m";
				ctx.Metric(metric, gain[i] < 0.0f ? 0.0 : gain[i]);

				const float got = gain[i] < 0.0f ? 0.0f : gain[i];
				ctx.Check(std::abs(got - expected) < 0.1f, "%.0f m from the scream: fear %.2f (%.2f expected), first at %.2f s", startDistance[i], got, expected, measured[i]);
			}

			ctx.Check(gain[0] >= 1.0f - 0.01f, "close by it is a panic (%.2f)", gain[0]);
			ctx.Check(gain[3] < 0.3f, "at the edge it is not even uneasy (%.2f)", gain[3] < 0.0f ? 0.0f : gain[3]);
			ctx.Check(gain[4] < 0.0f, "beyond %.0f m it is not heard", radius);
			ctx.Check(guard.GetMind().fear < 0.02f, "a guard 5 m away is not frightened (%.2f)", guard.GetMind().fear);
			ctx.Check(Barks("scream", screamer.Id) == 1, "one scream");
		}

		// The ones that run from one danger do not run to one place (the Panic situation).
		void PanicSharesPlaces(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 danger;
			if (ctx.world.FindClearSpot(floor, 7.0f, 0.0f, 180.0f, danger, 1.0f) == false)
				ctx.Abort("no open ground 7 m from the civilians");

			std::vector<Npc*> crowd;
			for (int i = 0; i < 3; ++i)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, 1.2f * static_cast<float>(i), Yaw(floor, danger) + 180.0f, 180.0f, spot, 1.0f) == false)
					spot = floor + CentreOffset;

				const std::string name = "civilian_" + std::to_string(i);
				crowd.push_back(&Spawn(ctx, name.c_str(), i == 0 ? floor : FloorOf(spot), Yaw(floor, danger), "civilian"));
			}
			ctx.Wait(2.0f);

			NpcRecord culprit;
			culprit.subject = "intruder_1";
			culprit.kind = NpcRecordKind::Person;
			culprit.position = FloorOf(danger);
			culprit.time = Time::GameTime;
			culprit.lastSeen = Time::GameTime;
			culprit.certainty = 1.0f;
			culprit.detail = "hostile";
			for (Npc* npc : crowd)
			{
				npc->TestMind().memory.Remember(culprit);
				npc->TestMind().fear = 1.0f;
			}

			ctx.Check(ctx.WaitUntil([&] { return NpcDirector::Get()->FindSituation(SituationKind::Panic, "intruder_1") != nullptr; }, 2.0f), "a Panic situation opens");

			ctx.Wait(1.5f);
			const NpcSituation* situation = NpcDirector::Get()->FindSituation(SituationKind::Panic, "intruder_1");
			ctx.Check(situation != nullptr && situation->Members().size() == 3, "all %d are in it", situation ? static_cast<int>(situation->Members().size()) : 0);

			// Where each of them ends up.
			ctx.Wait(8.0f);
			float closest = 1.0e9f;
			for (size_t i = 0; i < crowd.size(); ++i)
			{
				for (size_t j = i + 1; j < crowd.size(); ++j)
					closest = std::min(closest, Flat(crowd[i]->Position, crowd[j]->Position));
			}

			const float spacing = NpcSituationTuning::Get().panic.spacing;
			ctx.Metric("closest_pair", closest);
			ctx.Check(closest >= spacing - 0.5f, "they end up at least %.0f m apart (%.1f m)", spacing, closest);

			float nearest = 1.0e9f;
			for (const Npc* npc : crowd)
				nearest = std::min(nearest, Flat(npc->Position, FloorOf(danger)));
			ctx.Check(nearest >= 10.0f, "and away from it (%.1f m at the nearest)", nearest);
		}

		// ── Witnesses ────────────────────────────────────────────────────────────────────────────────────────────────

		// The tale as the guard gets it: what the civilian saw and where, told face to face with both standing; never where the culprit is.
		void WitnessReports(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.0f);

			const NpcRecord* seen = civilian.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(seen != nullptr && seen->detail == "hostile", "the civilian saw who did it");
			if (seen == nullptr) return;

			const glm::vec3 where = seen->position;
			const double when = seen->time;

			// He is gone before it gets to the guard: the guard cannot be told where he is.
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			Talk talk;
			double started = -1.0, told = -1.0;
			const double at = ctx.Now();
			while (ctx.Now() - at < 60.0 && told < 0.0)
			{
				ctx.Step();
				talk.Observe(ctx, civilian, guard);
				if (started < 0.0 && Skill(civilian) == "report") started = ctx.Now() - at;
				if (told < 0.0 && guard.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) != nullptr) told = ctx.Now() - at;
			}

			ctx.Metric("seconds_to_start_running", started);
			ctx.Metric("seconds_to_tell", told);
			ctx.Metric("seconds_both_stood", talk.Seconds());
			ctx.Check(started >= 0.0, "it ran to the guard (skill report from %.1f s)", started);
			ctx.Check(told >= 0.0, "and the guard was told (%.1f s after the crime)", told);
			if (told < 0.0) return;

			const NpcMessageKindTuning& report = NpcSituationTuning::Get().messages.report;
			ctx.Check(talk.both && std::abs(talk.Seconds() - report.delay) < 0.4, "both stood and talked for %.1f s (the data says %.1f)", talk.Seconds(), report.delay);
			ctx.Check(talk.fastest < 0.4f, "neither of them moved while they did (%.2f m/s)", talk.fastest);

			const NpcRecord* got = guard.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(got->source == NpcRecordSource::Told, "told, not seen");
			ctx.Check(std::abs(got->time - when) < 0.05, "with the time the civilian saw it, not the time it was told (%.1f s old)", Time::GameTime - got->time);
			ctx.Check(Flat(got->position, where) < 0.1f, "at the place the civilian saw him (%.0f m off), not where he is now", Flat(got->position, ctx.puppet.Position()));
			ctx.Check(civilian.GetMind().ReportDue() == false, "and its duty is done");

			ctx.Wait(1.0f);
			ctx.Check(guard.GetMind().alert >= NpcAlert::Alarmed, "the guard takes it up (%s)", NpcAlertName(guard.GetMind().alert));
		}

		// A guard closer than the culprit is where it runs at once, still in a panic.
		void WitnessRunsAtOnce(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 7.0f, 0.0f, 12.0f, 25.0f);
			Npc& civilian = *scene.civilian;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);

			const double at = ctx.Now();
			double ran = -1.0;
			bool panic = false;
			while (ctx.Now() - at < 3.0)
			{
				ctx.Step();
				if (ran < 0.0 && Skill(civilian) == "report")
				{
					ran = ctx.Now() - at;
					panic = civilian.GetMind().Morale() == NpcMorale::Broken;
				}
			}

			ctx.Metric("seconds_to_run_to_guard", ran);
			ctx.Check(ran >= 0.0 && ran <= 1.5, "it runs to the guard (%.0f m) at once, not the culprit (%.0f m): %.2f s", Flat(scene.floor, scene.guardFloor), Flat(scene.floor, scene.puppetFloor), ran);
			ctx.Check(panic, "while it is still in a panic");
		}

		// §22.5: a loud kill in front of a civilian. It runs to a guard; the player kills it on the way; nothing is reported.
		void WitnessKilledOnTheWay(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;

			glm::vec3 victimSpot;
			if (ctx.world.FindClearSpot(scene.puppetFloor, 3.0f, 0.0f, 180.0f, victimSpot, 1.0f) == false)
				ctx.Abort("no open ground beside the player for a victim");
			Npc& victim = Spawn(ctx, "victim", FloorOf(victimSpot), 0.0f, "guard");
			victim.Position = victim.Position; // placed by the spawn
			ctx.Wait(1.0f);

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			ctx.puppet.Shoot();
			Slay(ctx, victim);

			// The player goes; the civilian knows who did it and runs when it can.
			const double at = ctx.Now();
			ctx.WaitUntil([&] { return Skill(civilian) == "report"; }, 40.0f);
			ctx.Check(Skill(civilian) == "report", "the civilian runs to the guard (%.1f s after the shot)", ctx.Now() - at);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			const glm::vec3 start = civilian.Position;
			ctx.WaitUntil([&] { return Flat(civilian.Position, start) > 2.0f; }, 6.0f);
			ctx.Metric("metres_run_before_the_kill", Flat(civilian.Position, start));

			// The shot that kills it on the way.
			Slay(ctx, civilian);
			const int toldBefore = ToldRecords(guard);
			ctx.Check(civilian.CanAct() == false, "the civilian is dead, %.0f m short of the guard", Flat(civilian.Position, scene.guardFloor));

			ctx.Wait(20.0f);
			ctx.Metric("records_told_to_the_guard", ToldRecords(guard) - toldBefore);
			ctx.Check(ToldRecords(guard) == toldBefore, "nothing is reported: the guard was told %d things since", ToldRecords(guard) - toldBefore);
			ctx.Check(guard.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) == nullptr || guard.GetMind().memory.Find(victim.Id, NpcRecordKind::Body)->source != NpcRecordSource::Told,
				"it knows nothing of the body from the civilian");
			ctx.Check(NpcDirector::Get()->PendingMessages() == 0, "and no message of the dead civilian is on its way");
		}

		// Killed while it talks: the report is on its way for the two seconds the telling takes, and the dead cannot send it.
		void WitnessKilledWhileTalking(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.0f);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			const bool talking = ctx.WaitUntil([&] { return civilian.GetMind().Talking(Time::GameTime) && guard.GetMind().Talking(Time::GameTime); }, 60.0f);
			ctx.Check(talking, "the civilian reaches the guard and they stand to talk");
			if (talking == false) return;

			ctx.Wait(0.8f);
			ctx.Check(NpcDirector::Get()->PendingMessages() >= 1, "the report is on its way (%d message)", NpcDirector::Get()->PendingMessages());
			Slay(ctx, civilian);

			ctx.Wait(5.0f);
			ctx.Check(ToldRecords(guard) == 0, "the dead tell nothing: the guard was told %d things", ToldRecords(guard));
			ctx.Check(guard.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr, "and knows nothing of the culprit");
		}

		// A body found by a civilian: the scream tells the ones who are near, the report tells the guard, who goes and looks to the body.
		void BodyWitnessReports(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 4.5f, 15.0f, true);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;

			Npc& victim = *scene.victim;
			victim.Kill(NpcBodyCause::Blade);

			Talk talk;
			double found = -1.0, told = -1.0;
			const double at = ctx.Now();
			while (ctx.Now() - at < 60.0 && (found < 0.0 || civilian.GetMind().ReportDue()))
			{
				ctx.Step();
				talk.Observe(ctx, civilian, guard);
				if (found < 0.0 && civilian.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) != nullptr) found = ctx.Now() - at;
				if (told < 0.0 && guard.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) != nullptr) told = ctx.Now() - at;
			}

			for (int i = 0; i < 90; ++i)
			{
				ctx.Step();
				talk.Observe(ctx, civilian, guard);
			}
			if (told < 0.0 && guard.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) != nullptr) told = ctx.Now() - at;
			ctx.Metric("seconds_to_find", found);
			ctx.Metric("seconds_to_tell", told);
			ctx.Check(found >= 0.0, "the civilian found the body (%.1f s)", found);
			ctx.Check(told >= 0.0, "and the guard is told of it (%.1f s)", told);
			ctx.Check(civilian.GetMind().ReportDue() == false && talk.both && talk.fastest < 0.4f, "the civilian told it in person, both standing (%.1f s)", talk.Seconds());

			if (told >= 0.0)
			{
				const NpcRecord* body = guard.GetMind().memory.Find(victim.Id, NpcRecordKind::Body);
				ctx.Check(body->source != NpcRecordSource::Saw && Flat(body->position, victim.Position) < 1.5f, "told where it lies");
				ctx.Wait(2.0f);
				ctx.Check(guard.GetMind().TopConcern() != nullptr && guard.GetMind().TopConcern()->type == NpcConcernType::Body, "and the guard goes to look into it");
			}
		}

		// A spared NPC (it gave itself up and the player let it go) tells a guard later: it runs when its nerve is back.
		void SparedReportsLater(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 other, close;
			if (ctx.world.FindClearSpot(floor, 6.5f, 0.0f, 180.0f, other, 1.5f) == false)
				ctx.Abort("no open ground 6.5 m from the guard");
			if (ctx.world.FindClearSpot(floor, 3.0f, Yaw(floor, other) + 90.0f, 60.0f, close, 1.0f) == false)
				ctx.Abort("no open ground 3 m from the guard");

			Npc& spared = Spawn(ctx, "spared", floor, Yaw(floor, other), "guard");
			Npc& friend_ = Spawn(ctx, "friend", FloorOf(other), Yaw(FloorOf(other), floor), "guard");
			ctx.Wait(3.0f);
			ctx.Check(spared.GetMind().NearestAuthority(spared.Position, Time::GameTime) != nullptr, "it knows where the other guard is");

			const NpcMoraleTuning& morale = spared.GetProfile().morale;

			// It sees who it faces, with the gun on it: it identifies him, and its nerve goes.
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(FloorOf(close));
			ctx.puppet.Hold(Posture::Still);
			ctx.WaitUntil([&] { Aim(ctx, ctx.puppet.Position(), spared.Position); return spared.GetMind().SeesHostile(); }, 8.0f);
			ctx.Check(spared.GetMind().SeesHostile(), "it has identified who points a gun at it");
			spared.TestMind().fear = morale.breakAt + 0.1f;

			double surrendered = -1.0;
			const double at = ctx.Now();
			while (ctx.Now() - at < 4.0)
			{
				Aim(ctx, ctx.puppet.Position(), spared.Position);
				ctx.Step();
				if (surrendered < 0.0 && spared.GetMind().Surrendered()) surrendered = ctx.Now() - at;
			}
			ctx.Check(surrendered >= 0.0, "it surrenders (%.1f s)", surrendered);
			ctx.Check(spared.GetMind().ReportDue() == false, "nothing to tell yet");

			// The player lowers the gun and goes.
			ctx.puppet.Park(floor + Kit::FarAway);
			const double sparedAt = ctx.Now();
			ctx.WaitUntil([&] { return spared.GetMind().Surrendered() == false; }, morale.spareAfter + 6.0f);
			ctx.Check(spared.GetMind().ReportDue(), "spared, it has to tell (%.1f s later)", ctx.Now() - sparedAt);

			Talk talk;
			double told = -1.0;
			const double wait = ctx.Now();
			while (ctx.Now() - wait < 90.0 && spared.GetMind().ReportDue())
			{
				ctx.Step();
				talk.Observe(ctx, spared, friend_);
			}
			told = ctx.Now() - sparedAt;

			for (int i = 0; i < 90; ++i)
			{
				ctx.Step();
				talk.Observe(ctx, spared, friend_);
			}

			ctx.Metric("seconds_spare_to_report", spared.GetMind().ReportDue() ? -1.0 : told);
			ctx.Check(spared.GetMind().ReportDue() == false, "it told the other guard in the end (%.1f s after it was spared)", told);
			ctx.Check(talk.both && talk.fastest < 0.4f, "both stood while it did (%.1f s)", talk.Seconds());
		}

		// ── The VIP ──────────────────────────────────────────────────────────────────────────────────────────────────

		// A VIP between two task points with bodyguards of its squad round it. The caller lets them settle.
		struct Court
		{
			glm::vec3 a{}, b{};
			Npc* vip = nullptr;
			std::vector<Npc*> guards;
		};

		Court StageCourt(Ctx& ctx, int bodyguards, float walk)
		{
			Court court;
			const glm::vec3 floor = Room(ctx);
			court.a = floor;

			glm::vec3 far;
			if (ctx.world.FindClearSpot(floor, walk, 0.0f, 180.0f, far, 1.5f) == false)
				ctx.Abort("no open ground %.0f m to walk", walk);
			court.b = FloorOf(far);

			Kit::SpawnTaskPoint(ctx, "vip_a", court.a, "vip_b", 6.0f);
			Kit::SpawnTaskPoint(ctx, "vip_b", court.b, "vip_a", 6.0f);

			court.vip = &Spawn(ctx, "vip", court.a, Yaw(court.a, court.b), "vip", "court", "vip_a");

			for (int i = 0; i < bodyguards; ++i)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, 2.0f, Yaw(court.a, court.b) + 180.0f + 60.0f * static_cast<float>(i), 60.0f, spot, 1.0f) == false)
					spot = court.a + CentreOffset;

				const std::string name = "bodyguard_" + std::to_string(i);
				court.guards.push_back(&Spawn(ctx, name.c_str(), FloorOf(spot), Yaw(court.a, court.b), "bodyguard", "court"));
			}
			return court;
		}

		// The formation: the bodyguards keep their slots round the VIP as it walks, each looking outward at a sector of its own.
		void VipEscortFormation(Ctx& ctx)
		{
			Court court = StageCourt(ctx, 2, 14.0f);
			Npc& vip = *court.vip;
			const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

			ctx.Wait(12.0f);
			ctx.Check(NpcDirector::Get()->FindSituation(SituationKind::Escort, vip.Id) != nullptr, "an Escort situation is open for the VIP");

			float nearest = 1.0e9f, farthest = 0.0f;
			int samples = 0, covering = 0, lookers = 0, idleStands = 0;
			double movedBy = 0.0;
			const glm::vec3 started = vip.Position;
			const double at = ctx.Now();
			while (ctx.Now() - at < 30.0)
			{
				ctx.Step();
				if (Skill(*court.guards[0]) != "escort" && Skill(*court.guards[0]) != "fight")
					continue;

				for (const Npc* guard : court.guards)
				{
					const float distance = Flat(guard->Position, vip.Position);
					nearest = std::min(nearest, distance);
					farthest = std::max(farthest, distance);
					++samples;

					// Looking outward: away from the VIP, within the sector's sweep.
					const glm::vec3 outward = guard->Position - vip.Position;
					const Snapshot* snapshot = ctx.probe.Find(guard->Name);
					if (distance > 0.5f && guard->observer != nullptr && snapshot != nullptr && snapshot->speed < 0.3f)
					{
						++lookers;
						if (Kit::GazeError(*guard, guard->Position + outward * 8.0f) < tuning.sweepYaw + 40.0f) ++covering;
					}
				}
			}
			movedBy = Flat(vip.Position, started);

			ctx.Metric("nearest_to_vip", nearest);
			ctx.Metric("farthest_from_vip", farthest);
			ctx.Metric("vip_walked", movedBy);
			ctx.Check(samples > 100, "the bodyguards were escorting for %d samples", samples);
			ctx.Check(nearest >= tuning.slotMin - 0.8f, "none of them crowds the VIP: %.1f m at the nearest (slots from %.1f m)", nearest, tuning.slotMin);
			ctx.Check(farthest <= tuning.slotMax + tuning.closeUp, "and none is left behind: %.1f m at the farthest", farthest);
			ctx.Check(lookers > 0 && static_cast<float>(covering) / static_cast<float>(lookers) >= 0.6f, "they look outward when they stand, each at its own sector (%d of %d samples)", covering, lookers);
			(void)idleStands;
		}

		// A threat: the VIP is taken to the safe room along a way that avoids it; the lead goes ahead and the rear covers.
		void VipEvacuated(Ctx& ctx)
		{
			Court court = StageCourt(ctx, 2, 10.0f);
			Npc& vip = *court.vip;
			const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

			// The safe room: a point on the far side of the VIP from the threat's place.
			glm::vec3 roomSpot, threatSpot;
			if (ctx.world.FindClearSpot(court.a, 12.0f, Yaw(court.a, court.b) + 180.0f, 60.0f, roomSpot, 1.5f) == false)
				ctx.Abort("no open ground for a safe room");
			if (ctx.world.FindClearSpot(court.a, 9.0f, Yaw(court.a, court.b), 40.0f, threatSpot, 1.5f) == false)
				ctx.Abort("no open ground for the threat");

			ctx.world.SpawnEntity("safe_room", "safe_room", FloorOf(roomSpot) + glm::vec3(0.0f, 0.2f, 0.0f), 0.0f);
			ctx.Check(SafeRoom::All().size() == 1, "a safe room is in the level");

			ctx.Wait(8.0f);
			const NpcSituation* escort = NpcDirector::Get()->FindSituation(SituationKind::Escort, vip.Id);
			ctx.Check(escort != nullptr && static_cast<const EscortSituation*>(escort)->Evacuating() == false, "nothing threatens: no evacuation");

			// A gunman: the player shoots from the other side.
			ctx.puppet.TeleportTo(FloorOf(threatSpot));
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();
			const glm::vec3 threatFloor = FloorOf(threatSpot);

			const double at = ctx.Now();
			double started = -1.0, arrived = -1.0;
			float closest = 1.0e9f;
			int lead = 0, rear = 0;
			const glm::vec3 roomPlace = SafeRoom::All()[0]->StandingPlace();

			while (ctx.Now() - at < 40.0 && arrived < 0.0)
			{
				ctx.Step();

				const EscortSituation* now = dynamic_cast<const EscortSituation*>(NpcDirector::Get()->FindSituation(SituationKind::Escort, vip.Id));
				if (now != nullptr && now->Evacuating() && started < 0.0) started = ctx.Now() - at;

				if (started >= 0.0)
				{
					closest = std::min(closest, Flat(vip.Position, threatFloor));
					for (const Npc* guard : court.guards)
					{
						NpcOrder order;
						std::string subject;
						if (NpcDirector::FindOrder(guard->Id, SituationKind::Escort, order, subject))
						{
							lead += order.role == NpcRole::Lead ? 1 : 0;
							rear += order.role == NpcRole::Rear ? 1 : 0;
						}
					}
				}

				if (started >= 0.0 && Flat(vip.Position, roomPlace) <= tuning.arriveRadius * 2.0f) arrived = ctx.Now() - at;
			}

			ctx.Metric("seconds_to_start", started);
			ctx.Metric("seconds_to_safe_room", arrived);
			ctx.Check(started >= 0.0 && started <= 3.0, "the evacuation starts within a moment of the shot (%.1f s)", started);
			ctx.Check(arrived >= 0.0, "the VIP reaches the safe room (%.1f s, %.1f m)", arrived, Flat(court.a, roomPlace));
			ctx.Check(lead > 0 && rear > 0, "with a lead and a rear among the bodyguards (%d, %d samples)", lead, rear);
			ctx.Check(closest >= 2.0f, "and never passing the threat on the way: %.1f m at the nearest", closest);
		}

		// A VIP that is gone: its bodyguards lose sight of it for 10 s, the nearest checks the last place, the rest fan out; it is found.
		void VipMissingSearched(Ctx& ctx)
		{
			Court court = StageCourt(ctx, 2, 10.0f);
			Npc& vip = *court.vip;
			const std::string vipId = vip.Id;
			const NpcMissingTuning& missing = NpcPerceptionTuning::Get().missing;

			// The bodyguards have been round it long enough to know it (the time they have had it in view adds up).
			ctx.Wait(45.0f);
			ctx.Check(NpcDirector::Get()->FindSituation(SituationKind::Search, vipId) == nullptr, "nobody searches while the VIP is where its bodyguards can see it");

			// It is gone: somebody took it away where the bodyguards were not looking.
			const glm::vec3 lastSeen = vip.Position;
			vip.Destroy();

			const double at = ctx.Now();
			double opened = -1.0;
			bool checker = false;
			int searchers = 0;
			while (ctx.Now() - at < 40.0)
			{
				ctx.Step();
				if (opened < 0.0 && NpcDirector::Get()->FindSituation(SituationKind::Search, vipId) != nullptr) opened = ctx.Now() - at;

				if (opened >= 0.0)
				{
					for (const Npc* guard : court.guards)
					{
						NpcOrder order;
						std::string subject;
						if (NpcDirector::FindOrder(guard->Id, SituationKind::Search, order, subject))
						{
							checker |= order.role == NpcRole::Checker;
							searchers += order.role == NpcRole::Searcher ? 1 : 0;
						}
					}
				}
			}

			for (const Npc* guard : court.guards)
			{
				const NpcRecord* ally = guard->GetMind().memory.Find(vipId, NpcRecordKind::Ally);
				const NpcRecord* person = guard->GetMind().memory.Find(vipId, NpcRecordKind::Person);
				ctx.Info("%s: skill %s, ally seen %.1f s ago, person %s, concern %s", guard->Name.c_str(), Skill(*guard).c_str(),
					ally ? Time::GameTime - ally->lastSeen : -1.0, person ? person->detail.c_str() : "none", guard->GetMind().TopConcern() ? "yes" : "none");
			}

			ctx.Metric("seconds_to_search", opened);
			ctx.Check(opened >= missing.vipSilentTime - 1.0 && opened <= missing.vipSilentTime + 6.0, "the search opens when the VIP has been missing for %.0f s (%.1f s)", missing.vipSilentTime, opened);
			ctx.Check(checker, "the nearest bodyguard checks the last place (%.0f m from the first guard)", Flat(lastSeen, court.guards[0]->Position));
			ctx.Check(searchers > 0, "and the rest search");
		}

		// A dead VIP: the body is the alarm of the whole area, and the bodyguards search.
		void VipDeadRaisesAlarm(Ctx& ctx)
		{
			Court court = StageCourt(ctx, 1, 10.0f);
			Npc& vip = *court.vip;
			Npc& guard = *court.guards[0];

			ctx.Wait(3.5f); // the VIP stands at its first point for a while
			ctx.Check(NpcDirector::Get()->FloorAt(vip.Position, Time::GameTime) == NpcAlert::Calm, "the area is calm");

			vip.Kill(NpcBodyCause::Blade);
			const double at = ctx.Now();
			const bool alarmed = ctx.WaitUntil([&] { return NpcDirector::Get()->FloorAt(vip.Position, Time::GameTime) == NpcAlert::Alarmed; }, 10.0f);
			{
				const NpcRecord* body = guard.GetMind().memory.Find(vip.Id, NpcRecordKind::Body);
				const NpcRecord* ally = guard.GetMind().memory.Find(vip.Id, NpcRecordKind::Ally);
				ctx.Info("guard skill %s, body %s, ally %s, %.1f m from the body", Skill(guard).c_str(), body ? body->detail.c_str() : "none", ally ? ally->detail.c_str() : "none", Flat(guard.Position, vip.Position));
			}
			ctx.Metric("seconds_to_alarm", ctx.Now() - at);
			ctx.Check(alarmed, "the area is on alarm (%s)", NpcAlertName(NpcDirector::Get()->FloorAt(vip.Position, Time::GameTime)));
			ctx.Check(ctx.WaitUntil([&] { return NpcDirector::Get()->FindSituation(SituationKind::Search, vip.Id) != nullptr; }, 5.0f), "and the bodyguard searches round the body");
			ctx.Check(NpcDirector::Get()->FindSituation(SituationKind::Escort, vip.Id) == nullptr || guard.GetMind().KnownVip(Time::GameTime) == nullptr, "no escort is left to keep");
		}

		// ── Phase I (M5): recognising authority, crimes told, the witness icon, cornered civilians, calming down, safe rooms ──────

		float Standing(const char* faction, Ctx& ctx)
		{
			return NpcDirector::Get()->Reputation(ctx.puppet.Id(), faction);
		}

		// A guard is made out by its uniform from where it stands in view, at the ordinary sight range and not at the few metres a person is
		// made out from (15.1): the civilian is told nothing about it.
		void GuardRecognisedAtRange(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			const NpcRecord* authority = scene.civilian->GetMind().NearestAuthority(scene.civilian->Position, Time::GameTime);

			ctx.Metric("recognised_at", Flat(scene.floor, scene.guardFloor));
			ctx.Check(authority != nullptr && authority->subject == scene.guard->Id, "it is the guard it knows");
			ctx.Check(authority != nullptr && authority->source == NpcRecordSource::Saw, "seen, not told");

			// What the uniform multiplier does is for guards only: the same distance is out of reach for a person in plain clothes.
			const float plain = scene.civilian->GetProfile().noticeMultiplier;
			const float uniform = std::max(scene.guard->GetProfile().noticeMultiplier, NpcPerceptionTuning::Get().vision.uniformMultiplier);
			ctx.Check(uniform > plain, "a uniform is made out from farther than a person (x%.1f against x%.1f)", uniform, plain);
		}

		// The tale a witness tells carries the crime: the citizens hold it against the culprit at once, the watch when the guard is told. The
		// witness icon is on while the civilian has the news and is on its way to tell it, and at no other time.
		void WitnessIconAndToldCrime(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;
			const std::string culprit = ctx.puppet.Id();

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			ctx.Check(civilian.IsWitnessAbout(culprit) == false, "no icon before anything happened");

			Strike(ctx);
			ctx.Wait(1.0f);
			ctx.Check(Standing("citizen", ctx) <= NpcFactionTable::Get().crimes.at("assault").reputation + 0.01f, "the citizens hold the blow against him at once (%.0f)", Standing("citizen", ctx));
			ctx.Check(Standing("watch", ctx) == 0.0f, "the watch does not know yet (%.0f)", Standing("watch", ctx));

			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			bool iconRunning = false, iconTalking = false, guardIcon = false;
			double told = -1.0;
			const double at = ctx.Now();
			while (ctx.Now() - at < 60.0 && told < 0.0)
			{
				ctx.Step();
				const bool talking = civilian.GetMind().Talking(Time::GameTime);
				if (Skill(civilian) == "report" && talking == false) iconRunning |= civilian.IsWitnessAbout(culprit);
				if (talking) iconTalking |= civilian.IsWitnessAbout(culprit);
				guardIcon |= guard.IsWitnessAbout(culprit);
				if (told < 0.0 && guard.GetMind().memory.Find(culprit, NpcRecordKind::Person) != nullptr) told = ctx.Now() - at;
			}

			ctx.Check(told >= 0.0, "the guard is told (%.1f s)", told);
			ctx.Check(iconRunning, "the icon shows while it runs to the guard");
			ctx.Check(iconTalking == false, "and not while the two of them talk: the news is being told");
			ctx.Check(guardIcon == false, "the guard never shows it: nothing of it is on its way to anybody");

			ctx.Wait(1.0f);
			ctx.Check(civilian.IsWitnessAbout(culprit) == false, "it is off once the news is told");
			ctx.Check(Standing("watch", ctx) <= NpcFactionTable::Get().crimes.at("assault").reputation + 0.01f, "and the watch holds the blow against him (%.0f)", Standing("watch", ctx));
		}

		// The witness is silenced before it tells: the watch never learns who it was.
		void WitnessSilencedLeavesTheWatchIgnorant(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			Npc& civilian = *scene.civilian;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.0f);
			ctx.Check(Standing("citizen", ctx) < 0.0f, "the civilian saw it (%.0f)", Standing("citizen", ctx));

			Slay(ctx, civilian);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);
			ctx.Wait(25.0f);

			ctx.Check(Standing("watch", ctx) == 0.0f, "the watch knows nothing of it (%.0f)", Standing("watch", ctx));
			ctx.Check(scene.guard->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr, "and the guard has no record of him");
		}

		// ── A civilian with nowhere to run ──────────────────────────────────────────────────────────────────────────

		// A place where the run finds no place to go and the threat that stands at its way out: found on the navigation grid the way the
		// civilian looks for one (the same query), so the map needs no special place.
		struct Corner
		{
			glm::vec3 civilian{};
			glm::vec3 threat{};
		};

		bool FindCorner(Ctx& ctx, const glm::vec3& around, const NpcMoraleTuning& morale, Corner& corner, int& tried)
		{
			std::vector<int> cells;
			NavGrid::CellsInRadius(around, 70.0f, cells, 6.0f);

			tried = 0;
			for (size_t i = 0; i < cells.size(); i += 2)
			{
				const glm::vec3 civilian = NavGrid::GetCell(cells[i]).floor;
				const std::vector<int> reach = PostQuery::CellsAround(civilian, morale.fleeSearch, 2.5f);

				for (size_t j = 0; j < cells.size(); j += 3)
				{
					const glm::vec3 threat = NavGrid::GetCell(cells[j]).floor;
					const float distance = Flat(civilian, threat);
					if (distance < 4.0f || distance > 8.0f) continue;
					if (ctx.world.HasLineOfSight(civilian + glm::vec3(0.0f, 1.6f, 0.0f), threat + glm::vec3(0.0f, 1.6f, 0.0f)) == false) continue;

					++tried;
					glm::vec3 place;
					if (PostQuery::Find(reach, PostQuery::FleeSelector(civilian, threat, morale.fleeMinDistance), place) == false)
					{
						corner.civilian = civilian;
						corner.threat = threat;
						return true;
					}
					if (tried > 1500) return false;
				}
			}
			return false;
		}

		// Cornered: it stays down while the danger is near, and gets up when it has been away for the release time.
		void CowerCornered(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			const NpcMoraleTuning& morale = NpcProfile::Get("civilian").morale;

			Corner corner;
			int tried = 0;
			if (FindCorner(ctx, floor, morale, corner, tried) == false)
				ctx.Abort("no cornered place on the map (%d pairs tried)", tried);
			ctx.Info("cornered place at %.1f,%.1f against a threat at %.1f,%.1f (%d pairs tried)", corner.civilian.x, corner.civilian.z, corner.threat.x, corner.threat.z, tried);

			Npc& civilian = Spawn(ctx, "civilian", corner.civilian, Yaw(corner.civilian, corner.threat), "civilian");
			ctx.Wait(2.0f);
			civilian.TestMind().fear = 0.0f;

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(corner.threat);
			ctx.puppet.Hold(Posture::Still);
			Aim(ctx, corner.threat, corner.civilian);
			Strike(ctx);

			const bool cowers = ctx.WaitUntil([&] { return civilian.CurrentSkillDescription(Time::GameTime) == "cower"; }, 6.0f);
			ctx.Check(cowers, "it has nowhere to run and cowers (skill %s: %s)", Skill(civilian).c_str(), civilian.CurrentSkillDescription(Time::GameTime).c_str());
			ctx.Check(civilian.GetMind().Morale() == NpcMorale::Broken, "its nerve is broken (fear %.2f)", civilian.GetMind().fear);

			const glm::vec3 where = civilian.Position;
			ctx.Check(ctx.HoldsFor([&] { return Flat(civilian.Position, where) < 1.0f && civilian.CurrentSkillDescription(Time::GameTime) == "cower"; }, 6.0f), "and stays down while the danger stands there");

			// The danger goes away unseen: it stays down for the release time at the least, and gets up once what it knows of the danger has
			// run out (it knows only where the danger was last seen, a few metres off: it does not know that it has gone).
			ctx.puppet.Park(corner.threat + Kit::FarAway);
			const double gone = ctx.Now();
			const bool up = ctx.WaitUntil([&] { return civilian.CurrentSkillDescription(Time::GameTime) != "cower"; }, 40.0f);
			ctx.Metric("seconds_to_get_up", ctx.Now() - gone);
			ctx.Check(up && ctx.Now() - gone >= morale.cowerReleaseTime, "it gets up (%.1f s after it was gone, never before the %.1f s of the data)", ctx.Now() - gone, morale.cowerReleaseTime);
		}

		// ── Calming down (14.2) ──────────────────────────────────────────────────────────────────────────────────────

		// After a scare it stands and watches until it has been calm for the calm time, and then keeps away from where the trouble was for the
		// avoid time: the routine that would take it there waits.
		void CalmTimerAvoidsTheArea(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			glm::vec3 far;
			if (ctx.world.FindClearSpot(floor, 18.0f, 0.0f, 180.0f, far, 1.5f) == false)
				ctx.Abort("no open ground 18 m from the start");
			const glm::vec3 b = FloorOf(far);

			Kit::SpawnTaskPoint(ctx, "task_a", floor, "task_b", 3.0f);
			Kit::SpawnTaskPoint(ctx, "task_b", b, "task_a", 3.0f);

			Npc& civilian = Spawn(ctx, "civilian", floor, Yaw(floor, b), "civilian", "", "task_a");
			const NpcCalmTuning& calm = civilian.GetProfile().calm;
			ctx.Wait(2.0f);
			civilian.TestMind().fear = 0.0f;

			// A shot where the routine is going.
			const double shot = Time::GameTime;
			NpcSounds::Emit(NpcSoundType::Gunshot, b, "shooter");

			double calmFrom = -1.0, calmTo = -1.0, movedOn = -1.0, nearest = 1.0e9;
			float closestToTrouble = 1.0e9f;
			const double at = ctx.Now();
			while (ctx.Now() - at < calm.avoidTime + 50.0)
			{
				ctx.Step();
				const double since = Time::GameTime - shot;

				if (calmFrom < 0.0 && since > 1.0 && civilian.GetMind().fear < calm.calmBelow) calmFrom = since;
				if (civilian.CurrentSkillDescription(Time::GameTime) == "calm down") calmTo = since;
				if (since < calm.avoidTime - 4.0) closestToTrouble = std::min(closestToTrouble, Flat(civilian.Position, b));

				nearest = std::min(nearest, static_cast<double>(Flat(civilian.Position, b)));
				if (movedOn < 0.0 && since > calm.calmTime && Flat(civilian.Position, b) < 6.0f) movedOn = since;
				if (movedOn >= 0.0) break;
			}

			ctx.Metric("seconds_calm_down", calmTo - calmFrom);
			ctx.Metric("seconds_until_it_goes_there", movedOn);
			ctx.Check(calmFrom >= 0.0, "its fear went under %.1f (%.1f s after the shot)", calm.calmBelow, calmFrom);
			ctx.Check(calmTo >= 0.0 && std::abs((calmTo - calmFrom) - calm.calmTime) < 4.0, "it stood and watched for %.0f s after that (the data says %.0f s)", calmTo - calmFrom, calm.calmTime);
			ctx.Check(closestToTrouble > calm.avoidRadius - 1.0f, "and kept %.0f m from where the shot was, not the %.0f m of its way (%.0f s of the %.0f)", closestToTrouble, calm.avoidRadius, calm.avoidTime - 4.0, calm.avoidTime);
			ctx.Check(movedOn >= calm.avoidTime - 4.0 && movedOn <= calm.avoidTime + 40.0, "then went there (%.0f s after the shot, the data says %.0f s)", movedOn, calm.avoidTime);
		}

		// ── Safe rooms of a zone (14.3) ──────────────────────────────────────────────────────────────────────────────

		// The VIP in a named zone is taken to a room of that zone, not to the nearer one that belongs to another.
		void SafeRoomOfTheZone(Ctx& ctx)
		{
			Court court = StageCourt(ctx, 2, 10.0f);
			Npc& vip = *court.vip;
			const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;

			if (ctx.world.SpawnZone("wing_a", court.a, glm::vec3(30.0f, 4.0f, 30.0f), "public") == nullptr)
				ctx.Abort("could not spawn a zone");

			glm::vec3 nearSpot, farSpot, threatSpot;
			const float away = Yaw(court.a, court.b) + 180.0f;
			if (ctx.world.FindClearSpot(court.a, 8.0f, away, 70.0f, nearSpot, 1.5f) == false)
				ctx.Abort("no open ground for the near room");
			if (ctx.world.FindClearSpot(court.a, 14.0f, away + 90.0f, 60.0f, farSpot, 1.5f) == false)
				ctx.Abort("no open ground for the far room");
			if (ctx.world.FindClearSpot(court.a, 9.0f, Yaw(court.a, court.b), 40.0f, threatSpot, 1.5f) == false)
				ctx.Abort("no open ground for the threat");

			ctx.world.SpawnEntity("safe_room", "room_other", FloorOf(nearSpot) + glm::vec3(0.0f, 0.2f, 0.0f), 0.0f, { { "zone", "wing_b" } });
			ctx.world.SpawnEntity("safe_room", "room_here", FloorOf(farSpot) + glm::vec3(0.0f, 0.2f, 0.0f), 0.0f, { { "zone", "wing_a" } });
			ctx.Wait(8.0f);

			ctx.puppet.TeleportTo(FloorOf(threatSpot));
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();

			const EscortSituation* escort = nullptr;
			ctx.Check(ctx.WaitUntil([&] {
				escort = dynamic_cast<const EscortSituation*>(NpcDirector::Get()->FindSituation(SituationKind::Escort, vip.Id));
				return escort != nullptr && escort->Evacuating(); }, 5.0f), "the VIP is taken away from the threat");
			if (escort == nullptr || escort->Room() == nullptr) return;

			ctx.Check(escort->Room()->Zone() == "wing_a", "to a room of its own zone (%s), though the room of the other zone is nearer (%.0f m against %.0f m)", escort->Room()->Zone().c_str(), Flat(court.a, nearSpot), Flat(court.a, farSpot));
			ctx.Check(ctx.WaitUntil([&] { return Flat(vip.Position, escort->Room()->StandingPlace()) <= tuning.arriveRadius * 2.0f; }, 40.0f), "and gets there");
		}

		// There is no room of its zone: no evacuation (and none to the room of another).
		void SafeRoomOfAnotherZoneIsNoRoom(Ctx& ctx)
		{
			Court court = StageCourt(ctx, 2, 10.0f);
			Npc& vip = *court.vip;

			if (ctx.world.SpawnZone("wing_a", court.a, glm::vec3(30.0f, 4.0f, 30.0f), "public") == nullptr)
				ctx.Abort("could not spawn a zone");

			glm::vec3 roomSpot, threatSpot;
			if (ctx.world.FindClearSpot(court.a, 10.0f, Yaw(court.a, court.b) + 180.0f, 70.0f, roomSpot, 1.5f) == false)
				ctx.Abort("no open ground for the room");
			if (ctx.world.FindClearSpot(court.a, 9.0f, Yaw(court.a, court.b), 40.0f, threatSpot, 1.5f) == false)
				ctx.Abort("no open ground for the threat");

			ctx.world.SpawnEntity("safe_room", "room_other", FloorOf(roomSpot) + glm::vec3(0.0f, 0.2f, 0.0f), 0.0f, { { "zone", "wing_b" } });
			ctx.Wait(8.0f);

			ctx.puppet.TeleportTo(FloorOf(threatSpot));
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();

			ctx.Check(ctx.HoldsFor([&] {
				const EscortSituation* escort = dynamic_cast<const EscortSituation*>(NpcDirector::Get()->FindSituation(SituationKind::Escort, vip.Id));
				return escort == nullptr || escort->Evacuating() == false; }, 8.0f), "a room that belongs to another zone is no room for it");
		}

		// ── Bodies from the start ────────────────────────────────────────────────────────────────────────────────────

		// A body is where it fell however soon after it was spawned it fell (its sight point is its pelvis, and the hitboxes are made before the
		// mesh stands anywhere): the corpse is neither somewhere else nor thrown across the level.
		void BodyWhereItFell(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			int index = 0;
			for (float age : { 0.0f, 0.05f, 0.2f, 0.6f, 1.5f })
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, 4.0f + 3.0f * static_cast<float>(index), 0.0f, 180.0f, spot, 2.0f) == false)
					ctx.Abort("no open ground %.0f m from the start", 4.0f + 3.0f * static_cast<float>(index));

				const std::string name = "npc_" + std::to_string(index++);
				Npc& npc = Spawn(ctx, name.c_str(), FloorOf(spot), 0.0f, "guard");
				ctx.Wait(age);
				const glm::vec3 stood = npc.Position;
				npc.Kill(NpcBodyCause::Blade);
				ctx.Wait(1.5f);

				Body* pelvisBody = npc.mesh->FindHitboxByName("pelvis");
				const glm::vec3 pelvis = pelvisBody != nullptr ? FromPhysics(pelvisBody->GetPosition()) : glm::vec3(-999.0f);
				const float off = Flat(pelvis, stood);
				ctx.Metric("pelvis_off_" + std::to_string(index - 1), off);
				ctx.Check(off < 2.5f, "killed %.2f s after it was spawned, the body lies %.1f m from where it stood", age, off);
			}
		}
	}

	void RegisterCivilianScenarios()
	{
		Scenario scenario;
		scenario.tier = "civilians";
		scenario.timeLimit = 300.0f;
		scenario.watchKnowledge = true;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "civilians_fear_gunshot", FearGunshot },
			{ "civilians_fear_weapon_drawn", FearWeaponDrawn },
			{ "civilians_fear_aimed", FearAimed },
			{ "civilians_fear_violence_panic", FearViolencePanic },
			{ "civilians_fear_body", FearBody },
			{ "civilians_fear_body_drained", FearBodyDrained },
			{ "civilians_fear_body_unconscious", FearBodyUnconscious },
			{ "civilians_scream_by_distance", ScreamByDistance },
			{ "civilians_panic_shares_places", PanicSharesPlaces },
			{ "civilians_witness_reports", WitnessReports },
			{ "civilians_witness_runs_at_once", WitnessRunsAtOnce },
			{ "civilians_witness_killed_on_the_way", WitnessKilledOnTheWay },
			{ "civilians_witness_killed_while_talking", WitnessKilledWhileTalking },
			{ "civilians_body_witness_reports", BodyWitnessReports },
			{ "civilians_spared_reports_later", SparedReportsLater },
			{ "civilians_vip_escort_formation", VipEscortFormation },
			{ "civilians_vip_evacuated", VipEvacuated },
			{ "civilians_vip_missing_searched", VipMissingSearched },
			{ "civilians_vip_dead_raises_alarm", VipDeadRaisesAlarm },
			{ "civilians_guard_recognised_at_range", GuardRecognisedAtRange },
			{ "civilians_witness_icon_and_told_crime", WitnessIconAndToldCrime },
			{ "civilians_witness_silenced", WitnessSilencedLeavesTheWatchIgnorant },
			{ "civilians_cower_cornered", CowerCornered },
			{ "civilians_calm_timer_avoids_the_area", CalmTimerAvoidsTheArea },
			{ "civilians_safe_room_of_the_zone", SafeRoomOfTheZone },
			{ "civilians_safe_room_of_another_zone", SafeRoomOfAnotherZoneIsNoRoom },
			{ "civilians_body_where_it_fell", BodyWhereItFell }
		};

		for (const auto& item : list)
		{
			scenario.name = item.name;
			scenario.run = item.run;
			Register(scenario);
		}
	}
}

#endif
