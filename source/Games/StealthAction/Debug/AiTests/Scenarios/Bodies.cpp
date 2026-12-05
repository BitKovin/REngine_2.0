// Tier "social", the second half (NPC_AI_DESIGN.md Phase C): bodies and who tends them, a squadmate that is not where it was,
// doors and items that changed, what an event leaves in its area, alarms, barks, reports and the radio, and a save in the
// middle of it all. The invariant of the tier (no knowledge without perception) is checked by the runner on every step.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Enviroment/Door.h"
#include "../../../Entities/Npc/AlarmPoint.h"

#include <AiPerception/AiPerceptionSystem.h>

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

		const SearchSituation* FindSearch(const std::string& subject)
		{
			const NpcDirector* director = NpcDirector::Get();
			if (director == nullptr) return nullptr;
			return dynamic_cast<const SearchSituation*>(director->FindSituation(SituationKind::Search, subject));
		}

		NpcAlert FloorAt(const glm::vec3& position)
		{
			return NpcDirector::Get()->FloorAt(position, Time::GameTime);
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

		// A guard of a squad, as the map keys say it.
		Npc& SpawnSquadGuard(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const std::string& task, const char* squad, const char* profile = "guard")
		{
			std::map<std::string, std::string> keys;
			keys["profile"] = profile;
			keys["squad"] = squad;
			if (task.empty() == false)
				keys["target"] = task;

			Npc* npc = dynamic_cast<Npc*>(ctx.world.SpawnNpc("npc", name, floor + CentreOffset, yaw, keys));
			if (npc == nullptr)
				ctx.Abort("could not spawn the npc %s", name);
			return *npc;
		}

		// A guard in the open and a victim `distance` metres in front of it. The victim is spawned and left alone (the caller
		// kills or knocks it out).
		struct Pair
		{
			glm::vec3 floor;
			glm::vec3 victimFloor;
			Npc* guard = nullptr;
			Npc* victim = nullptr;
		};

		Pair SpawnPair(Ctx& ctx, float distance)
		{
			Pair pair;
			pair.floor = Kit::CleanRoom(ctx);
			Kit::SpawnTaskPoint(ctx, "post", pair.floor);
			pair.guard = &Kit::SpawnGuard(ctx, "guard", pair.floor, 0.0f, "post");

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(pair.floor, distance, 0.0f, 25.0f, spot) == false)
				ctx.Abort("no open ground %.0f m in front of the guard", distance);

			pair.victimFloor = FloorOf(spot);
			pair.victim = &Kit::SpawnGuard(ctx, "victim", pair.victimFloor, 0.0f);
			ctx.Wait(2.0f);
			return pair;
		}

		// ── Bodies ───────────────────────────────────────────────────────────────────────────────────────────

		// A guard comes upon a dead one: it knows the body, goes to it and tends it (crouching), the area stays on its guard
		// (wary) only once the tending is done, the others are told, and the search ends.
		void BodyFoundTendedAndSearched(Ctx& ctx)
		{
			const Pair pair = SpawnPair(ctx, 7.0f);
			Npc& guard = *pair.guard;
			Npc& victim = *pair.victim;
			const std::string subject = victim.Id;

			victim.Kill(NpcBodyCause::Blade);
			const glm::vec3 bodyPlace = victim.Position;

			const double started = Time::GameTime;
			bool opened = false, tended = false, crouched = false;
			double endedAt = -1.0;
			NpcAlert floorWhileWalking = NpcAlert::Combat;

			const double limit = ctx.Now() + 120.0;
			while (ctx.Now() < limit && (endedAt < 0.0))
			{
				ctx.Step();

				const SearchSituation* situation = FindSearch(subject);
				if (situation != nullptr)
				{
					opened = true;
					if (tended == false && std::string(guard.CurrentSkillId()) == "tend_body") floorWhileWalking = FloorAt(bodyPlace);
				}
				else if (opened)
				{
					endedAt = Time::GameTime;
				}

				if (std::string(guard.CurrentSkillId()) == "tend_body")
				{
					tended = true;
					crouched |= guard.IsCrouched();
				}
			}

			ctx.Check(guard.GetMind().memory.Find(subject, NpcRecordKind::Body) != nullptr, "the guard knows the body");
			ctx.Check(opened, "finding a body opens a search");
			ctx.Check(tended, "the one who checks the place tends the body (skill tend_body)");
			ctx.Check(crouched, "and crouches to it");
			ctx.Check(Barks("body_dead", guard.Id) >= 1, "it says what it found (body_dead)");
			ctx.Check(endedAt >= 0.0, "the search ends (%.0f s)", endedAt - started);
			ctx.Check(static_cast<int>(FloorAt(bodyPlace)) >= static_cast<int>(NpcAlert::Wary), "the area stays wary once the body has been tended (%s)", NpcAlertName(FloorAt(bodyPlace)));
			ctx.Check(floorWhileWalking == NpcAlert::Calm, "the area was still calm while the guard walked to it (%s)", NpcAlertName(floorWhileWalking));
		}

		// The finder dies before it has tended the body: nobody else is told and the area stays calm.
		void BodyFinderKilledFirst(Ctx& ctx)
		{
			const Pair pair = SpawnPair(ctx, 7.0f);
			Npc& guard = *pair.guard;
			Npc& victim = *pair.victim;
			const std::string subject = victim.Id;

			glm::vec3 far;
			if (ctx.world.FindHiddenSpot(guard.observer->position, 24.0f, 40.0f, far) == false)
				ctx.Abort("no spot 24 to 40 m from the guard that it cannot see");
			Npc& other = Kit::SpawnGuard(ctx, "other", FloorOf(far), 0.0f);
			ctx.Wait(1.0f);

			victim.Kill(NpcBodyCause::Blade);
			const glm::vec3 bodyPlace = victim.Position;

			ctx.Check(ctx.WaitUntil([&] { return guard.GetMind().memory.Find(subject, NpcRecordKind::Body) != nullptr; }, 8.0f), "the guard finds the body");
			guard.Kill(NpcBodyCause::Blade);

			ctx.Wait(25.0f);
			ctx.Check(FloorAt(bodyPlace) == NpcAlert::Calm, "nobody tended it: the area is calm (%s)", NpcAlertName(FloorAt(bodyPlace)));
			ctx.Check(other.GetMind().alert == NpcAlert::Calm, "and the guard that was far away did not hear of it (%s)", NpcAlertName(other.GetMind().alert));
		}

		// A body behind a wall is not found, however near it is.
		void BodyOutOfSightNotFound(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			Kit::SpawnTaskPoint(ctx, "post", floor);
			Npc& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f, "post");
			ctx.Wait(3.0f);

			glm::vec3 hidden;
			if (ctx.world.FindHiddenSpot(guard.observer->position, 4.0f, 25.0f, hidden) == false)
				ctx.Abort("no spot 4 to 25 m from the guard that it cannot see");

			Npc& victim = Kit::SpawnGuard(ctx, "victim", FloorOf(hidden), 0.0f);
			ctx.Wait(1.0f);
			victim.Kill(NpcBodyCause::Gun);

			ctx.Wait(8.0f);
			ctx.Check(guard.GetMind().memory.Find(victim.Id, NpcRecordKind::Body) == nullptr, "a body out of sight is not known");
			ctx.Check(NpcDirector::Get()->Situations().empty(), "and nothing is searched");
		}

		// Out cold: it cannot act, it wakes on its own after the data's time.
		void UnconsciousWakesByItself(Ctx& ctx)
		{
			const float wakeTime = NpcPerceptionTuning::Get().bodies.wakeTime;

			const glm::vec3 floor = Kit::CleanRoom(ctx);
			Npc& victim = Kit::SpawnGuard(ctx, "victim", floor, 0.0f);
			ctx.Wait(2.0f);

			victim.KnockOut();
			ctx.Wait(1.0f);
			ctx.Check(victim.IsUnconscious() && victim.CanAct() == false, "it is out cold and takes part in nothing");
			ctx.Check(victim.GetBodyInfo().state == NpcBodyState::Unconscious, "and what lies there says unconscious");

			ctx.Wait(wakeTime - 5.0f);
			ctx.Check(victim.IsUnconscious(), "it is still out %.0f s in", wakeTime - 4.0f);

			ctx.Check(ctx.WaitUntil([&] { return victim.IsUnconscious() == false; }, 12.0f), "it wakes after %.0f s", wakeTime);
			ctx.Wait(0.5f);
			ctx.Check(victim.CanAct() && victim.IsAlive(), "and acts again");
		}

		// A guard that finds an unconscious one tends it and shakes it awake long before it would wake by itself.
		void UnconsciousWokenByGuard(Ctx& ctx)
		{
			const float wakeTime = NpcPerceptionTuning::Get().bodies.wakeTime;

			const Pair pair = SpawnPair(ctx, 6.0f);
			Npc& guard = *pair.guard;
			Npc& victim = *pair.victim;

			victim.KnockOut();
			const double knockedAt = Time::GameTime;

			bool tended = false;
			const bool woken = ctx.WaitUntil([&]
			{
				tended |= std::string(guard.CurrentSkillId()) == "tend_body";
				return victim.IsUnconscious() == false;
			}, wakeTime + 10.0f);

			ctx.Metric("seconds_until_woken", Time::GameTime - knockedAt);
			ctx.Check(tended, "the guard tends the body");
			ctx.Check(woken && Time::GameTime - knockedAt < wakeTime - 3.0, "the body is woken by it, not by itself (%.1f s of %.0f)", Time::GameTime - knockedAt, wakeTime);
			ctx.Check(Barks("body_unconscious", guard.Id) >= 1, "the guard says what it found");
		}

		// ── A squadmate that is gone, a door that changed ────────────────────────────────────────────────────

		// Two of a squad stand together for a while, one walks out of sight and out of earshot, the other looks at where it was
		// and wonders.
		void MissingAlly(Ctx& ctx)
		{
			const NpcMissingTuning& missing = NpcPerceptionTuning::Get().missing;

			const glm::vec3 floor = Kit::CleanRoom(ctx);
			Kit::SpawnTaskPoint(ctx, "b_post", floor);
			Npc& watcher = SpawnSquadGuard(ctx, "watcher", floor, 0.0f, "b_post", "alpha");
			ctx.Wait(2.0f);

			glm::vec3 near, away;
			if (ctx.world.FindClearSpot(floor, 5.0f, 0.0f, 25.0f, near) == false)
				ctx.Abort("no open ground 5 m in front of the watcher");
			if (ctx.world.FindHiddenSpot(watcher.observer->position, missing.areaRadius + 4.0f, missing.areaRadius + 14.0f, away) == false)
				ctx.Abort("no spot out of the watcher's sight beyond its reach");

			Kit::SpawnTaskPoint(ctx, "a_away", FloorOf(away));
			Kit::SpawnTaskPoint(ctx, "a_start", FloorOf(near), "a_away", missing.companyTime + 4.0f);

			// The squadmate is in plain clothes (the citizens' faction): a uniform is made out from as far as the sight range (15.1), and a
			// squadmate that is seen walking off beyond the watcher's reach is not missed from here, only one that goes out of sight near it.
			std::map<std::string, std::string> mateKeys;
			mateKeys["profile"] = "guard";
			mateKeys["target"] = "a_start";
			mateKeys["squad"] = "alpha";
			mateKeys["faction"] = "citizen";
			Npc* matePtr = ctx.world.SpawnNpc("npc", "mate", FloorOf(near) + CentreOffset, 180.0f, mateKeys);
			if (matePtr == nullptr)
				ctx.Abort("could not spawn the squadmate");
			Npc& mate = *matePtr;

			// Where the squadmate was the last time it was in the watcher's sight (a squadmate in plain clothes is made out from the short range).
			glm::vec3 lastInSight = near;
			const double started = ctx.Now();
			const bool wondered = ctx.WaitUntil([&]
			{
				for (const SightResult& result : watcher.observer->sightResults)
				{
					if (result.target != nullptr && result.target->ownerId == mate.Id)
						lastInSight = mate.Position;
				}

				return watcher.GetMind().memory.Find(mate.Id, NpcRecordKind::Person) != nullptr && watcher.GetMind().TopConcern() != nullptr;
			}, missing.companyTime + 60.0f);

			ctx.Metric("seconds_until_missed", ctx.Now() - started);
			ctx.Check(wondered, "the watcher misses its squadmate once it has been gone for a while");

			const NpcRecord* record = watcher.GetMind().memory.Find(mate.Id, NpcRecordKind::Person);
			if (record != nullptr)
				ctx.Check(Kit::Flat(record->position, lastInSight) < 2.0f, "and wonders about where it last saw it (on its way out) (%.1f m from where it was last in sight)", Kit::Flat(record->position, lastInSight));

			const NpcConcern* concern = watcher.GetMind().TopConcern();
			ctx.Check(concern != nullptr && concern->type == NpcConcernType::Curious, "curious, not alarmed");
			ctx.Check(Barks("missing_ally", watcher.Id) >= 1, "it says so");
			ctx.Check(watcher.GetMind().alert < NpcAlert::Alarmed, "and is not alarmed by it (%s)", NpcAlertName(watcher.GetMind().alert));
		}

		struct DoorSetup
		{
			Npc* guard = nullptr;
			Door* door = nullptr;
			glm::vec3 doorFloor;
		};

		DoorSetup SpawnDoorInView(Ctx& ctx)
		{
			DoorSetup setup;
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			Kit::SpawnTaskPoint(ctx, "post", floor);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 6.0f, 0.0f, 25.0f, spot) == false)
				ctx.Abort("no open ground 6 m in front of the guard");

			setup.doorFloor = FloorOf(spot);
			setup.guard = &Kit::SpawnGuard(ctx, "guard", floor, 0.0f, "post");

			const float doorYaw = World::YawDegrees(floor - setup.doorFloor);
			setup.door = dynamic_cast<Door*>(ctx.world.SpawnEntity("env_door", "door", setup.doorFloor, doorYaw));
			if (setup.door == nullptr)
				ctx.Abort("could not spawn a door");
			return setup;
		}

		// A door the guard saw closed is open when it looks again: it is something to look into. One that changes and changes
		// back within the settle time is not.
		void DoorChanged(Ctx& ctx)
		{
			const NpcObjectsTuning& objects = NpcPerceptionTuning::Get().objects;

			const DoorSetup setup = SpawnDoorInView(ctx);
			Npc& guard = *setup.guard;
			const std::string doorId = setup.door->Id;

			ctx.Wait(3.0f);
			const NpcRecord* seen = guard.GetMind().memory.Find(doorId, NpcRecordKind::Object);
			ctx.Check(seen != nullptr && seen->detail == "closed", "the guard has seen the door closed");
			ctx.Check(guard.GetMind().TopConcern() == nullptr, "and thinks nothing of it");

			// Open and shut again within the settle time: nothing.
			setup.door->OpenFromPosition(guard.Position);
			ctx.Wait(objects.settleTime * 0.4f);
			setup.door->CloseDoor();
			ctx.Wait(objects.settleTime + 3.0f);
			ctx.Check(guard.GetMind().TopConcern() == nullptr, "a door that is opened and shut again straight away changes nothing");

			// Left open: it counts.
			setup.door->OpenFromPosition(guard.Position);
			const double openedAt = ctx.Now();
			const bool curious = ctx.WaitUntil([&] { return guard.GetMind().TopConcern() != nullptr; }, objects.settleTime + 15.0f);

			ctx.Metric("seconds_until_curious", ctx.Now() - openedAt);
			ctx.Check(curious, "a door that stays open is noticed");
			ctx.Check(curious && ctx.Now() - openedAt >= objects.settleTime - 0.5, "but only after it has stayed that way (%.1f s, settle time %.0f)", ctx.Now() - openedAt, objects.settleTime);

			const NpcConcern* concern = guard.GetMind().TopConcern();
			ctx.Check(concern != nullptr && concern->type == NpcConcernType::Curious, "as something to look into");
			ctx.Check(guard.GetMind().memory.Find("changed:" + doorId, NpcRecordKind::Event) != nullptr, "it remembers the change as an event");
		}

		// ── Areas ────────────────────────────────────────────────────────────────────────────────────────────

		void AreaFloors(Ctx& ctx)
		{
			const NpcFloorsTuning& floors = NpcSituationTuning::Get().floors;
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			NpcDirector& director = NpcDirector::Ensure();

			const glm::vec3 far = floor + glm::vec3(floors.radius + 40.0f, 0.0f, 0.0f);

			director.RaiseAreaEvent(NpcAreaEvent::Noise, floor, Time::GameTime);
			ctx.Check(FloorAt(floor) == NpcAlert::Calm, "a noise leaves nothing behind (%s)", NpcAlertName(FloorAt(floor)));

			director.RaiseAreaEvent(NpcAreaEvent::BodyFound, floor, Time::GameTime);
			ctx.Check(FloorAt(floor) == NpcAlert::Wary, "a body leaves the area wary (%s)", NpcAlertName(FloorAt(floor)));
			ctx.Check(FloorAt(far) == NpcAlert::Calm, "a place beyond the area is not touched (%s)", NpcAlertName(FloorAt(far)));

			ctx.Wait(200.0f);
			ctx.Check(FloorAt(floor) == NpcAlert::Wary, "and it stays so (%s)", NpcAlertName(FloorAt(floor)));

			director.RaiseAreaEvent(NpcAreaEvent::Alarm, far, Time::GameTime);
			ctx.Check(FloorAt(far) == NpcAlert::Alarmed, "an alarm leaves its area alarmed (%s)", NpcAlertName(FloorAt(far)));

			ctx.Wait(NpcSituationTuning::Get().floors.alarm.duration + 5.0f);
			ctx.Check(FloorAt(far) == NpcAlert::Wary, "and wary once it has run its time (%s)", NpcAlertName(FloorAt(far)));
		}

		// ── Alarms ───────────────────────────────────────────────────────────────────────────────────────────

		struct AlarmSetup
		{
			Npc* guard = nullptr;
			AlarmPoint* bell = nullptr;
			glm::vec3 floor;
			glm::vec3 puppetSpot;
		};

		AlarmSetup SpawnAlarmCase(Ctx& ctx, float radius)
		{
			AlarmSetup setup;
			setup.floor = Kit::CleanRoom(ctx);
			Kit::SpawnTaskPoint(ctx, "post", setup.floor);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(setup.floor, 8.0f, 0.0f, 25.0f, spot) == false)
				ctx.Abort("no open ground 12 m in front of the guard");
			setup.puppetSpot = spot;

			// It looks at where the intruder will stand.
			setup.guard = &Kit::SpawnGuard(ctx, "guard", setup.floor, World::YawDegrees(spot - setup.floor), "post");

			glm::vec3 bell;
			if (ctx.world.FindClearSpot(setup.floor, 8.0f, 90.0f, 40.0f, bell) == false &&
				ctx.world.FindClearSpot(setup.floor, 8.0f, 270.0f, 40.0f, bell) == false)
				ctx.Abort("no open ground 8 m from the guard for a bell");

			std::map<std::string, std::string> keys;
			keys["radius"] = std::to_string(radius);
			setup.bell = dynamic_cast<AlarmPoint*>(ctx.world.SpawnEntity("alarm_point", "bell", bell, 0.0f, keys));
			if (setup.bell == nullptr)
				ctx.Abort("could not spawn an alarm point");

			ctx.Wait(3.0f);
			return setup;
		}

		// Stands armed in the open in front of the guard (shooting every 3 s when `shoot`) until `done`, or the timeout.
		bool ProvokeUntil(Ctx& ctx, const AlarmSetup& setup, const std::function<bool()>& done, float timeout, bool shoot = true)
		{
			ctx.puppet.TeleportTo(setup.puppetSpot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(1.0f);

			const double started = ctx.Now();
			while (ctx.Now() - started < timeout)
			{
				if (shoot) ctx.puppet.Shoot();
				if (ctx.WaitUntil(done, 3.0f)) return true;
			}
			return false;
		}

		// The two guards the alarm tests listen with: one hidden inside the bell's area, one hidden beyond it.
		void PlaceListeners(Ctx& ctx, const AlarmSetup& setup, Npc*& inside, Npc*& outside)
		{
			const float radius = setup.bell->Radius();

			glm::vec3 insideSpot, outsideSpot;
			const std::vector<glm::vec3> eyes = { setup.guard->observer->position, setup.puppetSpot + glm::vec3(0.0f, 1.6f, 0.0f) };
			bool found = false;
			for (float distance : { 12.0f, 9.0f, 7.0f })
			{
				found = ctx.world.FindSpotHiddenFromAll(eyes, setup.bell->Position, distance, radius - 4.0f, insideSpot);
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no hidden spot inside the bell's area");
			if (ctx.world.FindSpotHiddenFromAll(eyes, setup.floor, radius + 30.0f, 120.0f, outsideSpot) == false || Kit::Flat(outsideSpot, setup.bell->Position) <= radius + 2.0f)
				ctx.Abort("no hidden spot beyond the bell's area");

			inside = &Kit::SpawnGuard(ctx, "inside", FloorOf(insideSpot), 0.0f);
			outside = &Kit::SpawnGuard(ctx, "outside", FloorOf(outsideSpot), 0.0f);
			ctx.Wait(1.0f);
		}

		// A guard that has an intruder to deal with runs to the bell and rings it; the area is alarmed, a guard beyond it is not.
		void AlarmRungReachesItsArea(Ctx& ctx)
		{
			const AlarmSetup setup = SpawnAlarmCase(ctx, 20.0f);
			Npc* inside = nullptr;
			Npc* outside = nullptr;
			PlaceListeners(ctx, setup, inside, outside);

			const bool rung = ProvokeUntil(ctx, setup, [&] { return NpcDirector::Get()->AlarmActive(*setup.bell, Time::GameTime); }, 45.0f);
			ctx.Check(rung, "the bell is rung");
			ctx.Check(Barks("alarm_raise") >= 1, "the runner says so");

			ctx.puppet.Park(setup.puppetSpot + Kit::FarAway);
			ctx.Wait(3.0f);

			ctx.Check(inside->GetMind().alert >= NpcAlert::Alarmed, "a guard in the area is alarmed (%s)", NpcAlertName(inside->GetMind().alert));
			ctx.Check(outside->GetMind().alert == NpcAlert::Calm, "one beyond it is not (%s)", NpcAlertName(outside->GetMind().alert));
			ctx.Check(inside->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) != nullptr, "the guard in the area knows of an intruder");
			ctx.Check(outside->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr, "and the one beyond the area knows nothing");
		}

		// What the alarm tells is where the intruder is only roughly: off by about 5 to 10 m (the data), snapped to the grid.
		void AlarmRoughPosition(Ctx& ctx)
		{
			const NpcAlarmTuning& tuning = NpcSituationTuning::Get().alarm;

			const AlarmSetup setup = SpawnAlarmCase(ctx, 20.0f);
			Npc* inside = nullptr;
			Npc* outside = nullptr;
			PlaceListeners(ctx, setup, inside, outside);

			// A guard at the bell that knows an intruder's place and rings (what the runner's skill does at the end of its run).
			Npc& ringer = Kit::SpawnGuard(ctx, "ringer", setup.bell->StandingPlace(), 0.0f);
			ctx.Wait(1.0f);

			const std::string subject = "intruder_1";
			NpcRecord record;
			record.subject = subject;
			record.kind = NpcRecordKind::Person;
			record.position = setup.puppetSpot;
			record.time = Time::GameTime;
			record.lastSeen = Time::GameTime;
			record.source = NpcRecordSource::Saw;
			record.certainty = 1.0f;
			record.detail = "hostile";
			ringer.TestMind().memory.Remember(record);
			ringer.TestMind().RequestAlarm(setup.bell->Position, record);

			ctx.Check(ctx.WaitUntil([&] { return NpcDirector::Get()->AlarmActive(*setup.bell, Time::GameTime); }, 3.0f), "the bell is rung");
			ctx.Wait(1.0f);

			const NpcRecord* told = inside->GetMind().memory.Find(subject, NpcRecordKind::Person);
			ctx.Check(told != nullptr && told->source == NpcRecordSource::Told, "the guard in the area is told of the intruder");
			if (told != nullptr)
			{
				const float error = Kit::Flat(told->position, setup.puppetSpot);
				ctx.Metric("rough_position_error", error);
				ctx.Check(error >= tuning.roughRadius * tuning.roughMinFraction - 2.5f && error <= tuning.roughRadius + 2.5f,
					"roughly where, not exactly (%.1f m off; the data says %.1f to %.1f, give or take the grid)", error, tuning.roughRadius * tuning.roughMinFraction, tuning.roughRadius);
				ctx.Check(told->certainty < 0.5f, "and not for sure (%.2f)", told->certainty);
			}
			ctx.Check(outside->GetMind().memory.Find(subject, NpcRecordKind::Person) == nullptr, "the guard beyond the area knows nothing");
			ctx.Check(inside->GetMind().alert >= NpcAlert::Alarmed, "and the one in the area is alarmed (%s)", NpcAlertName(inside->GetMind().alert));
		}

		// The runner dies on the way: nobody rings.
		void AlarmRunnerKilled(Ctx& ctx)
		{
			const AlarmSetup setup = SpawnAlarmCase(ctx, 40.0f);
			Npc& guard = *setup.guard;

			const bool running = ProvokeUntil(ctx, setup, [&] { return std::string(guard.CurrentSkillId()) == "raise_alarm"; }, 30.0f);
			ctx.Check(running, "the guard goes for the bell");

			guard.Kill(NpcBodyCause::Blade);
			ctx.puppet.Park(setup.puppetSpot + Kit::FarAway);

			ctx.Wait(30.0f);
			ctx.Check(NpcDirector::Get()->AlarmActive(*setup.bell, Time::GameTime) == false, "nobody rang the bell");
		}

		// ── Barks ────────────────────────────────────────────────────────────────────────────────────────────

		void BarksArbitrated(Ctx& ctx)
		{
			const NpcBarkTuning& tuning = NpcBarkTuning::Get();

			const glm::vec3 floor = Kit::CleanRoom(ctx);
			glm::vec3 spot;
			ctx.world.FindClearSpot(floor, 3.0f, 90.0f, 180.0f, spot, 2.0f);

			Npc& a = Kit::SpawnGuard(ctx, "a", floor, 0.0f);
			Npc& b = Kit::SpawnGuard(ctx, "b", FloorOf(spot), 0.0f);
			ctx.Wait(2.0f);
			NpcDirector& director = NpcDirector::Ensure();

			// Two at once, near each other: one is heard, the more important one.
			const size_t before = director.BarkLog().size();
			a.TestMind().Bark("notice");
			b.TestMind().Bark("identify_intruder");
			ctx.Wait(0.3f);
			ctx.Check(director.BarkLog().size() == before + 1, "two voices at the same moment close by: one is heard (%d)", static_cast<int>(director.BarkLog().size() - before));
			ctx.Check(director.BarkLog().size() > before && director.BarkLog().back().npcId == b.Id, "the one that matters more");

			// The same voice again straight away: not heard; after its spacing: heard.
			const size_t afterFirst = director.BarkLog().size();
			b.TestMind().Bark("notice");
			ctx.Wait(0.3f);
			ctx.Check(director.BarkLog().size() == afterFirst, "one voice does not speak again within %.1f s", tuning.npcSpacing);

			ctx.Wait(tuning.overlapTime + tuning.npcSpacing);
			b.TestMind().Bark("notice");
			ctx.Wait(0.3f);
			ctx.Check(director.BarkLog().size() == afterFirst + 1, "but does after it");

			// A voice close by keeps a lesser one down, but not a more important one.
			ctx.Wait(tuning.overlapTime + tuning.npcSpacing);
			const size_t quiet = director.BarkLog().size();
			a.TestMind().Bark("heard_noise");
			ctx.Wait(0.3f);
			b.TestMind().Bark("notice");
			ctx.Wait(0.3f);
			ctx.Check(director.BarkLog().size() == quiet + 1, "a lesser voice right after another one close by is not heard");
			b.TestMind().Bark("alarm_raise");
			ctx.Wait(0.3f);
			ctx.Check(director.BarkLog().size() == quiet + 2, "a more important one is");

			// A line said again and again gets another tier.
			int firstTier = 0, lastTier = 0;
			for (int i = 0; i < 9; ++i)
			{
				ctx.Wait(tuning.overlapTime + tuning.npcSpacing + 0.2f);
				const size_t n = director.BarkLog().size();
				a.TestMind().Bark("heard_noise");
				ctx.Wait(0.3f);
				if (director.BarkLog().size() > n)
				{
					if (firstTier == 0) firstTier = director.BarkLog().back().tier;
					lastTier = director.BarkLog().back().tier;
				}
			}
			ctx.Check(firstTier == 1 && lastTier > firstTier, "a line said again and again moves to another tier (%d to %d)", firstTier, lastTier);
		}

		// ── Reports and the radio ────────────────────────────────────────────────────────────────────────────

		// A squadmate that comes up to one who knows about a hostile is told.
		void ReportToSquadmate(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			Npc& sender = SpawnSquadGuard(ctx, "sender", floor, 0.0f, "", "alpha");

			NpcRecord record;
			record.subject = "intruder_1";
			record.kind = NpcRecordKind::Person;
			record.position = floor + glm::vec3(30.0f, 0.0f, 0.0f);
			record.time = Time::GameTime;
			record.lastSeen = Time::GameTime;
			record.source = NpcRecordSource::Saw;
			record.certainty = 1.0f;
			record.detail = "hostile";
			sender.TestMind().memory.Remember(record);

			glm::vec3 beside;
			if (ctx.world.FindClearSpot(floor, 1.8f, 0.0f, 25.0f, beside, 0.6f) == false)
				ctx.Abort("no open ground 1.8 m in front of the sender");

			Npc& mate = SpawnSquadGuard(ctx, "mate", FloorOf(beside), 180.0f, "", "alpha");
			const double started = ctx.Now();
			const bool told = ctx.WaitUntil([&] { return mate.GetMind().memory.Find("intruder_1", NpcRecordKind::Person) != nullptr; }, 12.0f);

			ctx.Metric("seconds_until_reported", ctx.Now() - started);
			ctx.Check(told, "the squadmate beside it is told what it knows");

			if (told)
			{
				const NpcRecord* got = mate.GetMind().memory.Find("intruder_1", NpcRecordKind::Person);
				ctx.Check(got->source == NpcRecordSource::Told && std::abs(got->time - record.time) < 0.01, "as news: told, with the time it was true");
			}
		}

		// An officer sees a hostile: its radio carries to a guard far beyond a shout.
		void OfficerRadio(Ctx& ctx)
		{
			const float shout = NpcSituationTuning::Get().messages.shout.radius;

			const glm::vec3 floor = Kit::CleanRoom(ctx);
			Kit::SpawnTaskPoint(ctx, "post", floor);
			Npc& officer = Kit::SpawnGuard(ctx, "officer", floor, 0.0f, "post", "officer");
			ctx.Wait(3.0f);

			glm::vec3 spot, farSpot;
			if (ctx.world.FindClearSpot(floor, 12.0f, 0.0f, 25.0f, spot) == false)
				ctx.Abort("no open ground 12 m in front of the officer");

			const std::vector<glm::vec3> eyes = { officer.observer->position, spot + glm::vec3(0.0f, 1.6f, 0.0f) };
			if (ctx.world.FindSpotHiddenFromAll(eyes, floor, shout + 20.0f, 90.0f, farSpot) == false)
				ctx.Abort("no hidden spot %.0f m from the officer", shout + 20.0f);

			Npc& far = Kit::SpawnGuard(ctx, "far", FloorOf(farSpot), 0.0f);
			ctx.Wait(1.0f);
			ctx.Check(AiPerceptionSystem::MuffledDistance(officer.Position, far.observer->position) > shout, "the far guard is out of a shout's reach (%.0f m)", Kit::Flat(officer.Position, far.Position));

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(1.0f);

			bool told = false;
			for (int i = 0; i < 10 && told == false; ++i)
			{
				ctx.puppet.Shoot();
				told = ctx.WaitUntil([&] { return far.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) != nullptr; }, 3.0f);
			}
			ctx.Check(told, "the radio tells the far guard about the intruder");
		}

		// ── Save and load ────────────────────────────────────────────────────────────────────────────────────

		// Saved while the guard tends a body: everything holds the same afterwards and the body is still tended to the end.
		void SaveLoadWithBody(Ctx& ctx)
		{
			const Pair pair = SpawnPair(ctx, 7.0f);
			Npc& guard = *pair.guard;
			Npc& victim = *pair.victim;
			NpcDirector& director = NpcDirector::Ensure();
			const std::string subject = victim.Id;

			victim.Kill(NpcBodyCause::Blade);

			ctx.Check(ctx.WaitUntil([&] { return std::string(guard.CurrentSkillId()) == "tend_body"; }, 30.0f), "the guard is tending the body");
			ctx.Wait(0.5f);

			const double savedAt = Time::GameTime;
			const double savedNoPause = Time::GameTimeNoPause;

			json guardSaved, victimSaved, directorSaved;
			guard.Serialize(guardSaved);
			victim.Serialize(victimSaved);
			director.Serialize(directorSaved);

			ctx.Wait(2.0f);

			Time::GameTime = savedAt;
			Time::GameTimeNoPause = savedNoPause;

			json guardLoad = guardSaved, victimLoad = victimSaved, directorLoad = directorSaved;
			guard.Deserialize(guardLoad);
			victim.Deserialize(victimLoad);
			director.Deserialize(directorLoad);

			json guardAfter, victimAfter, directorAfter;
			guard.Serialize(guardAfter);
			victim.Serialize(victimAfter);
			director.Serialize(directorAfter);

			std::string where;
			bool same = Kit::JsonNear(guardSaved["npcBrain"], guardAfter["npcBrain"], 1.0e-3, where);
			ctx.Check(same, "the guard's mind is the same after the load%s%s", same ? "" : " (differs at ", same ? "" : (where + ")").c_str());

			where.clear();
			same = Kit::JsonNear(directorSaved["npcDirector"], directorAfter["npcDirector"], 1.0e-3, where);
			ctx.Check(same, "and so is the director%s%s", same ? "" : " (differs at ", same ? "" : (where + ")").c_str());

			ctx.Check(victim.GetBodyInfo().state == NpcBodyState::Dead, "the body is still a dead one");
			ctx.Check(FindSearch(subject) != nullptr, "and the search of it is still open");

			const bool done = ctx.WaitUntil([&] { return FindSearch(subject) == nullptr; }, 90.0f);
			ctx.Check(done, "it goes on to its end");
			ctx.Check(static_cast<int>(FloorAt(victim.Position)) >= static_cast<int>(NpcAlert::Wary), "and the area is wary after it (%s)", NpcAlertName(FloorAt(victim.Position)));
		}
	}

	void RegisterBodyScenarios()
	{
		Scenario scenario;
		scenario.tier = "social";
		scenario.timeLimit = 500.0f;
		scenario.watchKnowledge = true;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "social_body_found_tended", BodyFoundTendedAndSearched },
			{ "social_body_finder_killed_first", BodyFinderKilledFirst },
			{ "social_body_out_of_sight", BodyOutOfSightNotFound },
			{ "social_unconscious_wakes", UnconsciousWakesByItself },
			{ "social_unconscious_woken_by_guard", UnconsciousWokenByGuard },
			{ "social_missing_ally", MissingAlly },
			{ "social_door_changed", DoorChanged },
			{ "social_area_floors", AreaFloors },
			{ "social_alarm_reaches_area", AlarmRungReachesItsArea },
			{ "social_alarm_rough_position", AlarmRoughPosition },
			{ "social_alarm_runner_killed", AlarmRunnerKilled },
			{ "social_barks_arbitrated", BarksArbitrated },
			{ "social_report_to_squadmate", ReportToSquadmate },
			{ "social_officer_radio", OfficerRadio },
			{ "social_save_load_with_body", SaveLoadWithBody }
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
