// Tier "factions": M5 of NPC_AI_DESIGN.md (§14.2, §15, §17.11, Phase I). Who is a stranger where (zones), what an NPC does about one
// (warn, escort out, then fight; staff and guests), what the same act is in different zones, what a crime does to the culprit's
// standing and who is told of it, the reserves a bell calls, the relations between factions and the witness icon.
//
// Every number a check compares against comes from GameData/ai/*.json, with a tolerance for the update granularity. The map
// has no zones of its own: each scenario builds the ones it needs (World::SpawnZone), the way a brush of a map would.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/AlarmPoint.h"
#include "../../../Entities/Npc/AreaZone.h"
#include "../../../Entities/Npc/SafeRoom.h"
#include "../../../Entities/Player/Player.hpp"

#include <AiPerception/AiPerceptionSystem.h>
#include <Physics.h>
#include <SkeletalMesh.hpp>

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

		const NpcFactionTable& Table() { return NpcFactionTable::Get(); }

		float Yaw(const glm::vec3& from, const glm::vec3& to)
		{
			return World::YawDegrees(glm::vec3(to.x - from.x, 0.0f, to.z - from.z));
		}

		// The first time (game time) an NPC said a bark, -1 when it never did.
		double BarkTime(const std::string& bark, const std::string& npcId, int nth = 0)
		{
			int seen = 0;
			for (const NpcDirector::BarkEntry& entry : NpcDirector::Get()->BarkLog())
			{
				if (entry.bark == bark && (npcId.empty() || entry.npcId == npcId) && seen++ == nth) return entry.time;
			}
			return -1.0;
		}

		int Barks(const std::string& bark, const std::string& npcId = "")
		{
			int count = 0;
			for (const NpcDirector::BarkEntry& entry : NpcDirector::Get()->BarkLog())
			{
				if (entry.bark == bark && (npcId.empty() || entry.npcId == npcId)) ++count;
			}
			return count;
		}

		bool Fighting(Ctx& ctx)
		{
			return NpcDirector::Get()->FindSituation(SituationKind::Combat, ctx.puppet.Id()) != nullptr;
		}

		float Standing(Ctx& ctx, const char* faction)
		{
			return NpcDirector::Get()->Reputation(ctx.puppet.Id(), faction);
		}

		// The value of the meter this NPC shows for the puppet (the HUD's), 0 when none.
		float Meter(Ctx& ctx, const Npc& npc)
		{
			for (const Npc::HudMeter& meter : npc.GetHudMeters())
			{
				if (meter.subject == ctx.puppet.Id()) return meter.value;
			}
			return 0.0f;
		}

		// A violent act seen: what a blade does in the hands of the player.
		void Strike(Ctx& ctx)
		{
			ctx.puppet.GetPlayer()->violanceCrimeActiveDelay.AddDelay(6.0f);
		}

		void Slay(Ctx& ctx, Npc& npc)
		{
			npc.OnDamage(npc.Health + 1000.0f, ctx.puppet.GetPlayer(), nullptr);
		}

		// ── The gate ─────────────────────────────────────────────────────────────────────────────────────────────────

		// A guard on its post that looks at a place across open ground, and a zone round that place (or none).
		struct Gate
		{
			glm::vec3 floor{};       // the guard's post
			glm::vec3 spot{};        // the floor of the place in the zone where the player will stand
			glm::vec3 beyond{};      // a floor outside the zone, in the guard's view
			float yaw = 0.0f;
			Npc* guard = nullptr;
			AreaZone* zone = nullptr;
		};

		const glm::vec3 ZoneSize(8.0f, 4.0f, 8.0f);

		// `zoneType` "" for no zone at all. `guardDistance` is how far the guard stands from the place.
		Gate StageGate(Ctx& ctx, const char* zoneType, const char* allow = "", const char* profile = "guard", float guardDistance = 9.0f, const char* zoneName = "")
		{
			Gate gate;
			gate.floor = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(gate.floor + Kit::FarAway); // at once: what it looks like at the first step must not matter
			ctx.puppet.SetLoadout(Loadout::Unarmed);

			bool found = false;
			for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(gate.floor, guardDistance, yaw, 10.0f, spot, 1.0f) == false) continue;

				// Somewhere to walk to that is outside the zone, in the guard's view.
				const glm::vec3 centre = FloorOf(spot);
				for (float away = 0.0f; away < 360.0f && found == false; away += 30.0f)
				{
					glm::vec3 beyond;
					if (ctx.world.FindClearSpot(centre, 8.0f, away, 10.0f, beyond, 1.0f) == false) continue;
					if (ctx.world.HasLineOfSight(gate.floor + glm::vec3(0.0f, 1.6f, 0.0f), beyond) == false) continue;

					gate.yaw = yaw;
					gate.spot = centre;
					gate.beyond = FloorOf(beyond);
					found = true;
				}
			}

			if (found == false)
				ctx.Abort("no open ground %.0f m from the post with a view and a way out", guardDistance);

			if (zoneType[0] != '\0')
			{
				// The ground round it is public, as a level that has zones has it (ground with no zone is where strangers are hostile to the watch).
				if (ctx.world.SpawnZone("", gate.floor, glm::vec3(120.0f, 12.0f, 120.0f), "public") == nullptr)
					ctx.Abort("could not spawn the ground zone");

				gate.zone = ctx.world.SpawnZone(zoneName, gate.spot, ZoneSize, zoneType, allow);
				if (gate.zone == nullptr)
					ctx.Abort("could not spawn a zone");
			}

			// No post: it stands where it is and looks (a guard that walks back to a post turns its back on the place).
			gate.guard = &Kit::SpawnGuard(ctx, "guard", gate.floor, Yaw(gate.floor, gate.spot), "", profile);
			ctx.Wait(3.0f);
			return gate;
		}

		void Enter(Ctx& ctx, const Gate& gate, Loadout loadout = Loadout::Unarmed)
		{
			ctx.puppet.SetLoadout(loadout);
			ctx.puppet.TeleportTo(gate.spot);
			ctx.puppet.Hold(Posture::Still);
		}

		// ── Trespass ─────────────────────────────────────────────────────────────────────────────────────────────────

		// The numbers of a warning as the guard gave it.
		struct Warning
		{
			double warnAt = -1.0;       // game time of the first warning
			double finalAt = -1.0;
			double combatAt = -1.0;     // the fight opened
			float meterAtWarn = 0.0f;
			float meterLate = 0.0f;     // the meter near the end of the countdown
			float distance = 0.0f;      // how near the guard stood to the player in the middle of it
			float exitSide = 0.0f;      // how far from the exit the guard stood against how far the player did (< 1: nearer the exit)
		};

		// Steps until `done`, noting what happens to the warning on the way.
		Warning WatchWarning(Ctx& ctx, const Gate& gate, float timeout, bool leaveAtWarn = false)
		{
			Warning warning;
			const NpcConfrontTuning& confront = gate.guard->GetProfile().confront;
			const double start = Time::GameTime;

			while (Time::GameTime - start < timeout)
			{
				ctx.Step();

				if (warning.warnAt < 0.0)
				{
					const double said = BarkTime("confront_warn", gate.guard->Id);
					if (said >= 0.0)
					{
						warning.warnAt = said;
						warning.meterAtWarn = Meter(ctx, *gate.guard);
					}
				}
				else
				{
					const double since = Time::GameTime - warning.warnAt;
					if (warning.meterLate == 0.0f && since >= confront.leaveTime - 1.0)
						warning.meterLate = Meter(ctx, *gate.guard);

					if (warning.distance == 0.0f && since >= confront.leaveTime * 0.5)
					{
						warning.distance = Flat(gate.guard->Position, ctx.puppet.Position());
						const glm::vec3 exit = gate.zone != nullptr ? gate.zone->ExitPoint(ctx.puppet.Position()) : gate.beyond;
						warning.exitSide = Flat(gate.guard->Position, exit) / std::max(0.1f, Flat(ctx.puppet.Position(), exit));
					}
				}

				if (warning.finalAt < 0.0)
					warning.finalAt = BarkTime("confront_final", gate.guard->Id);

				if (warning.combatAt < 0.0 && Fighting(ctx))
				{
					warning.combatAt = Time::GameTime;
					break;
				}
			}
			return warning;
		}

		// A stranger in a restricted zone: the guard warns him, stays between him and the way out, warns once more and then fights.
		void TrespassWarnEscortCombat(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted");
			const NpcConfrontTuning& confront = gate.guard->GetProfile().confront;

			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", gate.guard->Id) >= 0.0; }, 20.0f), "the guard warns him");

			const Warning warning = WatchWarning(ctx, gate, 20.0f);
			const double warnAt = BarkTime("confront_warn", gate.guard->Id);
			ctx.Metric("seconds_final_after_warn", warning.finalAt - warnAt);
			ctx.Metric("seconds_combat_after_warn", warning.combatAt - warnAt);
			ctx.Metric("escort_distance", warning.distance);

			ctx.Check(warning.finalAt >= 0.0 && std::abs((warning.finalAt - warnAt) - (confront.leaveTime - confront.finalWarnAt)) < 0.8,
				"the second warning comes %.1f s after the first (the data says %.1f s)", warning.finalAt - warnAt, confront.leaveTime - confront.finalWarnAt);
			ctx.Check(warning.combatAt >= 0.0 && std::abs((warning.combatAt - warnAt) - confront.leaveTime) < 1.0,
				"and the fight opens %.1f s after the first (the data says %.1f s)", warning.combatAt - warnAt, confront.leaveTime);
			ctx.Check(std::abs(warning.distance - confront.followDistance) < 1.5f, "it stood %.1f m from him on the way (the data says %.1f m)", warning.distance, confront.followDistance);
			ctx.Check(warning.exitSide < 1.0f, "on the side of the way out (%.2f of his distance to it)", warning.exitSide);
			ctx.Check(warning.meterAtWarn >= 0.45f && warning.meterLate > warning.meterAtWarn + 0.1f && warning.meterLate <= 1.0f,
				"the meter over its head runs from %.2f to %.2f through the countdown", warning.meterAtWarn, warning.meterLate);
			ctx.Check(Barks("confront_warn", gate.guard->Id) == 1, "it warned once");
			ctx.Check(Standing(ctx, "watch") <= Table().crimes.at("trespass").reputation + 0.01f, "the watch holds the trespass against him (%.0f)", Standing(ctx, "watch"));
		}

		// He leaves in time: it thanks him and nothing more happens.
		void TrespassLeaveResolves(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted");
			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", gate.guard->Id) >= 0.0; }, 20.0f), "the guard warns him");

			ctx.puppet.MoveTo(gate.beyond, Posture::Walk);
			const bool thanked = ctx.WaitUntil([&] { return BarkTime("confront_thanks", gate.guard->Id) >= 0.0; }, 12.0f);
			ctx.Check(thanked, "it thanks him when he is out");

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 15.0f), "and there is no fight");
			ctx.Check(gate.guard->GetMind().alert <= NpcAlert::Wary && gate.guard->GetMind().TopConcern() == nullptr, "it has nothing left to look into (%s)", NpcAlertName(gate.guard->GetMind().alert));
			ctx.Check(Standing(ctx, "watch") > Table().standing.hostileAt, "he is no outlaw (%.0f)", Standing(ctx, "watch"));
		}

		// He comes back soon after: no second warning, a fight.
		void TrespassReturnEscalates(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted");
			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", gate.guard->Id) >= 0.0; }, 20.0f), "the guard warns him");

			ctx.puppet.MoveTo(gate.beyond, Posture::Walk);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_thanks", gate.guard->Id) >= 0.0; }, 12.0f), "it thanks him when he is out");
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(3.0f);

			ctx.puppet.MoveTo(gate.spot, Posture::Walk);
			const double back = Time::GameTime;
			const bool fight = ctx.WaitUntil([&] { return Fighting(ctx); }, 20.0f);
			ctx.Metric("seconds_to_fight_after_return", Time::GameTime - back);
			ctx.Check(fight, "he is a hostile at once when he comes back (%.1f s)", Time::GameTime - back);
			ctx.Check(Barks("confront_warn", gate.guard->Id) == 1, "with no second warning");
		}

		// He comes back long after the warning is forgotten: it is a new warning.
		void TrespassReturnLateWarnsAgain(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted");
			const NpcConfrontTuning& confront = gate.guard->GetProfile().confront;

			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", gate.guard->Id) >= 0.0; }, 20.0f), "the guard warns him");

			ctx.puppet.MoveTo(gate.beyond, Posture::Walk);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_thanks", gate.guard->Id) >= 0.0; }, 12.0f), "it thanks him when he is out");

			// Out of its sight for longer than the window.
			ctx.puppet.Park(gate.spot + Kit::FarAway);
			ctx.Wait(confront.returnWindow + 10.0f);

			ctx.puppet.TeleportTo(gate.spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Barks("confront_warn", gate.guard->Id) >= 2; }, 20.0f), "it warns him again");
			ctx.Check(Fighting(ctx) == false || Time::GameTime - BarkTime("confront_warn", gate.guard->Id, 1) < 1.0, "and does not fight at once");
		}

		// ── Zones ────────────────────────────────────────────────────────────────────────────────────────────────────

		// A hostile zone: no words, the guard fights a stranger as soon as it knows him.
		void HostileZoneAttacks(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "hostile");
			Enter(ctx, gate);

			const bool fight = ctx.WaitUntil([&] { return Fighting(ctx); }, 20.0f);
			ctx.Check(fight, "the guard fights an unarmed stranger in a hostile zone");
			ctx.Check(Barks("confront_warn", gate.guard->Id) == 0, "without a word of warning");
		}

		// A public zone, and ground with no zone at all: a stranger is nobody to worry about (a watchman's default is a fight on sight
		// in unzoned ground, so the control is a zoned one).
		void PublicZoneIsFine(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate);

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false && Barks("confront_warn") == 0; }, 25.0f), "nothing happens to an unarmed stranger in a public zone");
			ctx.Check(Meter(ctx, *gate.guard) < Table().suspicion.restricted || Meter(ctx, *gate.guard) <= 0.55f, "the guard has no suspicion of him (%.2f)", Meter(ctx, *gate.guard));
			ctx.Check(Standing(ctx, "watch") == 0.0f, "and he has no record (%.0f)", Standing(ctx, "watch"));
		}

		// A bad name makes a hostile of him anywhere: the same stranger is fine with a good one.
		void StandingMakesHostile(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			NpcDirector::Get()->ChangeReputation(ctx.puppet.Id(), "watch", -20.0f);
			Enter(ctx, gate);
			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 20.0f), "a small black mark (%.0f) is not enough", Standing(ctx, "watch"));

			ctx.puppet.Park(gate.spot + Kit::FarAway);
			ctx.Wait(10.0f);

			NpcDirector::Get()->ChangeReputation(ctx.puppet.Id(), "watch", Table().standing.hostileAt - Standing(ctx, "watch") - 10.0f);
			ctx.puppet.TeleportTo(gate.spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Fighting(ctx); }, 20.0f), "an outlaw (%.0f) is fought on sight", Standing(ctx, "watch"));
		}

		// ── Crimes ───────────────────────────────────────────────────────────────────────────────────────────────────

		// A victim near the place, a guard of the watch.
		Npc& SpawnVictim(Ctx& ctx, const Gate& gate)
		{
			glm::vec3 near;
			if (ctx.world.FindClearSpot(gate.spot, 3.0f, Yaw(gate.spot, gate.floor), 90.0f, near, 1.0f) == false)
				ctx.Abort("no place next to the player for a victim");
			return Kit::SpawnGuard(ctx, "victim", FloorOf(near), 0.0f, "", "guard");
		}

		// A murder in front of a guard: it is remembered against him, and he is a hostile.
		void CrimeMurderSeen(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Npc& victim = SpawnVictim(ctx, gate);
			Enter(ctx, gate);
			ctx.Wait(0.5f);

			Slay(ctx, victim);
			ctx.Wait(1.0f);

			const float murder = Table().crimes.at("murder").reputation;
			ctx.Metric("standing_after_murder", Standing(ctx, "watch"));
			ctx.Check(Standing(ctx, "watch") <= murder + 0.01f, "the watch holds it against him (%.0f, the data says %.0f)", Standing(ctx, "watch"), murder);
			ctx.Check(ctx.WaitUntil([&] { return Fighting(ctx); }, 6.0f), "and the guard that saw it fights him");
		}

		// A murder nobody sees: nothing is held against him, not even once the body is found.
		void CrimeMurderUnseen(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");

			glm::vec3 hidden;
			if (ctx.world.FindHiddenSpot(gate.floor + glm::vec3(0.0f, 1.6f, 0.0f), 10.0f, 30.0f, hidden) == false)
				ctx.Abort("no place out of the guard's sight");

			glm::vec3 corner;
			if (ctx.world.FindClearSpot(FloorOf(hidden), 3.0f, 0.0f, 180.0f, corner, 1.0f) == false || ctx.world.HasLineOfSight(gate.floor + glm::vec3(0.0f, 1.6f, 0.0f), corner))
				corner = hidden;

			Npc& victim = Kit::SpawnGuard(ctx, "victim", FloorOf(corner), 0.0f, "", "guard");
			ctx.Wait(1.0f);

			ctx.puppet.SetLoadout(Loadout::Blade);
			ctx.puppet.TeleportTo(FloorOf(hidden));
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(0.5f);

			Slay(ctx, victim);
			ctx.puppet.Park(gate.spot + Kit::FarAway);
			ctx.Wait(10.0f);

			ctx.Check(Standing(ctx, "watch") == 0.0f, "nobody saw who did it (%.0f)", Standing(ctx, "watch"));
			ctx.Check(Fighting(ctx) == false, "so nobody fights him");
			ctx.Check(NpcDirector::Get()->FindSituation(SituationKind::Search, victim.Id) != nullptr || gate.guard->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr,
				"and the guard does not know who it was");
		}

		// A blow seen is a crime of the one who struck it; a blow in a zone that allows it is none.
		void CrimeAssaultSeenAndAllowed(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate, Loadout::Blade);
			ctx.Wait(0.5f);

			Strike(ctx);
			const bool fight = ctx.WaitUntil([&] { return Fighting(ctx); }, 6.0f);
			ctx.Check(fight, "a blow seen makes him a hostile");
			ctx.Check(Standing(ctx, "watch") <= Table().crimes.at("assault").reputation + 0.01f, "and the watch holds it against him (%.0f)", Standing(ctx, "watch"));
		}

		void CrimeAssaultAllowedInZone(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public", "assault brandish");
			Enter(ctx, gate, Loadout::Blade);
			ctx.Wait(0.5f);

			Strike(ctx);
			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 8.0f), "a blow in a zone that allows it is no matter to the guard");
			ctx.Check(Standing(ctx, "watch") == 0.0f, "and not a crime (%.0f)", Standing(ctx, "watch"));
		}

		// A body on the player's shoulders seen is a crime of the one who carries it (13.1); in a zone that allows it, it is none.
		void CrimeBodyCarry(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate);
			ctx.puppet.GetPlayer()->carryingBody = true;

			const bool fight = ctx.WaitUntil([&] { return Fighting(ctx); }, 6.0f);
			ctx.Check(fight, "a body carried makes him a hostile");
			ctx.Check(Standing(ctx, "watch") <= Table().crimes.at("bodyCarry").reputation + 0.01f, "and the watch holds it against him (%.0f)", Standing(ctx, "watch"));
		}

		void CrimeBodyCarryAllowedInZone(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public", "bodyCarry");
			Enter(ctx, gate);
			ctx.puppet.GetPlayer()->carryingBody = true;

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 8.0f), "a body carried where that is allowed is no matter to the guard");
			ctx.Check(Standing(ctx, "watch") == 0.0f, "and not a crime (%.0f)", Standing(ctx, "watch"));
		}

		// ── Weapons (15.3): the same gun is a matter for words in one zone and nothing in another ──────────────────────

		// The player looks away from the NPC (nothing is aimed at it).
		void LookAway(Ctx& ctx, const glm::vec3& from, const glm::vec3& to)
		{
			if (Player* player = ctx.puppet.GetPlayer())
				player->cameraRotation.y = Yaw(from, to) + 180.0f;
		}

		// A civilian that sees a gun drawn is afraid, unless the zone it is in allows it.
		void WeaponFear(Ctx& ctx, const char* allow)
		{
			const Gate gate = StageGate(ctx, "public", allow, "civilian");
			Npc& civilian = *gate.guard;
			civilian.TestMind().fear = 0.0f;

			Enter(ctx, gate, Loadout::Gun);
			LookAway(ctx, gate.spot, gate.floor);
			ctx.Wait(3.0f);

			const NpcFearRules& rules = civilian.GetProfile().fear;
			const float fear = civilian.GetMind().fear;
			ctx.Metric("fear_after_3_s", fear);

			if (std::string(allow).empty())
				ctx.Check(fear >= rules.weaponDrawn, "a gun drawn in a public zone frightens it (%.2f, the data says %.2f at least)", fear, rules.weaponDrawn);
			else
				ctx.Check(fear < 0.05f, "a gun drawn where the zone allows it frightens nobody (%.2f)", fear);
		}

		void WeaponFearPublic(Ctx& ctx) { WeaponFear(ctx, ""); }
		void WeaponFearAllowed(Ctx& ctx) { WeaponFear(ctx, "brandish"); }

		// A guard sees a gun drawn: a warning, and he puts it away.
		void BrandishConfronted(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate, Loadout::Gun);
			LookAway(ctx, gate.spot, gate.floor);

			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", gate.guard->Id) >= 0.0; }, 20.0f), "the guard warns him about the gun");
			ctx.Check(Fighting(ctx) == false, "and does not shoot at once");

			ctx.puppet.SetLoadout(Loadout::Unarmed);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_thanks", gate.guard->Id) >= 0.0; }, 8.0f), "he puts it away and it thanks him");
			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 15.0f), "and that is the end of it");
			ctx.Check(Standing(ctx, "watch") <= Table().crimes.at("brandish").reputation + 0.01f && Standing(ctx, "watch") > Table().standing.hostileAt, "it is held against him, lightly (%.0f)", Standing(ctx, "watch"));
		}

		// He keeps it out: the warning runs out and it is a fight.
		void BrandishStaysArmed(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate, Loadout::Gun);
			LookAway(ctx, gate.spot, gate.floor);

			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", gate.guard->Id) >= 0.0; }, 20.0f), "the guard warns him about the gun");
			const double warnAt = BarkTime("confront_warn", gate.guard->Id);
			const NpcConfrontTuning& confront = gate.guard->GetProfile().confront;

			const bool fight = ctx.WaitUntil([&] { return Fighting(ctx); }, confront.leaveTime + 6.0f);
			ctx.Metric("seconds_combat_after_warn", Time::GameTime - warnAt);
			ctx.Check(fight, "it fights him when he keeps it out (%.1f s after the warning, the data says %.1f s)", Time::GameTime - warnAt, confront.leaveTime);
		}

		// A zone that allows weapons: nothing is said about a gun there.
		void BrandishAllowedInZone(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public", "brandish");
			Enter(ctx, gate, Loadout::Gun);
			LookAway(ctx, gate.spot, gate.floor);

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false && Barks("confront_warn") == 0; }, 20.0f), "a gun drawn where the zone allows it is not mentioned");
			ctx.Check(Standing(ctx, "watch") == 0.0f, "and it is no crime (%.0f)", Standing(ctx, "watch"));
		}

		// ── Staff and guests (14.2) ────────────────────────────────────────────────────────────────────────────────

		// Staff speak to a stranger in a restricted zone and, when he stays, tell a guard; they never fight.
		void StaffConfrontsThenReports(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted", "", "servant");
			Npc& servant = *gate.guard;
			const NpcConfrontTuning& confront = servant.GetProfile().confront;

			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", servant.Id) >= 0.0; }, 20.0f), "the servant warns him");
			ctx.Check(servant.GetMind().ReportDue() == false, "it has nothing to report while he can still leave");

			const double warnAt = BarkTime("confront_warn", servant.Id);
			ctx.Check(ctx.WaitUntil([&] { return servant.GetMind().ReportDue(); }, confront.leaveTime + 3.0f), "it has to tell a guard when he stays (%.1f s after the warning)", Time::GameTime - warnAt);
			ctx.Metric("seconds_to_report_due", Time::GameTime - warnAt);
			ctx.Check(Fighting(ctx) == false && servant.GetMind().alert < NpcAlert::Combat, "it does not fight him");
			ctx.Check(Barks("confront_final", servant.Id) == 1, "it gave him the last warning too");
			ctx.Check(Standing(ctx, "citizen") <= Table().crimes.at("trespass").reputation + 0.01f, "the citizens hold it against him (%.0f)", Standing(ctx, "citizen"));
		}

		// A guest has nobody to speak to but a guard: it is uneasy, and tells one.
		void GuestFearsAndReports(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted", "", "civilian");
			Npc& guest = *gate.guard;
			guest.TestMind().fear = 0.0f;

			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return guest.GetMind().ReportDue(); }, 20.0f), "the guest has to tell a guard");
			ctx.Check(Barks("confront_warn", guest.Id) == 0, "and does not speak to him");
			ctx.Check(guest.GetMind().fear >= guest.GetProfile().fear.trespass - 0.05f, "it is uneasy (%.2f, the data says %.2f)", guest.GetMind().fear, guest.GetProfile().fear.trespass);
			ctx.Check(Standing(ctx, "citizen") <= Table().crimes.at("trespass").reputation + 0.01f, "the citizens hold it against him (%.0f)", Standing(ctx, "citizen"));
		}

		// ── Crimes: counted once in a while ────────────────────────────────────────────────────────────────────────

		void CrimeCooldown(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			const NpcCrimeTuning& assault = Table().crimes.at("assault");

			Enter(ctx, gate, Loadout::Blade);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(3.0f);
			ctx.Check(std::abs(Standing(ctx, "watch") - assault.reputation) < 0.01f, "one blow, one mark (%.0f, the data says %.0f)", Standing(ctx, "watch"), assault.reputation);

			ctx.Wait(8.0f);
			Strike(ctx);
			ctx.Wait(3.0f);
			ctx.Check(std::abs(Standing(ctx, "watch") - assault.reputation) < 0.01f, "the same crime again within %.0f s counts as the same (%.0f)", assault.cooldown, Standing(ctx, "watch"));

			ctx.Wait(assault.cooldown);
			Strike(ctx);
			ctx.Wait(3.0f);
			ctx.Check(std::abs(Standing(ctx, "watch") - 2.0f * assault.reputation) < 0.01f, "and once the time is up it counts again (%.0f)", Standing(ctx, "watch"));
		}

		// ── Areas (6.4) ────────────────────────────────────────────────────────────────────────────────────────────

		// A named zone is the area of what happens in it: a long hall is wary from end to end, and the ground next to it is not.
		void ZoneAlertFloor(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "", "", "guard");
			if (ctx.world.SpawnZone("hall", gate.spot, glm::vec3(80.0f, 4.0f, 10.0f), "public") == nullptr)
				ctx.Abort("could not spawn a zone");
			ctx.Wait(0.5f);

			const double now = Time::GameTime;
			const glm::vec3 up(0.0f, 1.0f, 0.0f);
			const float radius = NpcSituationTuning::Get().floors.radius;

			NpcDirector::Get()->RaiseAreaEvent(NpcAreaEvent::BodyFound, gate.spot + up, now);

			const glm::vec3 farInside = gate.spot + glm::vec3(radius + 8.0f, 0.0f, 0.0f) + up;
			const glm::vec3 nearOutside = gate.spot + glm::vec3(0.0f, 0.0f, 8.0f) + up;
			ctx.Check(NpcDirector::Get()->FloorAt(farInside, now) == NpcAlert::Wary, "the far end of the hall (%.0f m) is wary: it is one area (%s)", radius + 8.0f, NpcAlertName(NpcDirector::Get()->FloorAt(farInside, now)));
			ctx.Check(NpcDirector::Get()->FloorAt(nearOutside, now) == NpcAlert::Calm, "the ground 8 m outside the hall is not (%s)", NpcAlertName(NpcDirector::Get()->FloorAt(nearOutside, now)));

			// Away from every named zone it is a circle.
			const glm::vec3 open = gate.spot + glm::vec3(0.0f, 0.0f, -(radius + 30.0f));
			NpcDirector::Get()->RaiseAreaEvent(NpcAreaEvent::BodyFound, open + up, now);
			ctx.Check(NpcDirector::Get()->FloorAt(open + glm::vec3(radius * 0.5f, 0.0f, 0.0f) + up, now) == NpcAlert::Wary, "outside any named zone it is the circle: wary inside it");
			ctx.Check(NpcDirector::Get()->FloorAt(open + glm::vec3(radius + 6.0f, 0.0f, 0.0f) + up, now) == NpcAlert::Calm, "and calm beyond it");
		}

		// ── Factions ───────────────────────────────────────────────────────────────────────────────────────────────

		// The table, what a script changes on top of it, and what is saved.
		void RelationsRuntime(Ctx& ctx)
		{
			Kit::SpawnGuard(ctx, "guard", Kit::CleanRoom(ctx), 0.0f);
			ctx.Wait(0.5f);
			NpcDirector& director = *NpcDirector::Get();

			ctx.Check(NpcDirector::RelationOf("watch", "bandit") == NpcRelation::Hostile && NpcDirector::RelationOf("bandit", "watch") == NpcRelation::Hostile, "the watch and the bandits are enemies");
			ctx.Check(NpcDirector::RelationOf("watch", "citizen") == NpcRelation::Friend && NpcDirector::RelationOf("citizen", "watch") == NpcRelation::Friend, "the watch and the citizens are friends");
			ctx.Check(NpcDirector::RelationOf("citizen", "bandit") == NpcRelation::Neutral, "the citizens and the bandits owe each other nothing");
			ctx.Check(NpcDirector::RelationOf("watch", "watch") == NpcRelation::Friend, "a faction is friends with itself");
			ctx.Check(NpcFactionTable::TraitsOf("watch").authority && NpcFactionTable::TraitsOf("citizen").authority == false, "only the watch is an authority");

			director.SetRelation("watch", "citizen", NpcRelation::Hostile);
			ctx.Check(NpcDirector::RelationOf("watch", "citizen") == NpcRelation::Hostile && NpcDirector::RelationOf("citizen", "watch") == NpcRelation::Friend, "a script turns the watch on the citizens, and they do not return it (one way)");

			json saved;
			director.Serialize(saved);
			director.SetRelation("watch", "citizen", NpcRelation::Friend);
			ctx.Check(NpcDirector::RelationOf("watch", "citizen") == NpcRelation::Friend, "and a script mends it");

			director.Deserialize(saved);
			ctx.Check(NpcDirector::RelationOf("watch", "citizen") == NpcRelation::Hostile, "a save keeps what scripts changed");
		}

		// ── Reserves (17.11) ───────────────────────────────────────────────────────────────────────────────────────

		// A guard of the level that is kept for a bell (the map key `reserve`).
		Npc& SpawnReserve(Ctx& ctx, const char* name, const glm::vec3& floor, const char* bell)
		{
			std::map<std::string, std::string> keys;
			keys["profile"] = "guard";
			if (bell[0] != '\0')
				keys["reserve"] = bell;

			Npc* npc = ctx.world.SpawnNpc("npc", name, floor + CentreOffset, 0.0f, keys);
			if (npc == nullptr)
				ctx.Abort("could not spawn the npc %s", name);
			return *npc;
		}

		AlarmPoint& SpawnBell(Ctx& ctx, const glm::vec3& near)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(near, 8.0f, 90.0f, 80.0f, spot) == false)
				ctx.Abort("no open ground 8 m from the start for a bell");

			AlarmPoint* bell = dynamic_cast<AlarmPoint*>(ctx.world.SpawnEntity("alarm_point", "bell", spot, 0.0f, { { "radius", "15" } }));
			if (bell == nullptr)
				ctx.Abort("could not spawn an alarm point");
			return *bell;
		}

		// The first ring of a bell calls the guards that are kept for it, from wherever they are; a guard that is not, and a guard that
		// comes to the place later, are not called.
		void ReservesCalled(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(floor + Kit::FarAway);
			ctx.puppet.SetLoadout(Loadout::Unarmed);

			AlarmPoint& bell = SpawnBell(ctx, floor);
			Npc& ringer = Kit::SpawnGuard(ctx, "ringer", bell.StandingPlace(), 0.0f);

			// Out of its area and out of anybody's sight.
			const std::vector<glm::vec3> eyes = { ringer.observer->position };
			glm::vec3 farSpot;
			if (ctx.world.FindSpotHiddenFromAll(eyes, bell.Position, bell.Radius() + 25.0f, 120.0f, farSpot) == false)
				ctx.Abort("no hidden place beyond the area of the bell");
			glm::vec3 otherSpot;
			if (ctx.world.FindSpotHiddenFromAll(eyes, farSpot, 3.0f, 12.0f, otherSpot) == false)
				otherSpot = farSpot;

			Npc& reserve = SpawnReserve(ctx, "reserve", FloorOf(farSpot), "bell");
			Npc& plain = SpawnReserve(ctx, "plain", FloorOf(otherSpot), "");
			ctx.Wait(1.5f);
			ctx.Check(Flat(farSpot, bell.Position) > bell.Radius() + 10.0f, "the reserve waits %.0f m from the bell, beyond its %.0f m", Flat(farSpot, bell.Position), bell.Radius());

			NpcRecord record;
			record.subject = "intruder_1";
			record.kind = NpcRecordKind::Person;
			record.position = bell.Position + glm::vec3(4.0f, 0.0f, 0.0f);
			record.time = Time::GameTime;
			record.lastSeen = Time::GameTime;
			record.source = NpcRecordSource::Saw;
			record.certainty = 1.0f;
			record.detail = "hostile";
			ringer.TestMind().memory.Remember(record);
			ringer.TestMind().RequestAlarm(bell.Position, record);

			const double rung = Time::GameTime;
			ctx.Check(ctx.WaitUntil([&] { return NpcDirector::Get()->ReservesCalled(bell); }, 3.0f), "ringing the bell calls its reserves");
			ctx.Check(ctx.WaitUntil([&] { return reserve.GetMind().alert >= NpcAlert::Alarmed; }, 3.0f), "the reserve is alarmed (%s)", NpcAlertName(reserve.GetMind().alert));
			ctx.Check(reserve.GetMind().memory.Find("intruder_1", NpcRecordKind::Person) != nullptr, "and knows of the intruder");
			ctx.Check(plain.GetMind().alert == NpcAlert::Calm, "a guard that is not a reserve hears nothing (%s)", NpcAlertName(plain.GetMind().alert));

			// It comes.
			const bool arrived = ctx.WaitUntil([&] { return Flat(reserve.Position, bell.Position) < bell.Radius(); }, 60.0f);
			ctx.Metric("seconds_to_arrive", Time::GameTime - rung);
			ctx.Check(arrived, "the reserve arrives in the bell's area (%.0f s)", Time::GameTime - rung);

			// A reserve that comes to the place after that is not called by the next ring: the call is made once.
			Npc& late = SpawnReserve(ctx, "late", FloorOf(farSpot), "bell");
			ctx.Wait(1.5f);
			ringer.TestMind().RequestAlarm(bell.Position, record);
			ctx.Wait(4.0f);
			ctx.Check(late.GetMind().alert == NpcAlert::Calm, "a second ring does not call it again (%s)", NpcAlertName(late.GetMind().alert));
		}

		// A bell nobody rang calls nobody.
		void ReservesNotCalledWithoutRing(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(floor + Kit::FarAway);
			ctx.puppet.SetLoadout(Loadout::Unarmed);

			AlarmPoint& bell = SpawnBell(ctx, floor);
			Npc& reserve = SpawnReserve(ctx, "reserve", floor, "bell");
			ctx.Wait(10.0f);

			ctx.Check(NpcDirector::Get()->ReservesCalled(bell) == false, "a bell nobody rang calls nobody");
			ctx.Check(reserve.GetMind().alert == NpcAlert::Calm, "the reserve is calm (%s)", NpcAlertName(reserve.GetMind().alert));
		}


		// ── Who is an authority ──────────────────────────────────────────────────────────────────────────────────────

		// A guard's uniform is the faction's, not the profile's: the same profile in the bandits' colours is nobody a civilian turns to.
		void AuthorityIsTheFactions(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(floor + Kit::FarAway);
			ctx.puppet.SetLoadout(Loadout::Unarmed);

			glm::vec3 watchSpot, banditSpot;
			if (ctx.world.FindClearSpot(floor, 10.0f, 0.0f, 180.0f, watchSpot, 1.5f) == false)
				ctx.Abort("no open ground 10 m from the start");
			if (ctx.world.FindClearSpot(floor, 10.0f, Yaw(floor, watchSpot) + 90.0f, 50.0f, banditSpot, 1.5f) == false)
				ctx.Abort("no open ground for the second guard");

			Npc* civilian = ctx.world.SpawnNpc("npc", "civilian", floor + CentreOffset, Yaw(floor, watchSpot), { { "profile", "civilian" } });
			Npc* watch = ctx.world.SpawnNpc("npc", "watch", FloorOf(watchSpot) + CentreOffset, Yaw(watchSpot, floor), { { "profile", "guard" } });
			Npc* bandit = ctx.world.SpawnNpc("npc", "bandit", FloorOf(banditSpot) + CentreOffset, Yaw(banditSpot, floor), { { "profile", "guard" }, { "faction", "bandit" } });
			if (civilian == nullptr || watch == nullptr || bandit == nullptr)
				ctx.Abort("could not spawn the npcs");

			ctx.Check(NpcFactionTable::TraitsOf(watch->GetFractionTag()).authority && NpcFactionTable::TraitsOf(bandit->GetFractionTag()).authority == false,
				"the guard of the watch (%s) is an authority and the one of the bandits (%s) is not", watch->GetFractionTag().c_str(), bandit->GetFractionTag().c_str());

			ctx.Wait(1.5f);
			const NpcRecord* known = civilian->GetMind().NearestAuthority(civilian->Position, Time::GameTime);
			ctx.Check(known != nullptr && known->subject == watch->Id, "the civilian knows the watch's guard");
			// Asked from the bandit's own place, the nearest authority it knows is the other guard, not the one standing there.
			const NpcRecord* nearBandit = civilian->GetMind().NearestAuthority(bandit->Position, Time::GameTime);
			ctx.Check(nearBandit != nullptr && nearBandit->subject == watch->Id, "and does not take the bandit for one");
		}
	}

	void RegisterFactionScenarios()
	{
		Scenario scenario;
		scenario.tier = "factions";
		scenario.timeLimit = 300.0f;
		scenario.watchKnowledge = true;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "factions_trespass_warn_escort_combat", TrespassWarnEscortCombat },
			{ "factions_trespass_leave_resolves", TrespassLeaveResolves },
			{ "factions_trespass_return_escalates", TrespassReturnEscalates },
			{ "factions_trespass_return_late_warns_again", TrespassReturnLateWarnsAgain },
			{ "factions_zone_hostile_attacks", HostileZoneAttacks },
			{ "factions_zone_public_is_fine", PublicZoneIsFine },
			{ "factions_standing_makes_hostile", StandingMakesHostile },
			{ "factions_crime_murder_seen", CrimeMurderSeen },
			{ "factions_crime_murder_unseen", CrimeMurderUnseen },
			{ "factions_crime_assault_seen", CrimeAssaultSeenAndAllowed },
			{ "factions_crime_assault_allowed_in_zone", CrimeAssaultAllowedInZone },
			{ "factions_crime_body_carry", CrimeBodyCarry },
			{ "factions_crime_body_carry_allowed_in_zone", CrimeBodyCarryAllowedInZone },
			{ "factions_crime_cooldown", CrimeCooldown },
			{ "factions_weapon_fear_public", WeaponFearPublic },
			{ "factions_weapon_fear_allowed", WeaponFearAllowed },
			{ "factions_brandish_confronted", BrandishConfronted },
			{ "factions_brandish_stays_armed", BrandishStaysArmed },
			{ "factions_brandish_allowed_in_zone", BrandishAllowedInZone },
			{ "factions_staff_confronts_then_reports", StaffConfrontsThenReports },
			{ "factions_guest_fears_and_reports", GuestFearsAndReports },
			{ "factions_zone_alert_floor", ZoneAlertFloor },
			{ "factions_relations_runtime", RelationsRuntime },
			{ "factions_reserves_called", ReservesCalled },
			{ "factions_reserves_need_a_ring", ReservesNotCalledWithoutRing },
			{ "factions_authority_is_the_factions", AuthorityIsTheFactions }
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
