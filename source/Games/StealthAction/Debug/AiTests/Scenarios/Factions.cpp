// Tier "factions": M5 of NPC_AI_DESIGN.md (§14.2, §15, §17.11, Phase I). Who is a stranger where (zones), what an NPC does about one
// (warn, escort out, then fight; staff and guests), what the same act is in different zones, who learns of a crime, the reserves a bell
// calls, the relations between factions and the witness icon.
//
// Every number a check compares against comes from GameData/ai/*.json, with a tolerance for the update granularity. The map
// has no zones of its own: each scenario builds the ones it needs (World::SpawnZone), the way a brush of a map would.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/AlarmPoint.h"
#include "../../../Entities/Npc/AreaZone.h"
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
			for (const CombatCoordinator::BarkEntry& entry : CombatCoordinator::Get()->BarkLog())
			{
				if (entry.bark == bark && (npcId.empty() || entry.npcId == npcId) && seen++ == nth) return entry.time;
			}
			return -1.0;
		}

		int Barks(const std::string& bark, const std::string& npcId = "")
		{
			int count = 0;
			for (const CombatCoordinator::BarkEntry& entry : CombatCoordinator::Get()->BarkLog())
			{
				if (entry.bark == bark && (npcId.empty() || entry.npcId == npcId)) ++count;
			}
			return count;
		}

		bool Fighting(Ctx& ctx)
		{
			return CombatCoordinator::Get()->FindSituation(SituationKind::Combat, ctx.puppet.Id()) != nullptr;
		}

		// Whether an NPC of this faction holds a record of a crime of the player (of this crime, or any when it is empty): what the faction knows of him (15.4).
		bool KnowsCrime(Ctx& ctx, const char* faction, const std::string& crime = "")
		{
			const std::string culprit = ":" + ctx.puppet.Id();
			for (const NpcBase* npc : ctx.world.Npcs())
			{
				if (npc->GetFractionTag() != faction) continue;
				for (const NpcRecord& record : npc->GetMind().memory.Records())
				{
					const bool his = record.subject.size() >= culprit.size() && record.subject.compare(record.subject.size() - culprit.size(), culprit.size(), culprit) == 0;
					if (record.kind == NpcRecordKind::Crime && his && (crime.empty() || record.detail == crime)) return true;
				}
			}
			return false;
		}

		// The value of the meter this NPC shows for the puppet (the HUD's), 0 when none.
		float Meter(Ctx& ctx, const NpcBase& npc)
		{
			for (const NpcBase::HudMeter& meter : npc.GetHudMeters())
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

		void Slay(Ctx& ctx, NpcBase& npc)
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
			NpcBase* guard = nullptr;
			AreaZone* zone = nullptr;
		};

		const glm::vec3 ZoneSize(8.0f, 4.0f, 8.0f);

		// `zoneType` "" for no zone at all. `guardDistance` is how far the guard stands from the place.
		Gate StageGate(Ctx& ctx, const char* zoneType, const char* allow = "", const char* className = "npc_guard", float guardDistance = 9.0f, const char* zoneName = "")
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
				gate.zone = ctx.world.SpawnZone(zoneName, gate.spot, ZoneSize, zoneType, allow);
				if (gate.zone == nullptr)
					ctx.Abort("could not spawn a zone");
			}

			// No post: it stands where it is and looks (a guard that walks back to a post turns its back on the place).
			gate.guard = &Kit::SpawnGuard(ctx, "guard", gate.floor, Yaw(gate.floor, gate.spot), "", className);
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
			ctx.Check(KnowsCrime(ctx, "watch", "trespass"), "the watch knows of the trespass");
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

		// A public zone: a stranger who commits no crime is nobody to worry about.
		void PublicZoneIsFine(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate);

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false && Barks("confront_warn") == 0; }, 25.0f), "nothing happens to an unarmed stranger in a public zone");
			ctx.Check(Meter(ctx, *gate.guard) <= 0.01f, "the guard has no suspicion of him (%.2f)", Meter(ctx, *gate.guard));
			ctx.Check(KnowsCrime(ctx, "watch") == false, "and he has no record");
		}

		// ── Crimes ───────────────────────────────────────────────────────────────────────────────────────────────────

		// A victim near the place, a guard of the watch.
		NpcBase& SpawnVictim(Ctx& ctx, const Gate& gate)
		{
			glm::vec3 near;
			if (ctx.world.FindClearSpot(gate.spot, 3.0f, Yaw(gate.spot, gate.floor), 90.0f, near, 1.0f) == false)
				ctx.Abort("no place next to the player for a victim");
			return Kit::SpawnGuard(ctx, "victim", FloorOf(near), 0.0f, "", "npc_guard");
		}

		// A murder in front of a guard: it is remembered against him, and he is a hostile.
		void CrimeMurderSeen(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			NpcBase& victim = SpawnVictim(ctx, gate);
			Enter(ctx, gate);
			ctx.Wait(0.5f);

			Slay(ctx, victim);
			ctx.Wait(1.0f);

			ctx.Check(KnowsCrime(ctx, "watch", "murder"), "the watch knows of the murder");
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

			NpcBase& victim = Kit::SpawnGuard(ctx, "victim", FloorOf(corner), 0.0f, "", "npc_guard");
			ctx.Wait(1.0f);

			ctx.puppet.SetLoadout(Loadout::Blade);
			ctx.puppet.TeleportTo(FloorOf(hidden));
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(0.5f);

			Slay(ctx, victim);
			ctx.puppet.Park(gate.spot + Kit::FarAway);
			ctx.Wait(10.0f);

			ctx.Check(KnowsCrime(ctx, "watch") == false, "nobody saw who did it");
			ctx.Check(Fighting(ctx) == false, "so nobody fights him");
			ctx.Check(CombatCoordinator::Get()->FindSituation(SituationKind::Search, victim.Id) != nullptr || gate.guard->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr,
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
			ctx.Check(KnowsCrime(ctx, "watch", "assault"), "and the watch knows of it");
		}

		void CrimeAssaultAllowedInZone(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public", "assault brandish");
			Enter(ctx, gate, Loadout::Blade);
			ctx.Wait(0.5f);

			Strike(ctx);
			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 8.0f), "a blow in a zone that allows it is no matter to the guard");
			ctx.Check(KnowsCrime(ctx, "watch") == false, "and not a crime");
		}

		// A body on the player's shoulders seen is a crime of the one who carries it (13.1); in a zone that allows it, it is none.
		void CrimeBodyCarry(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public");
			Enter(ctx, gate);
			ctx.puppet.GetPlayer()->carryingBody = true;

			const bool fight = ctx.WaitUntil([&] { return Fighting(ctx); }, 6.0f);
			ctx.Check(fight, "a body carried makes him a hostile");
			ctx.Check(KnowsCrime(ctx, "watch", "bodyCarry"), "and the watch knows of it");
		}

		void CrimeBodyCarryAllowedInZone(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "public", "bodyCarry");
			Enter(ctx, gate);
			ctx.puppet.GetPlayer()->carryingBody = true;

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 8.0f), "a body carried where that is allowed is no matter to the guard");
			ctx.Check(KnowsCrime(ctx, "watch") == false, "and not a crime");
		}

		// ── Weapons (15.3): the same gun is a matter for words in one zone and nothing in another ──────────────────────

		// The player looks away from the NPC (nothing is aimed at it).
		void LookAway(Ctx& ctx, const glm::vec3& from, const glm::vec3& to)
		{
			if (Player* player = ctx.puppet.GetPlayer())
				player->cameraRotation.y = Yaw(from, to) + 180.0f;
		}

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
			ctx.Check(KnowsCrime(ctx, "watch", "brandish"), "the watch knows of the brandish");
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
			ctx.Check(KnowsCrime(ctx, "watch") == false, "and it is no crime");
		}

		// ── Staff and guests (14.2) ────────────────────────────────────────────────────────────────────────────────

		// A guest has nobody to speak to but a guard: it tells one.
		void GuestFearsAndReports(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "restricted", "", "npc_civilian");
			NpcBase& guest = *gate.guard;

			Enter(ctx, gate);
			ctx.Check(ctx.WaitUntil([&] { return guest.GetMind().ReportDue(); }, 20.0f), "the guest has to tell a guard");
			ctx.Check(Barks("confront_warn", guest.Id) == 0, "and does not speak to him");
			ctx.Check(KnowsCrime(ctx, "citizen", "trespass"), "the citizens know of the trespass");
		}

		// ── Factions ───────────────────────────────────────────────────────────────────────────────────────────────

		// The table, what a script changes on top of it, and what is saved.
		void RelationsRuntime(Ctx& ctx)
		{
			Kit::SpawnGuard(ctx, "guard", Kit::CleanRoom(ctx), 0.0f);
			ctx.Wait(0.5f);
			CombatCoordinator& director = *CombatCoordinator::Get();

			ctx.Check(CombatCoordinator::RelationOf("watch", "bandit") == NpcRelation::Hostile && CombatCoordinator::RelationOf("bandit", "watch") == NpcRelation::Hostile, "the watch and the bandits are enemies");
			ctx.Check(CombatCoordinator::RelationOf("watch", "citizen") == NpcRelation::Friend && CombatCoordinator::RelationOf("citizen", "watch") == NpcRelation::Friend, "the watch and the citizens are friends");
			ctx.Check(CombatCoordinator::RelationOf("citizen", "bandit") == NpcRelation::Neutral, "the citizens and the bandits owe each other nothing");
			ctx.Check(CombatCoordinator::RelationOf("watch", "watch") == NpcRelation::Friend, "a faction is friends with itself");
			ctx.Check(NpcFactionTable::TraitsOf("watch").authority && NpcFactionTable::TraitsOf("citizen").authority == false, "only the watch is an authority");

			director.SetRelation("watch", "citizen", NpcRelation::Hostile);
			ctx.Check(CombatCoordinator::RelationOf("watch", "citizen") == NpcRelation::Hostile && CombatCoordinator::RelationOf("citizen", "watch") == NpcRelation::Friend, "a script turns the watch on the citizens, and they do not return it (one way)");

			json saved;
			director.Serialize(saved);
			director.SetRelation("watch", "citizen", NpcRelation::Friend);
			ctx.Check(CombatCoordinator::RelationOf("watch", "citizen") == NpcRelation::Friend, "and a script mends it");

			director.Deserialize(saved);
			ctx.Check(CombatCoordinator::RelationOf("watch", "citizen") == NpcRelation::Hostile, "a save keeps what scripts changed");
		}

		// ── Reserves (17.11) ───────────────────────────────────────────────────────────────────────────────────────

		// A guard of the level that is kept for a bell (the map key `reserve`).
		NpcBase& SpawnReserve(Ctx& ctx, const char* name, const glm::vec3& floor, const char* bell)
		{
			std::map<std::string, std::string> keys;
			if (bell[0] != '\0')
				keys["reserve"] = bell;

			NpcBase* npc = ctx.world.SpawnNpc("npc_guard", name, floor + CentreOffset, 0.0f, keys);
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
			NpcBase& ringer = Kit::SpawnGuard(ctx, "ringer", bell.StandingPlace(), 0.0f);

			// Out of its area and out of anybody's sight.
			const std::vector<glm::vec3> eyes = { ringer.observer->position };
			glm::vec3 farSpot;
			if (ctx.world.FindSpotHiddenFromAll(eyes, bell.Position, bell.Radius() + 25.0f, 120.0f, farSpot) == false)
				ctx.Abort("no hidden place beyond the area of the bell");
			glm::vec3 otherSpot;
			if (ctx.world.FindSpotHiddenFromAll(eyes, farSpot, 3.0f, 12.0f, otherSpot) == false)
				otherSpot = farSpot;

			NpcBase& reserve = SpawnReserve(ctx, "reserve", FloorOf(farSpot), "bell");
			NpcBase& plain = SpawnReserve(ctx, "plain", FloorOf(otherSpot), "");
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
			ctx.Check(ctx.WaitUntil([&] { return CombatCoordinator::Get()->ReservesCalled(bell); }, 3.0f), "ringing the bell calls its reserves");
			ctx.Check(ctx.WaitUntil([&] { return reserve.GetMind().alert >= NpcAlert::Alarmed; }, 3.0f), "the reserve is alarmed (%s)", NpcAlertName(reserve.GetMind().alert));
			ctx.Check(reserve.GetMind().memory.Find("intruder_1", NpcRecordKind::Person) != nullptr, "and knows of the intruder");
			ctx.Check(plain.GetMind().alert == NpcAlert::Calm, "a guard that is not a reserve hears nothing (%s)", NpcAlertName(plain.GetMind().alert));

			// It comes.
			const bool arrived = ctx.WaitUntil([&] { return Flat(reserve.Position, bell.Position) < bell.Radius(); }, 60.0f);
			ctx.Metric("seconds_to_arrive", Time::GameTime - rung);
			ctx.Check(arrived, "the reserve arrives in the bell's area (%.0f s)", Time::GameTime - rung);

			// A reserve that comes to the place after that is not called by the next ring: the call is made once.
			NpcBase& late = SpawnReserve(ctx, "late", FloorOf(farSpot), "bell");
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
			NpcBase& reserve = SpawnReserve(ctx, "reserve", floor, "bell");
			ctx.Wait(10.0f);

			ctx.Check(CombatCoordinator::Get()->ReservesCalled(bell) == false, "a bell nobody rang calls nobody");
			ctx.Check(reserve.GetMind().alert == NpcAlert::Calm, "the reserve is calm (%s)", NpcAlertName(reserve.GetMind().alert));
		}


		// ── Who is an authority ──────────────────────────────────────────────────────────────────────────────────────

		// A guard's uniform is the faction's, not the class's: the same guard in the bandits' colours is nobody a civilian turns to.
		// ── The old crimes (NpcCrimes.h) and who a zone is for ──────────────────────────────────────────────────────

		// A watch guard is neutral to a stranger who does nothing wrong, wherever he stands: no suspicion, no fight.
		void NeutralWithoutCrime(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "");
			Enter(ctx, gate);

			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 20.0f), "the guard leaves an unarmed stranger in plain view alone");
			ctx.Check(Meter(ctx, *gate.guard) <= 0.01f, "and has no suspicion of him (%.2f)", Meter(ctx, *gate.guard));
		}

		// A hostile zone is its owners' business: one the bandits own is nothing to a watch guard, one the watch owns is a fight.
		void ZoneOwners(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "");
			if (ctx.world.SpawnZone("hideout", gate.spot, ZoneSize, "hostile", "", "", "bandit") == nullptr)
				ctx.Abort("could not spawn a zone");

			Enter(ctx, gate);
			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 15.0f), "a watch guard does nothing about a stranger in the bandits' hideout");

			if (ctx.world.SpawnZone("barracks", gate.spot, ZoneSize, "hostile", "", "", "watch") == nullptr)
				ctx.Abort("could not spawn a zone");

			ctx.Check(ctx.WaitUntil([&] { return Fighting(ctx); }, 20.0f), "in a hostile zone of the watch he fights him");
		}

		// Seen standing beside a body the guard can see (the old NearBody crime): he is taken for the killer, and fought.
		void CrimeNearBody(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "");

			NpcBase& victim = Kit::Spawn(ctx, "victim", gate.spot, 0.0f, "npc_civilian");
			ctx.Wait(0.5f);
			victim.OnDamage(1000.0f, nullptr);
			ctx.Wait(3.0f);

			glm::vec3 beside;
			if (ctx.world.FindClearSpot(gate.spot, 2.0f, Yaw(gate.spot, gate.floor), 60.0f, beside, 0.5f) == false)
				ctx.Abort("no open ground beside the body");

			ctx.puppet.SetLoadout(Loadout::Unarmed);
			ctx.puppet.TeleportTo(FloorOf(beside));
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(ctx.WaitUntil([&] { return Fighting(ctx); }, 15.0f), "a stranger standing over a body the guard sees is fought");
		}

		// Seen beside a shot the guard heard a moment ago (the old WeaponFireSound crime): he is taken for the shooter.
		void CrimeNearShot(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "");
			Enter(ctx, gate);
			ctx.Check(ctx.HoldsFor([&] { return Fighting(ctx) == false; }, 5.0f), "nothing happens to him at first");

			ctx.puppet.Emit(NpcSoundType::Gunshot);
			ctx.Check(ctx.WaitUntil([&] { return Fighting(ctx); }, 12.0f), "a shot where he stands makes the guard fight him");
		}

		// A friend down or reeling from a blow draws a guard over to him (the old NpcInTrouble).
		void InTroubleDrawsGuard(Ctx& ctx)
		{
			const Gate gate = StageGate(ctx, "");
			NpcBase& hurt = Kit::Spawn(ctx, "hurt", gate.spot, Yaw(gate.spot, gate.beyond), "npc_guard");
			ctx.Wait(2.0f);

			const float before = Flat(gate.guard->Position, hurt.Position);
			hurt.OnDamage(20.0f, nullptr);
			ctx.Check(ctx.WaitUntil([&] { return hurt.InPain(); }, 0.5f), "the blow stuns his friend");
			ctx.Check(ctx.WaitUntil([&] { return Flat(gate.guard->Position, hurt.Position) < before - 3.0f; }, 15.0f),
				"the guard goes over to him (%.1f m away at first, %.1f m now)", before, Flat(gate.guard->Position, hurt.Position));
		}

		// ── The suspicious tag: a strange-looking person is eyed ─────────────────────────────────────────────────────

		// The value of the guard's real meter for the puppet (the Mind's own; the HUD's hides a meter that is only eyeing).
		float RealMeter(Ctx& ctx, const NpcBase& npc)
		{
			return npc.GetMind().MeterValue(ctx.puppet.Id());
		}

		// A crouched player is a strange-looking person: a guard within eye range eyes him (its head on him, the meter up to
		// eyeLevel of identify, silently), and a crime seen from there identifies him faster than the same crime from a zero meter.
		void SuspiciousIsEyeed(Ctx& ctx)
		{
			const NpcMeterTuning& meterTuning = NpcPerceptionTuning::Get().meter;
			const float cap = Table().suspicion.eyeLevel * meterTuning.identify;

			const Gate gate = StageGate(ctx, "");
			const std::string routine = gate.guard->CurrentSkillId();

			// Crouched and visible at 7 m: the guard's gaze is on him within 3 s.
			ctx.puppet.TeleportTo(gate.spot);
			ctx.puppet.Hold(Posture::CrouchStill);

			ctx.Check(ctx.WaitUntil([&] { return Kit::GazeError(*gate.guard, ctx.puppet.Position() + glm::vec3(0.0f, 1.0f, 0.0f)) <= 25.0f; }, 3.0f),
				"the guard's gaze is on the crouched stranger within 3 s");

			// Over 10 s the meter rises above 0.4 of identify and never above the cap.
			float peak = 0.0f;
			bool abovePointFour = false;
			const double eyeStart = Time::GameTime;
			while (Time::GameTime - eyeStart < 10.0)
			{
				ctx.Step();
				const float value = RealMeter(ctx, *gate.guard);
				peak = std::max(peak, value);
				abovePointFour = abovePointFour || value > 0.4f * meterTuning.identify;
			}

			ctx.Metric("eye_peak", peak);
			ctx.Check(abovePointFour, "the meter of the crouched stranger rises above 0.4 of identify (peak %.2f)", peak);
			ctx.Check(peak <= cap + 0.02f, "and never above the cap (%.2f, peak %.2f)", cap, peak);
			ctx.Check(Fighting(ctx) == false, "there is no fight");
			ctx.Check(gate.guard->GetMind().TopConcern() == nullptr, "no concern, no investigation");
			ctx.Check(Barks("confront_warn", gate.guard->Id) == 0 && Barks("notice", gate.guard->Id) == 0 && Barks("suspect", gate.guard->Id) == 0,
				"and no bark");
			ctx.Check(KnowsCrime(ctx, "watch") == false, "no crime record");

			bool hudClean = true;
			for (const NpcBase::HudMeter& meter : gate.guard->GetHudMeters())
				if (meter.subject == ctx.puppet.Id())
					hudClean = false;
			ctx.Check(hudClean, "the HUD shows no meter for him");
			ctx.Check(gate.guard->CurrentSkillId() == routine, "it keeps its routine (%s)", gate.guard->CurrentSkillId());

			// He stands up and goes out of sight: the tag is gone and the meter decays.
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Park(gate.floor + Kit::FarAway);
			ctx.Check(ctx.WaitUntil([&] { return RealMeter(ctx, *gate.guard) <= 0.01f; }, 20.0f),
				"the meter decays when the tag is gone (%.2f)", RealMeter(ctx, *gate.guard));

			// Crouched again, but out of eye range (14 m, in its view): no gaze, no meter.
			glm::vec3 farSpot;
			if (ctx.world.FindClearSpot(gate.floor, Table().suspicion.eyeRange + 4.0f, gate.yaw + 40.0f, 20.0f, farSpot, 1.0f) == false)
				ctx.Abort("no open ground beyond the eye range");

			ctx.puppet.TeleportTo(FloorOf(farSpot));
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Wait(1.0f);

			float nearestGaze = 180.0f;
			const double farStart = Time::GameTime;
			while (Time::GameTime - farStart < 3.0)
			{
				ctx.Step();
				nearestGaze = std::min(nearestGaze, Kit::GazeError(*gate.guard, ctx.puppet.Position() + glm::vec3(0.0f, 1.0f, 0.0f)));
			}

			ctx.Metric("far_nearest_gaze", nearestGaze);
			ctx.Check(nearestGaze > 25.0f, "out of range its gaze is not on him (nearest %.0f degrees)", nearestGaze);
			ctx.Check(RealMeter(ctx, *gate.guard) <= 0.02f, "and the meter does not rise (%.2f)", RealMeter(ctx, *gate.guard));

			// Crouched at 7 m again, until the meter is at its cap: a crime seen from there identifies him faster.
			// A shot heard is the crime for this: a violent act and a carried body jump the meter to identify at once
			// (SenseStranger), and a brandish is held at yellow by the offence rule; a heard shot fills from the
			// current value (the crime the existing test factions_crime_near_shot uses).
			ctx.puppet.TeleportTo(gate.spot);
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Check(ctx.WaitUntil([&] { return RealMeter(ctx, *gate.guard) >= cap - 0.03f; }, 20.0f),
				"the meter is at its cap again (%.2f)", RealMeter(ctx, *gate.guard));

			const double crimeAt = Time::GameTime;
			ctx.puppet.Emit(NpcSoundType::Gunshot);
			const bool identifiedFromCap = ctx.WaitUntil([&] { return RealMeter(ctx, *gate.guard) >= meterTuning.identify; }, 20.0f);
			const double fromCap = Time::GameTime - crimeAt;
			ctx.Metric("seconds_identify_from_cap", fromCap);
			ctx.Check(identifiedFromCap, "the crime seen from the cap identifies him");

			// The same crime from a meter at zero: a second guard, fresh, watching him stand. The first guard is down by
			// then: a guard in Combat shares its detection with friends within 7 m of it (NpcShareTuning), and the
			// witness must start with no meter of its own.
			ctx.puppet.Hold(Posture::Still);
			Slay(ctx, *gate.guard);
			ctx.Wait(1.5f);

			glm::vec3 witnessSpot;
			if (ctx.world.FindClearSpot(ctx.puppet.Position(), 7.0f, 0.0f, 360.0f, witnessSpot, 1.0f) == false)
				ctx.Abort("no open ground for the second guard");

			NpcBase& witness = Kit::SpawnGuard(ctx, "witness", FloorOf(witnessSpot), Yaw(witnessSpot, ctx.puppet.Position()));
			ctx.Wait(2.0f);
			ctx.Check(RealMeter(ctx, witness) <= 0.02f, "the second guard starts with no meter (%.2f)", RealMeter(ctx, witness));

			const double crimeAt2 = Time::GameTime;
			ctx.puppet.Emit(NpcSoundType::Gunshot);
			const bool identifiedFromZero = ctx.WaitUntil([&] { return RealMeter(ctx, witness) >= meterTuning.identify; }, 20.0f);
			const double fromZero = Time::GameTime - crimeAt2;
			ctx.Metric("seconds_identify_from_zero", fromZero);
			ctx.Check(identifiedFromZero, "the same crime from a zero meter identifies him too");
			ctx.Check(fromCap < fromZero, "and faster than from the cap (%.2f s against %.2f s)", fromCap, fromZero);
		}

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

			NpcBase* civilian = ctx.world.SpawnNpc("npc_civilian", "civilian", floor + CentreOffset, Yaw(floor, watchSpot));
			NpcBase* watch = ctx.world.SpawnNpc("npc_guard", "watch", FloorOf(watchSpot) + CentreOffset, Yaw(watchSpot, floor));
			NpcBase* bandit = ctx.world.SpawnNpc("npc_bandit", "bandit", FloorOf(banditSpot) + CentreOffset, Yaw(banditSpot, floor));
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
			{ "factions_crime_murder_seen", CrimeMurderSeen },
			{ "factions_crime_murder_unseen", CrimeMurderUnseen },
			{ "factions_crime_assault_seen", CrimeAssaultSeenAndAllowed },
			{ "factions_crime_assault_allowed_in_zone", CrimeAssaultAllowedInZone },
			{ "factions_crime_body_carry", CrimeBodyCarry },
			{ "factions_crime_body_carry_allowed_in_zone", CrimeBodyCarryAllowedInZone },
			{ "factions_brandish_confronted", BrandishConfronted },
			{ "factions_brandish_stays_armed", BrandishStaysArmed },
			{ "factions_brandish_allowed_in_zone", BrandishAllowedInZone },
			{ "factions_guest_fears_and_reports", GuestFearsAndReports },
			{ "factions_relations_runtime", RelationsRuntime },
			{ "factions_reserves_called", ReservesCalled },
			{ "factions_reserves_need_a_ring", ReservesNotCalledWithoutRing },
			{ "factions_authority_is_the_factions", AuthorityIsTheFactions },
			{ "factions_neutral_without_crime", NeutralWithoutCrime },
			{ "factions_zone_owners", ZoneOwners },
			{ "factions_crime_near_body", CrimeNearBody },
			{ "factions_crime_near_shot", CrimeNearShot },
			{ "factions_crime_in_trouble_draws_guard", InTroubleDrawsGuard },
			{ "factions_suspicious_is_eyed", SuspiciousIsEyeed }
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
