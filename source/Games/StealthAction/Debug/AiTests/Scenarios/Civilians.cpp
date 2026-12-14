// Tier "civilians" (NPC_AI_DESIGN.md §14, Phase H): what panics a civilian (a shot, violence, a body, a scream) and what the
// panic does (the flight, the one scream), who is a witness and how a witness tells a guard in person (both stand, the guard learns
// what was seen and where, never where the culprit is now, nothing is told when the witness is killed first). The invariant of the
// tier (no knowledge without perception) is checked by the runner.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/Detection/NpcSounds.h"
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
		using Kit::Spawn;
		using Kit::Room;
		using Kit::FindBodySpot;
		using Kit::Yaw;
		using Kit::Aim;
		using Kit::Strike;
		using Kit::Scene;
		using Kit::Stage;
		using Kit::Appear;
		using Kit::Corner;
		using Kit::FindCorner;

		// Kills an NPC the way a hit of the player does.
		void Slay(Ctx& ctx, NpcBase& npc)
		{
			npc.OnDamage(npc.Health + 1000.0f, ctx.puppet.GetPlayer(), nullptr);
		}

		int Barks(const std::string& bark, const std::string& npcId)
		{
			int count = 0;
			for (const CombatCoordinator::BarkEntry& entry : CombatCoordinator::Get()->BarkLog())
			{
				if (entry.bark == bark && entry.npcId == npcId) ++count;
			}
			return count;
		}

		std::string Skill(const NpcBase& npc)
		{
			return npc.CurrentSkillId();
		}

		// The Told records an NPC holds (what it was told by somebody who met it).
		int ToldRecords(const NpcBase& npc)
		{
			int count = 0;
			for (const NpcRecord& record : npc.GetMind().memory.Records())
			{
				if (record.source == NpcRecordSource::Told) ++count;
			}
			return count;
		}

		// The two stand and talk: for how long both of them were in the talking state, and how fast they moved meanwhile.
		struct Talk
		{
			double began = -1.0;
			double ended = -1.0;
			float fastest = 0.0f;
			bool both = false;

			void Observe(Ctx& ctx, const NpcBase& teller, const NpcBase& listener)
			{
				const bool now = teller.GetMind().Talking(Time::GameTime) && listener.GetMind().Talking(Time::GameTime);
				if (now == false) return;

				if (began < 0.0) began = ctx.Now();
				ended = ctx.Now();
				both = true;

				// The first moments are the last steps of the one that was running.
				if (ctx.Now() - began < 0.5) return;

				for (const NpcBase* npc : { &teller, &listener })
				{
					if (const Snapshot* snapshot = ctx.probe.Find(npc->Name))
						fastest = std::max(fastest, snapshot->speed);
				}
			}

			double Seconds() const { return began < 0.0 ? 0.0 : ended - began; }
		};

		// ── The panic (§14.1) ───────────────────────────────────────────────────────────────────────────────────────

		// A gunshot within 25 m panics a civilian; one farther off is heard and panics nobody.
		void FearGunshot(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			NpcBase& civilian = Spawn(ctx, "civilian", floor, 0.0f, "npc_civilian");
			ctx.Wait(2.0f);

			const float panicRange = 25.0f;

			glm::vec3 near, far;
			if (ctx.world.FindClearSpot(floor, panicRange * 0.5f, 0.0f, 180.0f, near, 2.0f) == false)
				ctx.Abort("no open ground %.0f m from the civilian", panicRange * 0.5f);
			if (ctx.world.FindHiddenSpot(civilian.Position, panicRange + 4.0f, panicRange + 12.0f, far) == false)
				ctx.Abort("no place %.0f to %.0f m from the civilian", panicRange + 4.0f, panicRange + 12.0f);

			const double farShot = ctx.Now();
			NpcSounds::Emit(NpcSoundType::Gunshot, far, "shooter_far");
			ctx.Wait(Kit::ReactionTime(Flat(floor, far)));

			ctx.Check(civilian.GetMind().memory.Find("sound:gunshot:shooter_far", NpcRecordKind::Event) != nullptr, "the far shot (%.0f m) is heard", Flat(floor, far));

			// The place a sound is heard from is blurred by how far it came: the rule is about where it was heard.
			const NpcRecord* heard = civilian.GetMind().memory.Find("sound:gunshot:shooter_far", NpcRecordKind::Event);
			const bool inRange = heard != nullptr && Flat(heard->position, civilian.Position) <= panicRange;
			ctx.Check(civilian.GetMind().Panicking() == inRange, "a shot heard %.0f m away panics it only within 25 m (panicking: %s)",
				heard != nullptr ? Flat(heard->position, civilian.Position) : -1.0f, civilian.GetMind().Panicking() ? "yes" : "no");

			NpcSounds::Emit(NpcSoundType::Gunshot, near, "shooter_near");
			ctx.Wait(Kit::ReactionTime(Flat(floor, near)));

			ctx.Check(civilian.GetMind().Panicking(), "a shot %.0f m away panics it", Flat(floor, near));

			const bool away = ctx.WaitUntil([&] { return Skill(civilian) == "flee"; }, 1.0f);
			ctx.Check(away, "and it runs (skill %s)", Skill(civilian).c_str());
			ctx.Check(civilian.GetMind().ReportDue() == false, "a shot it only heard makes it no witness");
			(void)farShot;
		}

		// Violence seen: panic. One scream, the culprit is known, and the civilian runs to a real place and stays out of sight.
		void ViolencePanics(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 60.0f);
			NpcBase& civilian = *scene.civilian;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);

			const double at = ctx.Now();
			double broke = -1.0, fled = -1.0;
			float fastest = 0.0f;
			while (ctx.Now() - at < 4.0)
			{
				ctx.Step();
				if (broke < 0.0 && civilian.GetMind().Panicking()) broke = ctx.Now() - at;
				if (fled < 0.0 && Skill(civilian) == "flee") fled = ctx.Now() - at;
				if (const Snapshot* snapshot = ctx.probe.Find(civilian.Name)) fastest = std::max(fastest, snapshot->speed);
			}

			ctx.Metric("seconds_to_panic", broke);
			ctx.Metric("seconds_to_flee", fled);
			ctx.Metric("flee_speed", fastest);
			const float reaction = Kit::ReactionTime(Flat(scene.floor, scene.puppetFloor));
			ctx.Check(broke >= 0.0 && broke <= reaction, "violence seen is panic once it has reacted (%.2f s, within %.2f s)", broke, reaction);

			const NpcRecord* culprit = civilian.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(culprit != nullptr && culprit->detail == "hostile", "the culprit is known to it");
			ctx.Check(civilian.GetMind().ReportDue(), "and it is a witness");
			ctx.Check(Barks("scream", civilian.Id) == 1, "it screams once (%d)", Barks("scream", civilian.Id));
			ctx.Check(fled >= 0.0 && fled <= reaction + 0.8, "and it runs within %.2f s", fled);
			ctx.Check(fastest >= 4.5f * 0.8f, "at %.1f m/s", fastest);

			// The culprit goes. The place it ran to is a real one, and out of his sight or far from where he was.
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);
			ctx.Wait(8.0f);
			ctx.Check(NavGrid::FindCell(civilian.Position, 2.0f) >= 0, "it ended on the navigation grid");
			const bool away = Flat(civilian.Position, scene.puppetFloor) >= 12.5f || ctx.world.HasLineOfSight(civilian.Position, scene.puppetFloor + CentreOffset) == false;
			ctx.Check(away, "out of his sight or 12 m from where he stood (%.1f m)", Flat(civilian.Position, scene.puppetFloor));
			ctx.Check(Barks("scream", civilian.Id) == 1, "and it has screamed only once (%d)", Barks("scream", civilian.Id));
		}

		// A body seen: it panics, it cries out, and it runs from it.
		void BodySeen(Ctx& ctx, NpcBodyCause cause)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 spot;
			if (FindBodySpot(ctx, floor, 5.0f, 0.0f, 180.0f, spot) == false)
				ctx.Abort("no place 5 m from the civilian where a body lies in plain view");

			NpcBase& civilian = Spawn(ctx, "civilian", floor, Yaw(floor, spot), "npc_civilian");
			NpcBase& victim = Spawn(ctx, "victim", spot, 0.0f, "npc_guard");
			ctx.Wait(2.0f);

			const glm::vec3 body = victim.Position;
			victim.Kill(cause);

			const double at = ctx.Now();
			while (ctx.Now() - at < 6.0 && civilian.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) == nullptr)
				ctx.Step();
			ctx.Metric("seconds_to_find", ctx.Now() - at);

			ctx.Check(ctx.WaitUntil([&] { return civilian.GetMind().Panicking(); }, 2.0f), "a dead body seen panics it");
			ctx.Check(civilian.GetMind().ReportDue(), "and it is a witness");
			ctx.Check(Barks("body_dead", civilian.Id) == 1, "it cries out (%d)", Barks("body_dead", civilian.Id));

			ctx.Wait(8.0f);
			const float distance = Flat(civilian.Position, body);
			ctx.Metric("distance_from_body", distance);

			ctx.Check(distance >= 9.0f, "it runs from it: %.1f m", distance);
		}

		void FearBody(Ctx& ctx) { BodySeen(ctx, NpcBodyCause::Blade); }

		// Out cold is no scream: it tells a guard, it does not cry out.
		void FearBodyUnconscious(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 spot;
			if (FindBodySpot(ctx, floor, 5.0f, 0.0f, 180.0f, spot) == false)
				ctx.Abort("no place 5 m from the civilian where a body lies in plain view");

			NpcBase& civilian = Spawn(ctx, "civilian", floor, Yaw(floor, spot), "npc_civilian");
			NpcBase& sleeper = Spawn(ctx, "sleeper", spot, 0.0f, "npc_guard");
			ctx.Wait(2.0f);

			sleeper.KnockOut();
			ctx.WaitUntil([&] { return civilian.GetMind().memory.Find(sleeper.Id, NpcRecordKind::Body) != nullptr; }, 6.0f);
			ctx.Check(civilian.GetMind().memory.Find(sleeper.Id, NpcRecordKind::Body) != nullptr, "it found the one who lies out cold");
			ctx.Check(Barks("scream", civilian.Id) == 0 && Barks("body_dead", civilian.Id) == 0, "and does not cry out");
			ctx.Check(civilian.GetMind().ReportDue(), "but it has to tell a guard");
			ctx.Check(ctx.WaitUntil([&] { return civilian.GetMind().Panicking(); }, 2.0f), "and it panics");
		}

		// A scream carries 15 m and panics the civilians within it, after the shout's delay and a moment more the farther away; a guard is not panicked.
		void ScreamByDistance(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			NpcBase& screamer = Spawn(ctx, "screamer", floor, 0.0f, "npc_civilian");

			const float radius = NpcSituationTuning::Get().messages.shout.radius;
			const float delay = NpcSituationTuning::Get().messages.shout.delay; // a shout reaches the others this long after it is made
			const std::vector<float> distances = { 3.0f, 7.0f, 11.0f, 14.0f, 19.0f };

			std::vector<NpcBase*> listeners;
			std::vector<float> startDistance;
			for (size_t i = 0; i < distances.size(); ++i)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, distances[i], 72.0f * static_cast<float>(i), 180.0f, spot, 1.0f) == false)
					ctx.Abort("no open ground %.0f m from the screamer", distances[i]);

				const std::string name = "listener_" + std::to_string(i);
				// They look away from the screamer: what they see of a panic is not what is measured here (it is catching, 25.15).
				listeners.push_back(&Spawn(ctx, name.c_str(), FloorOf(spot), Yaw(floor, FloorOf(spot)), "npc_civilian"));
				startDistance.push_back(Flat(FloorOf(spot), floor));
			}

			glm::vec3 guardSpot;
			if (ctx.world.FindClearSpot(floor, 5.0f, 200.0f, 90.0f, guardSpot, 1.0f) == false)
				ctx.Abort("no open ground 5 m from the screamer for a guard");
			NpcBase& guard = Spawn(ctx, "guard", FloorOf(guardSpot), Yaw(FloorOf(guardSpot), floor), "npc_guard");

			ctx.Wait(2.0f);

			// It panics: the scream goes out when the panic starts.
			screamer.TestMind().StartPanic(screamer.Position, Time::GameTime);

			// Each listener panics its own moment after the scream reached it; the ones beyond the shout radius may catch the panic later,
			// from seeing the others run.
			std::vector<double> panicked(listeners.size(), -1.0);
			double screamAt = -1.0;
			const double at = ctx.Now();
			while (ctx.Now() - at < 2.0)
			{
				ctx.Step();
				if (screamAt < 0.0 && screamer.GetMind().Panicking()) screamAt = ctx.Now();
				for (size_t i = 0; i < listeners.size(); ++i)
					if (panicked[i] < 0.0 && listeners[i]->GetMind().Panicking()) panicked[i] = ctx.Now();
			}

			for (size_t i = 0; i < listeners.size(); ++i)
			{
				const std::string metric = "seconds_to_panic_at_" + std::to_string(static_cast<int>(distances[i])) + "m";
				ctx.Metric(metric, panicked[i] < 0.0 || screamAt < 0.0 ? -1.0 : panicked[i] - screamAt);

				if (startDistance[i] < radius)
				{
					ctx.Check(panicked[i] >= 0.0, "%.0f m from the scream it panics (%.2f s)", startDistance[i], panicked[i]);
					ctx.Check(panicked[i] >= 0.0 && screamAt >= 0.0 && panicked[i] - screamAt <= delay + Kit::ReactionTime(startDistance[i]),
						"%.0f m from the scream it panics within %.2f s of the scream (%.2f s)", startDistance[i], delay + Kit::ReactionTime(startDistance[i]), panicked[i] - screamAt);
				}
				else
				{
					ctx.Check(panicked[i] < 0.0 || screamAt < 0.0 || panicked[i] - screamAt > delay + Kit::ReactionTime(radius),
						"%.0f m from the scream it does not panic at once (it may catch the panic later)", startDistance[i]);
				}
			}

			ctx.Check(guard.GetMind().Panicking() == false, "a guard 5 m away does not panic");
			ctx.Check(Barks("scream", screamer.Id) == 1, "one scream");
		}

		// The ones that run from one danger are one Panic situation with one flee field: they come out of it away from the danger and not stacked
		// on one spot (the field and the push of the neighbours, 25.15).
		void PanicSharesPlaces(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 danger;
			if (ctx.world.FindClearSpot(floor, 7.0f, 0.0f, 180.0f, danger, 1.0f) == false)
				ctx.Abort("no open ground 7 m from the civilians");

			std::vector<NpcBase*> crowd;
			for (int i = 0; i < 3; ++i)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(floor, 1.2f * static_cast<float>(i), Yaw(floor, danger) + 180.0f, 180.0f, spot, 1.0f) == false)
					spot = floor + CentreOffset;

				const std::string name = "civilian_" + std::to_string(i);
				crowd.push_back(&Spawn(ctx, name.c_str(), i == 0 ? floor : FloorOf(spot), Yaw(floor, danger), "npc_civilian"));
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
			for (NpcBase* npc : crowd)
			{
				npc->TestMind().memory.Remember(culprit);
				npc->TestMind().StartPanic(npc->Position, Time::GameTime);
			}

			ctx.Check(ctx.WaitUntil([&] { return CombatCoordinator::Get()->FindSituation(SituationKind::Panic, "intruder_1") != nullptr; }, 2.0f), "a Panic situation opens");

			ctx.Wait(1.5f);
			const NpcSituation* situation = CombatCoordinator::Get()->FindSituation(SituationKind::Panic, "intruder_1");
			ctx.Check(situation != nullptr && situation->Members().size() == 3, "all %d are in it", situation ? static_cast<int>(situation->Members().size()) : 0);

			// Where each of them ends up.
			ctx.Wait(8.0f);
			float closest = 1.0e9f;
			for (size_t i = 0; i < crowd.size(); ++i)
			{
				for (size_t j = i + 1; j < crowd.size(); ++j)
					closest = std::min(closest, Flat(crowd[i]->Position, crowd[j]->Position));
			}

			ctx.Metric("closest_pair", closest);
			ctx.Check(closest >= 0.5f, "they do not end up on one spot: at least %.1f m apart (%.1f m)", 0.5f, closest);

			float nearest = 1.0e9f;
			for (const NpcBase* npc : crowd)
				nearest = std::min(nearest, Flat(npc->Position, FloorOf(danger)));
			ctx.Check(nearest >= 10.0f, "and away from it (%.1f m at the nearest)", nearest);
		}

		// ── Witnesses ────────────────────────────────────────────────────────────────────────────────────────────────

		// The tale as the guard gets it: what the civilian saw and where, told face to face with both standing; never where the culprit is.
		void WitnessReports(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			NpcBase& civilian = *scene.civilian;
			NpcBase& guard = *scene.guard;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.0f);

			// He is gone before it gets to the guard: the guard cannot be told where he is. (It reacts a moment after what it sees, and still has
			// him in view when he goes: what it saw is what it knows once he is out of sight.)
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);
			ctx.Wait(0.5f);

			const NpcRecord* seen = civilian.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(seen != nullptr && seen->detail == "hostile", "the civilian saw who did it");
			if (seen == nullptr) return;

			const glm::vec3 where = seen->position;
			const double when = seen->time;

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

		// §22.5: a loud kill in front of a civilian. It runs to a guard; the player kills it on the way; nothing is reported.
		void WitnessKilledOnTheWay(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			NpcBase& civilian = *scene.civilian;
			NpcBase& guard = *scene.guard;

			glm::vec3 victimSpot;
			if (ctx.world.FindClearSpot(scene.puppetFloor, 3.0f, 0.0f, 180.0f, victimSpot, 1.0f) == false)
				ctx.Abort("no open ground beside the player for a victim");
			NpcBase& victim = Spawn(ctx, "victim", FloorOf(victimSpot), 0.0f, "npc_guard");
			victim.Position = victim.Position; // placed by the spawn
			ctx.Wait(1.0f);

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			ctx.puppet.Shoot();
			Slay(ctx, victim);

			// The player goes; the civilian knows who did it and runs to the guard once its panic is over (the hunt for him, then the calm time).
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);
			const double at = ctx.Now();
			ctx.WaitUntil([&] { return Skill(civilian) == "report"; }, 120.0f);
			ctx.Check(Skill(civilian) == "report", "the civilian runs to the guard (%.1f s after the shot)", ctx.Now() - at);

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
			ctx.Check(CombatCoordinator::Get()->PendingMessages() == 0, "and no message of the dead civilian is on its way");
		}

		// Killed while it talks: the report is on its way for the two seconds the telling takes, and the dead cannot send it.
		void WitnessKilledWhileTalking(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			NpcBase& civilian = *scene.civilian;
			NpcBase& guard = *scene.guard;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.0f);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			const bool talking = ctx.WaitUntil([&] { return civilian.GetMind().Talking(Time::GameTime) && guard.GetMind().Talking(Time::GameTime); }, 60.0f);
			ctx.Check(talking, "the civilian reaches the guard and they stand to talk");
			if (talking == false) return;

			ctx.Wait(0.8f);
			ctx.Check(CombatCoordinator::Get()->PendingMessages() >= 1, "the report is on its way (%d message)", CombatCoordinator::Get()->PendingMessages());
			Slay(ctx, civilian);

			ctx.Wait(5.0f);
			ctx.Check(ToldRecords(guard) == 0, "the dead tell nothing: the guard was told %d things", ToldRecords(guard));
			ctx.Check(guard.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr, "and knows nothing of the culprit");
		}

		// A body found by a civilian: the scream tells the ones who are near, the report tells the guard, who goes and looks to the body.
		void BodyWitnessReports(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 4.5f, 15.0f, true);
			NpcBase& civilian = *scene.civilian;
			NpcBase& guard = *scene.guard;

			NpcBase& victim = *scene.victim;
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

		// The tale a witness tells carries the crime: the citizens know of it at once, the watch when the guard is told. The witness icon
		// is on while the civilian has the news and is on its way to tell it, and at no other time.
		void WitnessIconAndToldCrime(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			NpcBase& civilian = *scene.civilian;
			NpcBase& guard = *scene.guard;
			const std::string culprit = ctx.puppet.Id();

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			ctx.Check(civilian.IsWitnessAbout(culprit) == false, "no icon before anything happened");

			Strike(ctx);
			ctx.Wait(1.0f);
			ctx.Check(KnowsCrime(ctx, "citizen", "assault"), "the citizens know of the blow at once");
			ctx.Check(KnowsCrime(ctx, "watch") == false, "the watch does not know yet");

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
			ctx.Check(KnowsCrime(ctx, "watch", "assault"), "and the watch knows of the blow");
		}

		// The witness is silenced before it tells: the watch never learns who it was.
		void WitnessSilencedLeavesTheWatchIgnorant(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 70.0f);
			NpcBase& civilian = *scene.civilian;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.0f);
			ctx.Check(KnowsCrime(ctx, "citizen"), "the civilian saw it");

			Slay(ctx, civilian);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);
			ctx.Wait(25.0f);

			ctx.Check(KnowsCrime(ctx, "watch") == false, "the watch knows nothing of it");
			ctx.Check(scene.guard->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr, "and the guard has no record of him");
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
				NpcBase& npc = Spawn(ctx, name.c_str(), FloorOf(spot), 0.0f, "npc_guard");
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
			{ "civilians_fear_violence_panic", ViolencePanics },
			{ "civilians_fear_body", FearBody },
			{ "civilians_fear_body_unconscious", FearBodyUnconscious },
			{ "civilians_scream_by_distance", ScreamByDistance },
			{ "civilians_panic_shares_places", PanicSharesPlaces },
			{ "civilians_witness_reports", WitnessReports },
			{ "civilians_witness_killed_on_the_way", WitnessKilledOnTheWay },
			{ "civilians_witness_killed_while_talking", WitnessKilledWhileTalking },
			{ "civilians_body_witness_reports", BodyWitnessReports },
			{ "civilians_guard_recognised_at_range", GuardRecognisedAtRange },
			{ "civilians_witness_icon_and_told_crime", WitnessIconAndToldCrime },
			{ "civilians_witness_silenced", WitnessSilencedLeavesTheWatchIgnorant },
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
