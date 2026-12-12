// Tier "panic": how a crowd of civilians reacts to a shot, a blast and a shooter, and runs (NPC_AI_DESIGN.md §14, §25.15, Phase L). The reaction comes
// later the farther away it is and is classified by the threat to the civilian (the shooter in view: a flight; a shot or blast heard from afar:
// a fright); the flight follows one flee field per Panic situation (targets calculated on the navigation grid, never past the danger, never in
// his line of fire, doorways shared); a witness never goes toward the danger to report; and a crowd of 120 stays inside a frame budget.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/Brain/Mind/NpcSounds.h"
#include "../../../Entities/Player/Player.hpp"

#include <Navigation/NavGrid.h>
#include <Physics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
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
		using Kit::Yaw;
		using Kit::Aim;
		using Kit::Strike;
		using Kit::Scene;
		using Kit::Stage;
		using Kit::Appear;
		using Kit::Corner;
		using Kit::FindCorner;

		std::string Skill(const Npc& npc)
		{
			return npc.CurrentSkillId();
		}

		std::string Doing(const Npc& npc)
		{
			return npc.CurrentSkillDescription(Time::GameTime);
		}

		const NpcPanicTuning& PanicData()
		{
			return NpcSituationTuning::Get().panic;
		}

		// What a civilian that has seen the danger knows of it (a hostile where it stands), and the fright of it.
		void Know(Npc& npc, const std::string& subject, const glm::vec3& at)
		{
			NpcRecord culprit;
			culprit.subject = subject;
			culprit.kind = NpcRecordKind::Person;
			culprit.position = at;
			culprit.time = Time::GameTime;
			culprit.lastSeen = Time::GameTime;
			culprit.certainty = 1.0f;
			culprit.detail = "hostile";
			npc.TestMind().memory.Remember(culprit);
		}

		void Panic(Npc& npc, const std::string& subject, const glm::vec3& at)
		{
			Know(npc, subject, at);
			npc.TestMind().fear = 1.0f;
		}

		// A civilian `distance` from `floor` toward `yaw`, looking away from `floor` (what it sees of the others is not what is measured).
		Npc& CivilianAt(Ctx& ctx, const char* name, const glm::vec3& floor, float distance, float yaw, glm::vec3& spotOut)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, distance, yaw, 180.0f, spot, 1.0f) == false)
				ctx.Abort("no open ground %.0f m from the start", distance);

			spotOut = FloorOf(spot);
			return Spawn(ctx, name, spotOut, Yaw(floor, spotOut), "civilian");
		}

		// The first time `condition` holds while the scenario steps, as seconds from `from` (-1 when it does not within `window`).
		struct Watch
		{
			double at = -1.0;
			bool Seen() const { return at >= 0.0; }
			void Note(bool condition, double now, double from)
			{
				if (at < 0.0 && condition) at = now - from;
			}
		};

		// ── The reaction ─────────────────────────────────────────────────────────────────────────────────────────────

		// A shot reaches them all at once and they react one after the other, the near ones first: the delay grows with the distance (base, metres
		// and a random spread, all data), and until it is over each of them stands startled and turned to the shot.
		void ReactionWave(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			const std::vector<float> distances = { 3.0f, 5.0f, 13.0f, 17.0f };

			std::vector<Npc*> crowd;
			for (size_t i = 0; i < distances.size(); ++i)
			{
				glm::vec3 spot;
				const std::string name = "civilian_" + std::to_string(i);
				crowd.push_back(&CivilianAt(ctx, name.c_str(), floor, distances[i], 90.0f * static_cast<float>(i), spot));
			}

			ctx.Wait(2.0f);
			for (Npc* npc : crowd)
				npc->TestMind().fear = 0.0f;

			const NpcReactTuning& react = crowd[0]->GetProfile().react;
			const double shot = ctx.Now();
			NpcSounds::Emit(NpcSoundType::Gunshot, floor + CentreOffset, "gunman");

			std::vector<Watch> reacted(crowd.size()), startled(crowd.size());
			while (ctx.Now() - shot < 3.0)
			{
				ctx.Step();
				for (size_t i = 0; i < crowd.size(); ++i)
				{
					reacted[i].Note(crowd[i]->GetMind().fear > 0.3f, ctx.Now(), shot);
					startled[i].Note(Doing(*crowd[i]) == "startled", ctx.Now(), shot);
				}
			}

			double near = 0.0, far = 0.0;
			for (size_t i = 0; i < crowd.size(); ++i)
			{
				const std::string metric = "seconds_to_react_at_" + std::to_string(static_cast<int>(distances[i])) + "m";
				ctx.Metric(metric, reacted[i].at);

				const float latest = Kit::ReactionTime(react, distances[i] + 6.0f);
				ctx.Check(reacted[i].Seen() && reacted[i].at >= react.delayBase - 0.05 && reacted[i].at <= latest,
					"%.0f m from the shot it reacts after %.2f s (between %.2f and %.2f s)", distances[i], reacted[i].at, react.delayBase, latest);
				(i < 2 ? near : far) += reacted[i].at * 0.5;
			}

			ctx.Check(far > near, "the far ones react later than the near ones (%.2f s against %.2f s, on average)", far, near);
			ctx.Check(startled[2].Seen() && startled[3].Seen(), "and until then the far ones stand startled, turned to the shot");
		}

		// A shot it only heard from afar, in range of the alarm: scared, not running. It freezes, looks toward it and does not go nearer.
		void FarGunfireScares(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Npc& civilian = Spawn(ctx, "civilian", floor, 0.0f, "civilian");
			const NpcFearRules& rules = civilian.GetProfile().fear;
			const NpcReactTuning& react = civilian.GetProfile().react;

			glm::vec3 shot;
			const float distance = (react.nearGunfire + rules.alarmRange) * 0.5f;
			if (ctx.world.FindClearSpot(floor, distance, 0.0f, 180.0f, shot, 1.0f) == false)
				ctx.Abort("no open ground %.0f m from the civilian", distance);
			shot = FloorOf(shot);

			ctx.Wait(2.0f);
			civilian.TestMind().fear = 0.0f;

			const double at = ctx.Now();
			NpcSounds::Emit(NpcSoundType::Gunshot, shot + CentreOffset, "gunman");

			Watch froze, fled, scared;
			bool broke = false;
			float peak = 0.0f;
			while (ctx.Now() - at < 8.0)
			{
				ctx.Step();
				peak = std::max(peak, civilian.GetMind().fear);
				froze.Note(Doing(civilian) == "freeze", ctx.Now(), at);
				fled.Note(Skill(civilian) == "flee", ctx.Now(), at);
				scared.Note(civilian.GetMind().Morale() == NpcMorale::Shaken, ctx.Now(), at);
				broke |= civilian.GetMind().Morale() == NpcMorale::Broken;
			}

			ctx.Metric("seconds_to_scared", scared.at);
			ctx.Check(scared.Seen(), "it is scared (fear %.2f at the most)", peak);
			ctx.Check(broke == false && fled.Seen() == false, "and not in a panic: it does not run (skill %s)", Skill(civilian).c_str());
			ctx.Check(froze.Seen(), "it froze for a moment, looking at the shot");
			ctx.Check(NpcDirector::Get()->FindSituation(SituationKind::Panic, "gunman") == nullptr, "no Panic situation opens for it");
			ctx.Check(Flat(civilian.Position, shot) >= Flat(floor, shot) - 0.5f, "and it does not go toward it (%.1f m from it, was %.1f)", Flat(civilian.Position, shot), Flat(floor, shot));
		}

		// The shooter in view: it breaks and runs, away from him and not past him.
		void SeesShooterFlees(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 shooter;
			if (ctx.world.FindClearSpot(floor, 15.0f, 0.0f, 180.0f, shooter, 1.0f) == false)
				ctx.Abort("no open ground 15 m from the civilian");
			shooter = FloorOf(shooter);

			Npc& civilian = Spawn(ctx, "civilian", floor, Yaw(floor, shooter), "civilian");
			ctx.Wait(2.0f);
			civilian.TestMind().fear = 0.0f;

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(shooter);
			ctx.puppet.Hold(Posture::Still);
			Aim(ctx, shooter, floor);
			ctx.Wait(0.5f);

			const double at = ctx.Now();
			ctx.puppet.Shoot();

			const NpcReactTuning& react = civilian.GetProfile().react;
			Watch broke, fled;
			float closest = 1.0e9f;
			double runFrom = -1.0;
			float runStart = 0.0f;
			while (ctx.Now() - at < 10.0)
			{
				ctx.Step();
				broke.Note(civilian.GetMind().Morale() == NpcMorale::Broken, ctx.Now(), at);
				fled.Note(Skill(civilian) == "flee", ctx.Now(), at);
				closest = std::min(closest, Flat(civilian.Position, shooter));
				if (runFrom < 0.0 && fled.Seen())
				{
					runFrom = ctx.Now();
					runStart = Flat(civilian.Position, shooter);
				}
			}

			ctx.Metric("seconds_to_panic", broke.at);
			ctx.Check(broke.Seen() && broke.at <= Kit::ReactionTime(react, 15.0f) + 0.5f, "it breaks at the sight of the shooter (%.2f s)", broke.at);
			ctx.Check(fled.Seen(), "and it runs (skill %s)", Skill(civilian).c_str());
			ctx.Check(NpcDirector::Get()->FindSituation(SituationKind::Panic, ctx.puppet.Id()) != nullptr, "in a Panic situation of the shooter");
			ctx.Check(closest >= 15.0f - 1.5f, "never nearer to him than where it stood, sideways at the most (%.1f m)", closest);

			// In the open there is nowhere far to hide that is out of his sight within reach: it takes the nearest cover out of his line of fire.
			const bool covered = ctx.world.HasLineOfSight(civilian.Position + glm::vec3(0.0f, 0.2f, 0.0f), shooter + glm::vec3(0.0f, 1.6f, 0.0f)) == false;
			ctx.Check(covered || Flat(civilian.Position, shooter) >= runStart + 8.0f, "it ends out of his line of fire or %.0f m farther from him (%.1f m)", 8.0f, Flat(civilian.Position, shooter));
		}

		// A blast near it is a flight; one far off it only looks at, scared, and does not run. A real explosion makes the sound.
		void BlastNearAndFar(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 nearSpot, farSpot;
			Npc& nearOne = CivilianAt(ctx, "near", floor, 6.0f, 0.0f, nearSpot);
			Npc& farOne = CivilianAt(ctx, "far", floor, 30.0f, 180.0f, farSpot);

			ctx.Wait(2.0f);
			nearOne.TestMind().fear = 0.0f;
			farOne.TestMind().fear = 0.0f;

			const double at = ctx.Now();
			if (ctx.world.SpawnEntity("explosion", "blast", floor + glm::vec3(0.0f, 0.3f, 0.0f), 0.0f, {}) == nullptr)
				ctx.Abort("could not spawn an explosion");

			Watch nearFled, farFroze, farFled;
			bool farBroke = false;
			float farPeak = 0.0f;
			while (ctx.Now() - at < 10.0)
			{
				ctx.Step();
				farPeak = std::max(farPeak, farOne.GetMind().fear);
				nearFled.Note(Skill(nearOne) == "flee", ctx.Now(), at);
				farFroze.Note(Doing(farOne) == "freeze", ctx.Now(), at);
				farFled.Note(Skill(farOne) == "flee", ctx.Now(), at);
				farBroke |= farOne.GetMind().Morale() == NpcMorale::Broken;
			}

			ctx.Check(nearFled.Seen() && nearOne.GetMind().Morale() != NpcMorale::Steady, "the blast %.0f m away is a flight (%.2f s)", Flat(floor, nearSpot), nearFled.at);
			ctx.Check(Flat(nearOne.Position, floor) >= Flat(nearSpot, floor) + 6.0f, "away from it (%.1f m from it)", Flat(nearOne.Position, floor));
			ctx.Check(farBroke == false && farFled.Seen() == false, "the blast %.0f m away is no flight (skill %s)", Flat(floor, farSpot), Skill(farOne).c_str());
			ctx.Check(farFroze.Seen(), "it freezes and looks at it");
			ctx.Check(farPeak >= farOne.GetProfile().fear.alarmSound - 0.1f, "scared (fear %.2f at the most)", farPeak);
		}

		// Panic is catching: a calm civilian that sees others run in terror gets afraid itself, more slowly than from what happened, and runs
		// the way they run. The crowd is out of the reach of their screams (15 m) and runs from a danger the observer knows nothing of.
		void ContagionFollowsTheCrowd(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 centre;
			if (ctx.world.FindClearSpot(floor, 18.0f, 0.0f, 40.0f, centre, 2.0f) == false)
				ctx.Abort("no open ground 18 m from the observer");
			centre = FloorOf(centre);

			const glm::vec3 along = glm::normalize(glm::vec3(centre.x - floor.x, 0.0f, centre.z - floor.z));
			const glm::vec3 sideways(-along.z, 0.0f, along.x);
			const glm::vec3 danger = centre - along * 3.0f;

			Npc& observer = Spawn(ctx, "observer", floor, Yaw(floor, centre), "civilian");
			std::vector<Npc*> crowd;
			const int runners = 8;
			for (int i = 0; i < runners; ++i)
			{
				const std::string name = "runner_" + std::to_string(i);
				crowd.push_back(&Spawn(ctx, name.c_str(), centre + sideways * (0.9f * (static_cast<float>(i) - 0.5f * (runners - 1))), Yaw(danger, centre), "civilian"));
			}

			ctx.Wait(2.0f);
			observer.TestMind().fear = 0.0f;

			glm::vec3 crowdStart(0.0f);
			for (Npc* npc : crowd)
			{
				Panic(*npc, "gunman", danger);
				crowdStart += npc->Position / static_cast<float>(runners);
			}
			const glm::vec3 observerStart = observer.Position;

			const double at = ctx.Now();
			Watch broke;
			float peak = 0.0f;
			while (ctx.Now() - at < 14.0)
			{
				ctx.Step();
				broke.Note(observer.GetMind().Morale() == NpcMorale::Broken, ctx.Now(), at);
				peak = std::max(peak, observer.GetMind().fear);
			}

			glm::vec3 crowdEnd(0.0f);
			for (Npc* npc : crowd)
				crowdEnd += npc->Position / static_cast<float>(runners);

			const glm::vec3 theirs = glm::vec3(crowdEnd.x - crowdStart.x, 0.0f, crowdEnd.z - crowdStart.z);
			const glm::vec3 mine = glm::vec3(observer.Position.x - observerStart.x, 0.0f, observer.Position.z - observerStart.z);

			ctx.Metric("seconds_to_catch", broke.at);
			ctx.Check(broke.Seen(), "it caught the panic (fear %.2f)", peak);
			ctx.Check(broke.at >= 1.0, "but not at once: %.1f s of seeing it", broke.at);
			ctx.Check(NpcDirector::Get()->IsMember(observer.Id, SituationKind::Panic, "gunman") == false, "it has no danger of its own: no Panic situation");
			ctx.Check(glm::length(mine) >= 2.5f, "it followed them %.1f m", glm::length(mine));

			const float alignment = glm::length(mine) > 0.1f && glm::length(theirs) > 0.1f ? glm::dot(glm::normalize(mine), glm::normalize(theirs)) : -1.0f;
			ctx.Metric("alignment_with_the_crowd", alignment);
			ctx.Check(alignment >= 0.5f, "the way the crowd ran (%.2f)", alignment);
		}

		// ── The flight ───────────────────────────────────────────────────────────────────────────────────────────────

		// Waits until a flee field is solved.
		void Solve(FleeField& field)
		{
			for (int frame = 0; frame < 400 && (field.Busy() || field.Ready() == false); ++frame)
				field.Advance();
		}

		float AngleBetween(const glm::vec3& a, const glm::vec3& b)
		{
			return glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(a), glm::normalize(b)), -1.0f, 1.0f)));
		}

		// The field the Panic situation builds for a danger at `danger`, solved.
		FleeField FieldFor(const glm::vec3& danger)
		{
			FleeField field;
			field.Begin(danger, PanicData());
			Solve(field);
			return field;
		}

		// Whether the shooter at `danger` has a line of sight (the mask perception uses) to a civilian at `position`.
		bool SeenFrom(const glm::vec3& danger, const glm::vec3& position)
		{
			return Physics::LineTrace(danger + glm::vec3(0.0f, 1.5f, 0.0f), position - CentreOffset + glm::vec3(0.0f, 1.0f, 0.0f), BodyType::WorldOpaque).hasHit == false;
		}

		// In the walled part of the map: a civilian who sees the danger a few metres off, with a wall on the way straight away from it, so that a
		// flight that goes straight away runs into the wall, and the field's way (round the corner, through a doorway) is the only one.
		struct Flight
		{
			glm::vec3 civilian{};
			glm::vec3 danger{};
		};

		bool FindFlight(Ctx& ctx, Flight& flight, int& tried)
		{
			std::vector<int> cells;
			NavGrid::CellsInRadius(glm::vec3(31.0f, 0.6f, 0.0f), 28.0f, cells, 3.0f);

			tried = 0;
			for (size_t j = 0; j < cells.size(); j += 5)
			{
				const glm::vec3 danger = NavGrid::GetCell(cells[j]).floor;
				if (danger.x < 17.0f) continue;

				FleeField field;
				field.Begin(danger, PanicData());
				Solve(field);
				if (field.Ready() == false) continue;

				for (size_t i = 0; i < cells.size(); ++i)
				{
					const glm::vec3 civilian = NavGrid::GetCell(cells[i]).floor;
					const float distance = Flat(civilian, danger);
					if (distance < 5.0f || distance > 9.0f || civilian.x < 17.0f) continue;
					if (ctx.world.HasLineOfSight(civilian + glm::vec3(0.0f, 1.6f, 0.0f), danger + glm::vec3(0.0f, 1.6f, 0.0f)) == false) continue;

					++tried;
					if (field.Step(civilian).state != FleeStep::State::Flow) continue;

					const glm::vec3 away = glm::normalize(glm::vec3(civilian.x - danger.x, 0.0f, civilian.z - danger.z));
					const glm::vec3 up(0.0f, 1.0f, 0.0f);
					if (Physics::LineTrace(civilian + up, civilian + away * 4.0f + up, BodyType::World).hasHit == false) continue;

					flight.civilian = civilian;
					flight.danger = danger;
					return true;
				}
			}
			return false;
		}

		// Indoors: the flight goes round the corner and through the doorway, never past the shooter, and ends out of his sight.
		void IndoorFlight(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			(void)floor;

			Flight flight;
			int tried = 0;
			if (FindFlight(ctx, flight, tried) == false)
				ctx.Abort("no walled place with a wall behind the civilian on the map (%d pairs tried)", tried);
			ctx.Info("flight from %.1f,%.1f with the danger at %.1f,%.1f (%d pairs tried)", flight.civilian.x, flight.civilian.z, flight.danger.x, flight.danger.z, tried);

			Npc& civilian = Spawn(ctx, "civilian", flight.civilian, Yaw(flight.civilian, flight.danger), "civilian");
			ctx.Wait(2.0f);
			Panic(civilian, "gunman", flight.danger);

			const NpcPanicTuning& data = PanicData();
			const double at = ctx.Now();
			float closest = 1.0e9f, stuckFor = 0.0f, mostStuck = 0.0f;
			double exposed = 0.0, hiddenAt = -1.0;
			const glm::vec3 started = civilian.Position;
			const glm::vec3 eye(0.0f, 1.6f, 0.0f);

			while (ctx.Now() - at < 30.0)
			{
				ctx.Step();
				closest = std::min(closest, Flat(civilian.Position, flight.danger));

				const bool seen = ctx.world.HasLineOfSight(civilian.Position + eye - CentreOffset, flight.danger + eye);
				exposed += seen ? 1.0 / 30.0 : 0.0;
				if (hiddenAt < 0.0 && seen == false) hiddenAt = ctx.Now() - at;

				const Snapshot* snapshot = ctx.probe.Find(civilian.Name);
				const bool running = Doing(civilian) == "run";
				stuckFor = running && snapshot != nullptr && snapshot->speed < data.stuckSpeed ? stuckFor + 1.0f / 30.0f : 0.0f;
				mostStuck = std::max(mostStuck, stuckFor);
			}

			const float end = Flat(civilian.Position, flight.danger);
			const float turned = AngleBetween(glm::vec3(started.x - flight.danger.x, 0.0f, started.z - flight.danger.z),
				glm::vec3(civilian.Position.x - started.x, 0.0f, civilian.Position.z - started.z));
			ctx.Metric("seconds_in_his_sight", exposed);
			ctx.Metric("metres_from_the_danger_at_the_end", end);
			ctx.Metric("closest_to_the_danger", closest);
			ctx.Check(closest >= data.blockRadius - 0.3f, "it never goes within %.1f m of the shooter (%.1f m at the nearest)", data.blockRadius, closest);
			ctx.Check(turned >= 45.0f, "it does not run into the wall behind it: it goes round the corner (%.0f degrees off straight away)", turned);
			ctx.Check(hiddenAt >= 0.0 && hiddenAt <= 12.0, "and is out of his sight within %.0f s (%.1f s)", 12.0, hiddenAt);
			ctx.Check(ctx.world.HasLineOfSight(civilian.Position + eye - CentreOffset, flight.danger + eye) == false, "it ends out of his line of fire");
			ctx.Check(end >= PanicData().trappedBelow * 0.5f, "%.0f m from him (%.1f m)", PanicData().trappedBelow * 0.5f, end);
			ctx.Check(mostStuck < data.stuckTime, "and does not get stuck (%.1f s at the most)", mostStuck);
		}

		// A place where a crowd that stands together all runs the same way if the field ignores the crowd, and splits when it takes the load of the
		// crowd on the narrow ways into account.
		struct Split
		{
			glm::vec3 danger{};
			glm::vec3 centre{};
			std::vector<glm::vec3> positions;
		};

		bool FindSplit(Split& split, int& tried)
		{
			std::vector<int> cells;
			NavGrid::CellsInRadius(glm::vec3(31.0f, 0.6f, 0.0f), 30.0f, cells, 3.0f);

			NpcPanicTuning blind = PanicData();
			blind.congestion = 0.0f;

			tried = 0;
			for (size_t j = 0; j < cells.size(); j += 4)
			{
				const glm::vec3 danger = NavGrid::GetCell(cells[j]).floor;

				FleeField plain;
				plain.Begin(danger, blind);
				Solve(plain);
				if (plain.Ready() == false) continue;

				for (size_t i = 0; i < cells.size(); i += 3)
				{
					const glm::vec3 centre = NavGrid::GetCell(cells[i]).floor;
					const float distance = Flat(centre, danger);
					if (distance < 8.0f || distance > 22.0f) continue;

					std::vector<glm::vec3> crowd;
					for (const int near : cells)
					{
						const glm::vec3& floor = NavGrid::GetCell(near).floor;
						if (Flat(floor, centre) <= 2.2f && std::abs(floor.y - centre.y) < 1.0f)
							crowd.push_back(floor);
					}
					if (crowd.size() < 8) continue;

					++tried;
					std::vector<glm::vec3> before;
					bool flowing = true;
					for (const glm::vec3& position : crowd)
					{
						const FleeStep step = plain.Step(position);
						flowing &= step.state == FleeStep::State::Flow;
						before.push_back(step.direction);
					}
					if (flowing == false) continue;

					float widest = 0.0f;
					for (const glm::vec3& a : before)
					{
						for (const glm::vec3& b : before)
							widest = std::max(widest, AngleBetween(a, b));
					}
					if (widest > 60.0f) continue;

					FleeField shared;
					shared.Begin(danger, PanicData());
					Solve(shared);
					for (int round = 0; round < 3; ++round)
					{
						std::vector<glm::vec3> load;
						for (int copy = 0; copy < 3; ++copy)
							load.insert(load.end(), crowd.begin(), crowd.end());
						shared.Resolve(load);
						Solve(shared);
					}

					widest = 0.0f;
					for (const glm::vec3& a : crowd)
					{
						for (const glm::vec3& b : crowd)
						{
							const FleeStep first = shared.Step(a), second = shared.Step(b);
							if (first.state == FleeStep::State::Flow && second.state == FleeStep::State::Flow)
								widest = std::max(widest, AngleBetween(first.direction, second.direction));
						}
					}

					if (widest >= 100.0f)
					{
						split.danger = danger;
						split.centre = centre;
						split.positions = crowd;
						return true;
					}
				}
			}
			return false;
		}

		// A crowd that stands together and has two ways out spreads over both of them: the load of the crowd makes a doorway cost more.
		void CrowdSpreads(Ctx& ctx)
		{
			Room(ctx);

			Split split;
			int tried = 0;
			if (FindSplit(split, tried) == false)
				ctx.Abort("no place where a crowd has two ways out on the map (%d places tried)", tried);
			ctx.Info("crowd at %.1f,%.1f, danger at %.1f,%.1f (%d places tried)", split.centre.x, split.centre.z, split.danger.x, split.danger.z, tried);

			std::vector<Npc*> crowd;
			for (size_t i = 0; i < split.positions.size() * 3; ++i)
			{
				const std::string name = "civilian_" + std::to_string(i);
				const glm::vec3 spot = split.positions[i % split.positions.size()] + glm::vec3(0.4f * static_cast<float>(i / split.positions.size()), 0.0f, 0.0f);
				crowd.push_back(&Spawn(ctx, name.c_str(), spot, Yaw(split.centre, split.danger), "civilian"));
			}

			ctx.Wait(2.0f);
			for (Npc* npc : crowd)
				Panic(*npc, "gunman", split.danger);

			ctx.Wait(40.0f);

			// The two ends of the crowd.
			float widest = 0.0f;
			const Npc* a = crowd.front();
			const Npc* b = crowd.front();
			for (const Npc* first : crowd)
			{
				for (const Npc* second : crowd)
				{
					const float distance = Flat(first->Position, second->Position);
					if (distance > widest)
					{
						widest = distance;
						a = first;
						b = second;
					}
				}
			}

			int atA = 0, atB = 0;
			for (const Npc* npc : crowd)
			{
				atA += Flat(npc->Position, a->Position) <= 8.0f ? 1 : 0;
				atB += Flat(npc->Position, b->Position) <= 8.0f ? 1 : 0;
			}

			ctx.Metric("crowd_width", widest);
			ctx.Check(widest >= 15.0f, "the crowd ends up in two places %.0f m apart", widest);
			ctx.Check(atA >= static_cast<int>(crowd.size()) / 6 && atB >= static_cast<int>(crowd.size()) / 6, "with %d at one and %d at the other of the %d", atA, atB, static_cast<int>(crowd.size()));
		}

		// The shooter stands at the only way out: it does not run past him, it stays where it is, standing, out of the way (14.1, 25.22).
		void BlockedByTheShooterHides(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			Corner corner;
			int tried = 0;
			if (FindCorner(ctx, floor, corner, tried) == false)
				ctx.Abort("no cornered place on the map (%d pairs tried)", tried);

			Npc& civilian = Spawn(ctx, "civilian", corner.civilian, Yaw(corner.civilian, corner.threat), "civilian");
			ctx.Wait(2.0f);
			civilian.TestMind().fear = 0.0f;

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(corner.threat);
			ctx.puppet.Hold(Posture::Still);
			Aim(ctx, corner.threat, corner.civilian);
			Strike(ctx);

			const float start = Flat(corner.civilian, corner.threat);
			const double at = ctx.Now();
			float closest = 1.0e9f;
			bool crouched = false;
			while (ctx.Now() - at < 15.0)
			{
				ctx.Step();
				closest = std::min(closest, Flat(civilian.Position, corner.threat));
				crouched |= civilian.CrouchRequested();
			}

			// It ends out of his sight, or where the field cannot take it any farther; standing either way.
			const FleeStep end = FieldFor(corner.threat).Step(civilian.Position);
			const bool hidden = SeenFrom(corner.threat, civilian.Position) == false;
			ctx.Check(civilian.GetMind().Morale() == NpcMorale::Broken, "its nerve is broken");
			ctx.Check(closest >= start - 0.8f, "it does not run past him (%.1f m at the nearest, from %.1f m)", closest, start);
			ctx.Check(hidden || end.state == FleeStep::State::Trapped || end.state == FleeStep::State::Arrived, "it ends out of his sight or where the field ends (%s, state %d)", hidden ? "hidden" : "in sight", static_cast<int>(end.state));
			ctx.Check(Doing(civilian) == "hiding" || Doing(civilian) == "rest", "standing (%s)", Doing(civilian).c_str());
			ctx.Check(crouched == false, "and it does not crouch");
		}

		// ── Telling a guard ──────────────────────────────────────────────────────────────────────────────────────────

		// The only guard it knows is on the far side of the shooter: it never goes toward him to report, for as long as it likes.
		void ReportNotTowardTheDanger(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 16.0f, 0.0f, 8.0f, 0.0f);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);

			const double at = ctx.Now();
			float closest = 1.0e9f, reportFrom = 0.0f, reportToGuard = 0.0f;
			double reportAt = -1.0;
			bool reported = false;
			while (ctx.Now() - at < 40.0)
			{
				ctx.Step();
				closest = std::min(closest, Flat(civilian.Position, scene.puppetFloor));
				if (reported == false && Skill(civilian) == "report")
				{
					reportAt = ctx.Now() - at;
					reportFrom = Flat(civilian.Position, scene.puppetFloor);
					reportToGuard = Flat(civilian.Position, scene.guardFloor);
				}
				reported |= Skill(civilian) == "report";
			}

			const float start = Flat(scene.floor, scene.puppetFloor);
			ctx.Check(civilian.GetMind().ReportDue(), "it has something to tell the guard (%.0f m behind him)", Flat(scene.puppetFloor, scene.guardFloor));
			ctx.Check(closest >= start - 0.8f, "it never goes nearer to the shooter than where it stood (%.1f m, from %.1f m)", closest, start);
			ctx.Check(reported == false, "and it does not go to report (it began at %.1f s, %.1f m from the danger and %.1f m from the guard)", reportAt, reportFrom, reportToGuard);
			ctx.Check(guard.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) == nullptr, "the guard has not been told");
		}

		// It reports once it is safe: far from the danger and out of its sight for a while. The moment it starts to report it is.
		void ReportOnceSafe(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 18.0f, 0.0f, 6.0f, 60.0f);
			Npc& civilian = *scene.civilian;
			Npc& guard = *scene.guard;
			const NpcWitnessTuning& tuning = civilian.GetProfile().report;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.5f);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			const double at = ctx.Now();
			double started = -1.0, told = -1.0;
			float fromDanger = 0.0f, unseen = 0.0f, toGuard = 0.0f;
			float closest = 1.0e9f;
			bool safe = false;
			while (ctx.Now() - at < 60.0 && told < 0.0)
			{
				ctx.Step();
				if (started < 0.0)
					closest = std::min(closest, Flat(civilian.Position, scene.puppetFloor));

				if (started < 0.0 && Skill(civilian) == "report")
				{
					started = ctx.Now() - at;
					const NpcRecord* danger = civilian.GetMind().Danger(Time::GameTime);
					fromDanger = Flat(civilian.Position, scene.puppetFloor);
					unseen = danger != nullptr ? static_cast<float>(Time::GameTime - danger->lastSeen) : 1.0e9f;
					toGuard = Flat(civilian.Position, scene.guardFloor);
					safe = (fromDanger >= tuning.safeDistance && unseen >= tuning.safeSightTime) || toGuard <= tuning.guardComes
						|| (toGuard <= tuning.routeReach && Flat(scene.guardFloor, scene.puppetFloor) >= fromDanger);
				}
				if (told < 0.0 && guard.GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person) != nullptr) told = ctx.Now() - at;
			}

			ctx.Metric("seconds_to_report", started);
			ctx.Metric("seconds_to_tell", told);
			ctx.Check(started >= 0.0, "it went to report (%.1f s after the shooter was gone)", started);
			ctx.Check(safe, "when it was safe: %.0f m from the danger, %.1f s since it was seen, the guard %.0f m off", fromDanger, unseen, toGuard);
			ctx.Check(closest >= Flat(scene.floor, scene.puppetFloor) - 0.8f, "it did not go toward the danger before (%.1f m at the nearest)", closest);
			ctx.Check(told >= 0.0, "and the guard was told (%.1f s)", told);
		}

		// ── The flight of a crowd (14.1, 25.22) ────────────────────────────────────────────────────────────────────────────────────────────────────────

		// `count` civilians round `centre`, `distance` metres out, from yaw `first` on, `spread` degrees apart: each looks away from the centre, so what it
		// sees of the others is not what is measured.
		std::vector<Npc*> CrowdRing(Ctx& ctx, const glm::vec3& centre, int count, float distance, float first, float spread, const char* prefix)
		{
			std::vector<Npc*> crowd;
			for (int i = 0; i < count; ++i)
			{
				glm::vec3 spot;
				const std::string name = std::string(prefix) + std::to_string(i);
				crowd.push_back(&CivilianAt(ctx, name.c_str(), centre, distance, first + spread * static_cast<float>(i), spot));
			}
			return crowd;
		}

		glm::vec3 Centroid(const std::vector<Npc*>& crowd)
		{
			glm::vec3 sum(0.0f);
			for (const Npc* npc : crowd) sum += npc->Position;
			return crowd.empty() ? sum : sum / static_cast<float>(crowd.size());
		}

		float MeanAway(const FleeField& field, const std::vector<Npc*>& crowd)
		{
			float sum = 0.0f;
			for (const Npc* npc : crowd) sum += field.Step(npc->Position).away;
			return crowd.empty() ? 0.0f : sum / static_cast<float>(crowd.size());
		}

		// A shooter in the open with cover all round it and far ways out: the civilians do not stop at the cover next to them, they go on until they are
		// as far as "far" says and out of his sight.
		void FleesFarOutOfSight(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			const NpcPanicTuning& data = PanicData();

			// The measure is the game's 35 m, whatever the data says now: the scenario asks for what the design wants.
			FleeField field;
			field.Begin(floor, data, 35.0f);
			Solve(field);

			// The cover next to them that the old flight stopped at: hidden ground within `farStart` of the shooter by the way walked.
			int nearCover = 0;
			std::vector<int> cells;
			NavGrid::CellsInRadius(floor, 30.0f, cells, 3.0f);
			for (const int cell : cells)
			{
				const FleeStep step = field.Step(NavGrid::GetCell(cell).floor);
				nearCover += step.exposed == false && step.away >= 6.0f && step.away < 21.0f ? 1 : 0;
			}
			if (nearCover < 10)
				ctx.Abort("no cover near the shooter (%d hidden cells close by)", nearCover);

			std::vector<Npc*> crowd = CrowdRing(ctx, floor, 8, 9.0f, 0.0f, 45.0f, "civilian_");
			ctx.Wait(2.0f);
			for (Npc* npc : crowd)
				Panic(*npc, "gunman", floor);

			ctx.Wait(40.0f);

			int far = 0, hidden = 0, sheltered = 0;
			float least = 1.0e9f;
			for (const Npc* npc : crowd)
			{
				const FleeStep step = field.Step(npc->Position);
				least = std::min(least, step.away);
				far += step.away >= 32.0f ? 1 : 0;
				hidden += SeenFrom(floor, npc->Position) ? 0 : 1;
				sheltered += step.away < 21.0f ? 1 : 0;
			}

			ctx.Metric("least_metres_from_the_shooter", least);
			ctx.Check(far == static_cast<int>(crowd.size()), "all of them are at least %.0f m of walking from him (%d of %zu, the nearest %.1f m)", 32.0f, far, crowd.size(), least);
			ctx.Check(hidden == static_cast<int>(crowd.size()), "and out of his sight (%d of %zu)", hidden, crowd.size());
			ctx.Check(sheltered == 0, "nobody is at the cover close by (%d are within 21 m of walking)", sheltered);
		}

		// Civilians on both sides of the shooter run to both sides: away from him, each on its own side; they do not gather in one place.
		void ScattersOutward(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			const FleeField field = FieldFor(floor);

			std::vector<Npc*> east = CrowdRing(ctx, floor, 3, 8.0f, 60.0f, 20.0f, "east_");
			std::vector<Npc*> west = CrowdRing(ctx, floor, 3, 8.0f, 240.0f, 20.0f, "west_");
			ctx.Wait(2.0f);

			const glm::vec3 eastStart = Centroid(east), westStart = Centroid(west);
			for (Npc* npc : east) Panic(*npc, "gunman", floor);
			for (Npc* npc : west) Panic(*npc, "gunman", floor);

			ctx.Wait(35.0f);

			const auto heading = [&](const std::vector<Npc*>& side, const glm::vec3& start)
			{
				const glm::vec3 moved = glm::vec3(Centroid(side).x - start.x, 0.0f, Centroid(side).z - start.z);
				const glm::vec3 out = glm::vec3(start.x - floor.x, 0.0f, start.z - floor.z);
				return glm::length(moved) > 0.1f ? glm::dot(glm::normalize(moved), glm::normalize(out)) : -1.0f;
			};

			const float eastHeading = heading(east, eastStart), westHeading = heading(west, westStart);
			const float apart = Flat(Centroid(east), Centroid(west));
			ctx.Metric("east_heading", eastHeading);
			ctx.Metric("west_heading", westHeading);
			ctx.Metric("sides_apart", apart);
			ctx.Check(eastHeading >= 0.2f && westHeading >= 0.2f, "each side runs away from him, on its own side (headings %.2f and %.2f, 1 is straight away)", eastHeading, westHeading);
			ctx.Check(apart >= Flat(eastStart, westStart) + 8.0f, "and they end farther apart than they began (%.1f m, from %.1f m): they do not gather", apart, Flat(eastStart, westStart));
			ctx.Check(MeanAway(field, east) >= PanicData().farStart - 3.0f && MeanAway(field, west) >= PanicData().farStart - 3.0f, "both far (%.1f and %.1f m of walking)", MeanAway(field, east), MeanAway(field, west));
		}

		// The shooter fires again and again: the ones who rest move on with every shot, until it stops; then they stay.
		void KeepsRunningWhileShooting(Ctx& ctx)
		{
			// "Far enough" starts near and grows by the data's step with every shot, so that the map has room for four of them (it is 65 m across).
			struct Scope
			{
				float kept = NpcSituationTuning::ForTests().panic.farStart;
				Scope() { NpcSituationTuning::ForTests().panic.farStart = 15.0f; }
				~Scope() { NpcSituationTuning::ForTests().panic.farStart = kept; }
			} scope;

			const glm::vec3 floor = Room(ctx);
			const FleeField field = FieldFor(floor);

			std::vector<Npc*> crowd = CrowdRing(ctx, floor, 6, 9.0f, 0.0f, 60.0f, "civilian_");
			ctx.Wait(2.0f);
			for (Npc* npc : crowd)
				npc->TestMind().fear = 0.0f;

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(floor);
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();
			ctx.Wait(14.0f);

			std::vector<float> after = { MeanAway(field, crowd) };
			for (int shot = 0; shot < 2; ++shot)
			{
				ctx.puppet.Shoot();
				ctx.Wait(9.0f);
				after.push_back(MeanAway(field, crowd));
			}

			const glm::vec3 resting = Centroid(crowd);
			ctx.Wait(14.0f);
			const float still = Flat(Centroid(crowd), resting);

			ctx.Metric("mean_away_first", after[0]);
			ctx.Metric("mean_away_second", after[1]);
			ctx.Metric("mean_away_third", after[2]);
			ctx.Metric("moved_when_quiet", still);
			ctx.Check(after[0] >= PanicData().farStart - 3.0f, "after the first shot they rest %.0f m or more away (%.1f m of walking on average)", PanicData().farStart - 3.0f, after[0]);
			ctx.Check(after[0] <= PanicData().farStart + 12.0f, "and not much farther: they stop at the first hidden ground (%.1f m)", after[0]);
			// 2.5 m, not 3: one whose way on after a shot leads back toward him stays where it is (25.22, follow-up 1), so the mean grows a little
			// less (it was 3.1 m before that rule, 2.9 to 4.2 m with it).
			ctx.Check(after[1] >= after[0] + 2.5f, "after the second shot they are farther (%.1f m, was %.1f m)", after[1], after[0]);
			ctx.Check(after[2] >= after[1] + 3.0f, "after the third they are farther again (%.1f m, was %.1f m)", after[2], after[1]);
			ctx.Check(still <= 2.0f, "and when it goes quiet they stay (%.1f m in %.0f s)", still, 14.0f);
		}

		// The shooter stands between it and the only way out: it keeps out of sight where it is, standing and still, "hiding"; and when he comes into
		// view it runs again.
		void TrappedHidesStanding(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			// A place that is a dead end for the danger at `threat` (nothing better to go to) and out of its sight.
			glm::vec3 spot{}, threat{};
			bool found = false;
			std::vector<int> cells;
			NavGrid::CellsInRadius(floor, 70.0f, cells, 6.0f);
			int tried = 0;
			for (size_t j = 0; j < cells.size() && found == false; j += 7)
			{
				const glm::vec3 candidate = NavGrid::GetCell(cells[j]).floor;
				const FleeField field = FieldFor(candidate);
				if (field.Ready() == false) continue;

				for (size_t i = 0; i < cells.size() && found == false; ++i)
				{
					const glm::vec3 civilian = NavGrid::GetCell(cells[i]).floor;
					const float distance = Flat(civilian, candidate);
					if (distance < 6.0f || distance > 14.0f) continue;

					++tried;
					const FleeStep step = field.Step(civilian);
					if (step.state == FleeStep::State::Trapped && step.exposed == false)
					{
						spot = civilian;
						threat = candidate;
						found = true;
					}
				}
			}
			if (found == false)
				ctx.Abort("no dead end out of the shooter's sight on the map (%d pairs tried)", tried);
			ctx.Info("trapped at %.1f,%.1f, the shooter at %.1f,%.1f (%d pairs tried)", spot.x, spot.z, threat.x, threat.z, tried);

			Npc& civilian = Spawn(ctx, "civilian", spot, Yaw(spot, threat), "civilian");
			ctx.Wait(2.0f);
			Panic(civilian, "gunman", threat);

			const double at = ctx.Now();
			bool crouched = false, hiding = false, ran = false;
			const glm::vec3 first = civilian.Position;
			float moved = 0.0f;
			while (ctx.Now() - at < 10.0)
			{
				ctx.Step();
				crouched |= civilian.CrouchRequested();
				ran |= Doing(civilian) == "run" || Doing(civilian) == "break out";
				moved = std::max(moved, Flat(civilian.Position, first));
			}
			hiding = Doing(civilian) == "hiding";

			ctx.Check(hiding, "out of his sight and with no way out it stands hiding (%s)", Doing(civilian).c_str());
			ctx.Check(crouched == false, "and does not crouch");
			ctx.Check(SeenFrom(threat, civilian.Position) == false, "and is out of his sight");
			ctx.Check(moved <= 6.0f, "it does not wander (%.1f m from where it began)", moved);

			// He comes into its view: it runs.
			glm::vec3 near;
			bool placed = false;
			for (float distance : { 5.0f, 7.0f, 4.0f, 9.0f })
			{
				for (float yaw = 0.0f; yaw < 360.0f && placed == false; yaw += 20.0f)
				{
					glm::vec3 candidate;
					if (ctx.world.FindClearSpot(civilian.Position - CentreOffset, distance, yaw, 10.0f, candidate, 1.0f) == false) continue;
					near = FloorOf(candidate);
					placed = Flat(near, threat) >= PanicData().blockRadius + 1.0f;
				}
				if (placed) break;
			}
			if (placed == false)
				ctx.Abort("no place in view of the civilian for the shooter to step into");

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(near);
			ctx.puppet.Hold(Posture::Still);
			Aim(ctx, near, civilian.Position);
			ctx.puppet.Shoot();

			const glm::vec3 before = civilian.Position;
			const double came = ctx.Now();
			Watch broke;
			while (ctx.Now() - came < 6.0)
			{
				ctx.Step();
				broke.Note(Doing(civilian) == "break out" || Doing(civilian) == "run" || Doing(civilian) == "jog" || Doing(civilian) == "run away", ctx.Now(), came);
				crouched |= civilian.CrouchRequested();
			}

			ctx.Metric("seconds_to_run_when_found", broke.at);
			ctx.Check(broke.Seen(), "when he comes into view it runs (%.2f s)", broke.at);
			ctx.Check(Flat(civilian.Position, near) >= Flat(before, near) - 0.5f, "away from him (%.1f m from him, from %.1f m)", Flat(civilian.Position, near), Flat(before, near));
			ctx.Check(crouched == false, "and never crouches");
		}

		// A guard is close by and the shooter is behind it: the civilian runs past the guard and on, far away from the shooter, and does not report while its
		// nerve is broken. Once it has calmed down it goes to tell.
		void IgnoresGuardWhileBroken(Ctx& ctx)
		{
			const Scene scene = Stage(ctx, 14.0f, 0.0f, 6.0f, 60.0f);
			Npc& civilian = *scene.civilian;

			Appear(ctx, scene);
			ctx.Wait(0.5f);
			Strike(ctx);
			ctx.Wait(1.5f);
			ctx.puppet.Park(scene.puppetFloor + Kit::FarAway);

			const double at = ctx.Now();
			bool reportedBroken = false, reported = false;
			double reportedAt = -1.0, rallied = -1.0;
			float farthest = 0.0f;
			float awayAt15 = -1.0f;
			bool crouched = false;
			while (ctx.Now() - at < 90.0 && reported == false)
			{
				ctx.Step();
				crouched |= civilian.CrouchRequested();
				const bool broken = civilian.GetMind().Morale() == NpcMorale::Broken;
				if (broken == false && rallied < 0.0 && civilian.GetMind().fear > 0.0f && ctx.Now() - at > 2.0) rallied = ctx.Now() - at;
				if (Skill(civilian) == "report")
				{
					reportedBroken |= broken;
					reported = true;
					reportedAt = ctx.Now() - at;
				}
				farthest = std::max(farthest, Flat(civilian.Position, scene.puppetFloor));
				if (awayAt15 < 0.0f && ctx.Now() - at >= 15.0) awayAt15 = Flat(civilian.Position, scene.puppetFloor);
			}

			const float guardFrom = Flat(scene.guardFloor, scene.puppetFloor);
			ctx.Metric("seconds_to_rally", rallied);
			ctx.Metric("seconds_to_report", reportedAt);
			ctx.Metric("metres_from_the_shooter_at_15_s", awayAt15);
			ctx.Check(awayAt15 >= guardFrom + 8.0f, "it does not stop at the guard (%.0f m from the shooter) but runs on: %.1f m from him after 15 s", guardFrom, awayAt15);
			ctx.Check(reportedBroken == false, "it did not report while its nerve was broken");
			ctx.Check(reported, "it went to report once it was calm (%.1f s, calm from %.1f s)", reportedAt, rallied);
			ctx.Check(crouched == false, "and it did not crouch");
		}

		// The shooter walks on toward where they hide and stands firing: they end out of his sight and far from him, and none lets him close. They
		// move on where the field leads, or stay hidden where they are if they already are.
		void MovingShooter(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			// A crowd that stays together: they are all on one side of him.
			std::vector<Npc*> crowd = CrowdRing(ctx, floor, 6, 9.0f, 150.0f, 10.0f, "civilian_");
			ctx.Wait(2.0f);
			for (Npc* npc : crowd)
				npc->TestMind().fear = 0.0f;

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(floor);
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();
			ctx.Wait(14.0f);

			const glm::vec3 resting = Centroid(crowd);
			std::vector<glm::vec3> restingPlaces;
			for (const Npc* npc : crowd)
				restingPlaces.push_back(npc->Position);

			// He walks toward where they hide, firing now and then, up to 21 to 26 m of walking from them: the ground of that distance nearest to his start.
			// It must be ground from which the field still leads them on (they are not in a dead end of it), or the crowd has nowhere to go.
			const FleeField theirs = FieldFor(resting);
			const FleeField his = FieldFor(floor);
			glm::vec3 towards = floor;
			float best = 1.0e9f;
			std::vector<int> cells;
			NavGrid::CellsInRadius(resting, 20.0f, cells, 3.0f);
			for (size_t k = 0; k < cells.size(); k += 3)
			{
				const glm::vec3& at = NavGrid::GetCell(cells[k]).floor;
				const FleeStep way = theirs.Step(at);
				if (way.away < 21.0f || way.away > 26.0f || way.state == FleeStep::State::Outside) continue;

				const float fromStart = his.Step(at).away;
				if (fromStart >= best) continue;

				const FleeStep leads = FieldFor(at).Step(resting);
				if (leads.state != FleeStep::State::Flow) continue;

				best = fromStart;
				towards = at;
			}
			if (best > 1.0e8f)
				ctx.Abort("no ground 21 to 26 m of walking from where they hide that leaves them a way on");
			ctx.puppet.MoveTo(towards, Posture::Walk);
			const double walked = ctx.Now();
			double nextShot = walked + 1.5;
			while (ctx.Now() - walked < 25.0 && ctx.puppet.Arrived() == false)
			{
				ctx.Step();
				if (ctx.Now() >= nextShot)
				{
					ctx.puppet.Shoot();
					nextShot += 1.5;
				}
			}

			const glm::vec3 shooter = FloorOf(ctx.puppet.Position());
			const double stopped = ctx.Now();

			ctx.Info("shooter from %.1f,%.1f to %.1f,%.1f (arrived %d); the crowd rested about %.1f m from his start, now %.1f m from him", floor.x, floor.z, shooter.x, shooter.z, (int)ctx.puppet.Arrived(), Flat(resting, floor), Flat(Centroid(crowd), shooter));

			// He came near enough to threaten where they had been: some of the places they rested at are no longer far enough from him.
			const FleeField close = FieldFor(shooter);
			int pressed = 0;
			for (const glm::vec3& place : restingPlaces)
				pressed += close.Step(place).away < PanicData().farStart - 3.0f ? 1 : 0;

			// He stands and goes on firing; they have time to go where the field from where he is now leads.
			double nextStanding = stopped;
			while (ctx.Now() - stopped < 20.0)
			{
				ctx.Step();
				if (ctx.Now() >= nextStanding)
				{
					ctx.puppet.Shoot();
					nextStanding += 3.0;
				}
			}

			int hidden = 0;
			for (const Npc* npc : crowd)
				hidden += SeenFrom(shooter, npc->Position) ? 0 : 1;
			const float awayNow = MeanAway(close, crowd);

			float nearest = 1.0e9f;
			for (const Npc* npc : crowd)
				nearest = std::min(nearest, Flat(npc->Position, shooter));

			ctx.Metric("mean_metres_from_him_at_the_end", awayNow);
			ctx.Metric("crowd_moved", Flat(Centroid(crowd), resting));
			ctx.Check(pressed >= 1, "he walked up to where %d of the places they rested at are no longer far enough from him", pressed);
			ctx.Check(awayNow >= PanicData().farStart - 3.0f, "and they are far from where he is now again (%.1f m of walking on average)", awayNow);
			ctx.Check(hidden == static_cast<int>(crowd.size()), "and out of his sight (%d of %zu)", hidden, crowd.size());
			ctx.Check(nearest >= PanicData().blockRadius + 2.0f, "and none of them let him close (%.1f m at the nearest)", nearest);
		}

		// A shot in the open with a crowd all round it: they run for cover and end out of his sight, and the time any of them spends in his sight on
		// the way is short (14.1, 14.1.2).
		void FlightStaysHidden(Ctx& ctx)
		{
			// What the mean time in his sight may be, in seconds: measured over repeated runs of this scenario, with room for the spread between them.
			const double limitMean = 4.0;

			const glm::vec3 floor = Room(ctx);

			std::vector<Npc*> crowd = CrowdRing(ctx, floor, 8, 9.0f, 0.0f, 45.0f, "civilian_");
			ctx.Wait(2.0f);
			for (Npc* npc : crowd)
				npc->TestMind().fear = 0.0f;

			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(floor);
			ctx.puppet.Hold(Posture::Still);
			ctx.puppet.Shoot();

			// From their reaction time on, every second a civilian stands where he can see it counts for it. He fires again every 3 s, so the ones
			// that rest are moved on again.
			const double shot = ctx.Now();
			std::vector<double> seen(crowd.size(), 0.0);
			// How far each one got from him (flat), and the most any came back toward him after it had got 25 m away.
			std::vector<float> farthest(crowd.size(), 0.0f);
			float comeback = 0.0f;
			double nextShot = shot + 3.0;
			while (ctx.Now() - shot < 30.0)
			{
				ctx.Step();

				if (ctx.Now() - shot >= 1.5)
				{
					for (size_t i = 0; i < crowd.size(); ++i)
						if (SeenFrom(floor, crowd[i]->Position)) seen[i] += StepSeconds;
				}

				for (size_t i = 0; i < crowd.size(); ++i)
				{
					const float away = Flat(crowd[i]->Position, floor);
					farthest[i] = std::max(farthest[i], away);
					if (farthest[i] >= 25.0f)
						comeback = std::max(comeback, farthest[i] - away);
				}

				if (ctx.Now() >= nextShot)
				{
					ctx.puppet.Shoot();
					nextShot += 3.0;
				}
			}

			double total = 0.0, worst = 0.0;
			for (const double one : seen)
			{
				total += one;
				worst = std::max(worst, one);
			}
			const double mean = total / static_cast<double>(crowd.size());

			int hidden = 0;
			for (const Npc* npc : crowd)
				hidden += SeenFrom(floor, npc->Position) ? 0 : 1;

			ctx.Metric("seen_seconds_mean", mean);
			ctx.Metric("seen_seconds_max", worst);
			ctx.Metric("comeback_m", comeback);
			ctx.Check(mean <= limitMean, "on average they are out of his sight for most of the run (%.2f s in his sight, %.2f s at the most, allowed %.0f)", mean, worst, limitMean);
			ctx.Check(hidden == static_cast<int>(crowd.size()), "and at the end all of them are out of his sight (%d of %zu)", hidden, crowd.size());
			// A hidden way that leads back to the shooter is no escape: nobody who got away comes back toward him by more than a few metres.
			ctx.Check(comeback <= 6.0f, "and none of them runs back toward him (%.1f m back at the most, allowed 6)", comeback);
		}

		// ── The budget ───────────────────────────────────────────────────────────────────────────────────────────────

		// 120 civilians panic at once: the Panic situation (one flee field for all of them) and the steps of the civilians stay inside a frame
		// budget (§25.15: the situation 4 ms on average and 12 ms at the most, a frame with the panic no more than 8 ms over a frame without it),
		// and nobody is left stuck.
		void CrowdBudget(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			(void)floor;

			std::vector<glm::vec3> places;
			for (float x = -17.0f; x <= 10.0f; x += 2.5f)
			{
				for (float z = -10.0f; z <= 38.0f; z += 2.5f)
				{
					const int cell = NavGrid::FindCell(glm::vec3(x, 0.6f, z), 1.0f);
					if (cell >= 0)
						places.push_back(NavGrid::GetCell(cell).floor);
				}
			}

			std::vector<Npc*> crowd;
			for (size_t i = 0; i < places.size() && crowd.size() < 120; ++i)
			{
				const std::string name = "civilian_" + std::to_string(i);
				crowd.push_back(&Spawn(ctx, name.c_str(), places[i], static_cast<float>((i * 53) % 360), "civilian"));
			}
			ctx.Check(crowd.size() == 120, "%d civilians in the crowd", static_cast<int>(crowd.size()));

			const auto frame = [&ctx]
			{
				const auto started = std::chrono::steady_clock::now();
				ctx.Step();
				return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
			};

			ctx.Wait(3.0f);
			double idle = 0.0;
			for (int i = 0; i < 90; ++i)
				idle += frame() / 90.0;

			const glm::vec3 danger(-3.0f, 0.6f, 14.0f);
			std::vector<glm::vec3> start;
			for (Npc* npc : crowd)
			{
				Panic(*npc, "gunman", danger);
				start.push_back(npc->Position);
			}

			double sum = 0.0, worst = 0.0, situationSum = 0.0, situationWorst = 0.0;
			int frames = 0;
			float mostStuck = 0.0f;
			size_t joined = 0;
			std::vector<float> stuckFor(crowd.size(), 0.0f);
			const double at = ctx.Now();
			while (ctx.Now() - at < 20.0)
			{
				const double ms = frame();
				sum += ms;
				worst = std::max(worst, ms);
				++frames;

				if (const NpcSituation* situation = NpcDirector::Get()->FindSituation(SituationKind::Panic, "gunman"))
				{
					const double cost = static_cast<const PanicSituation*>(situation)->LastStepMs();
					situationSum += cost;
					situationWorst = std::max(situationWorst, cost);
					joined = std::max(joined, situation->Members().size());
				}

				for (size_t i = 0; i < crowd.size(); ++i)
				{
					const Snapshot* snapshot = ctx.probe.Find(crowd[i]->Name);
					const bool stuck = Doing(*crowd[i]) == "run" && snapshot != nullptr && snapshot->speed < PanicData().stuckSpeed;
					stuckFor[i] = stuck ? stuckFor[i] + 1.0f / 30.0f : 0.0f;
					mostStuck = std::max(mostStuck, stuckFor[i]);
				}
			}

			const double mean = sum / std::max(1, frames);
			const double situationMean = situationSum / std::max(1, frames);
			ctx.Metric("frame_ms_idle", idle);
			ctx.Metric("frame_ms_panic_mean", mean);
			ctx.Metric("frame_ms_panic_worst", worst);
			ctx.Metric("situation_ms_mean", situationMean);
			ctx.Metric("situation_ms_worst", situationWorst);
			ctx.Metric("per_civilian_ms", (mean - idle - situationMean) / static_cast<double>(crowd.size()));

			// Those that are out of sight for long enough calm down and leave it (fear fades), so all of them are in it at the most, not at the end.
			ctx.Check(joined == crowd.size(), "all %d are in one Panic situation", static_cast<int>(joined));
			ctx.Check(situationMean <= 4.0 && situationWorst <= 12.0, "the situation costs %.2f ms on average, %.2f ms at the most (budget 4 and 12)", situationMean, situationWorst);
			ctx.Check(mean - idle <= 8.0, "a frame with the panic costs %.2f ms more than one without (%.2f against %.2f; budget 8)", mean - idle, mean, idle);

			int safe = 0, moved = 0;
			for (size_t i = 0; i < crowd.size(); ++i)
			{
				const bool far = Flat(crowd[i]->Position, danger) >= 20.0f;
				const bool hidden = Physics::LineTrace(danger + glm::vec3(0.0f, 1.5f, 0.0f), crowd[i]->Position + glm::vec3(0.0f, 0.5f, 0.0f), BodyType::WorldOpaque).hasHit;
				safe += far || hidden ? 1 : 0;
				moved += Flat(crowd[i]->Position, start[i]) >= 3.0f ? 1 : 0;
			}

			ctx.Metric("civilians_safe", safe);
			std::map<std::string, int> modes;
			int near = 0;
			for (const Npc* npc : crowd)
			{
				++modes[Doing(*npc)];
				near += Flat(npc->Position, danger) < 10.0f ? 1 : 0;
			}
			for (const auto& mode : modes)
				ctx.Info("%d are in the state '%s'", mode.second, mode.first.c_str());
			ctx.Info("%d are within 10 m of the danger", near);
			// The civilian gives up when it has not got 0.6 m on in `stuckTime`; a shuffle in a doorway restarts that window, so twice it is the worst.
			ctx.Check(mostStuck < PanicData().stuckTime * 2.0f + 0.2f, "nobody is stuck running on the spot (%.1f s at the most)", mostStuck);
			ctx.Check(safe >= static_cast<int>(crowd.size()) * 8 / 10, "%d of %d ended far from the danger or out of its sight", safe, static_cast<int>(crowd.size()));
			ctx.Check(moved >= static_cast<int>(crowd.size()) * 8 / 10, "%d of %d ran", moved, static_cast<int>(crowd.size()));
		}
	}

		// ── The fear that stays while he is hunted (14.2, 25.22) ─────────────────────────────────────────────────────────────────────────────────────

		// How many bullets the guards have fired.
		int ShotsFired(const std::vector<Npc*>& guards)
		{
			int shots = 0;
			for (const Npc* guard : guards)
				if (const NpcFightStats* stats = guard->GetFightStats()) shots += stats->shots;
			return shots;
		}

		// The status of the hunt of the puppet, null when there is none.
		const TargetStatus* HuntOf(Ctx& ctx)
		{
			const NpcDirector* director = NpcDirector::Get();
			return director == nullptr ? nullptr : director->StatusOfSubject(ctx.puppet.Id());
		}

		void StepFor(Ctx& ctx, float seconds)
		{
			const int steps = static_cast<int>(std::ceil(seconds / StepSeconds));
			for (int i = 0; i < steps; ++i)
				ctx.Step();
		}

		// A fight in the open with civilians 10 to 15 m round it: the shots scare them and they run from it. While the guards fight or hunt the
		// shooter they stay scared and do not come back toward it; once the hunt is over they calm down.
		void StaysScaredWhileHunted(Ctx& ctx)
		{
			// The hunt is cut short so that the scenario does not run for a minute; every other rule is the data's own.
			struct Scope
			{
				float kept = NpcSituationTuning::ForTests().status.huntTime;
				Scope() { NpcSituationTuning::ForTests().status.huntTime = 20.0f; }
				~Scope() { NpcSituationTuning::ForTests().status.huntTime = kept; }
			} scope;

			const glm::vec3 floor = Kit::CleanRoom(ctx);

			// Two guards round the place the shooter will appear, each with a post of its own facing it.
			std::vector<glm::vec3> posts;
			bool found = false;
			for (float distance : { 12.0f, 10.0f, 8.0f })
			{
				for (float first : { 0.0f, 40.0f, 80.0f })
				{
					found = Kit::Ring(ctx, floor, 2, distance, first, posts);
					if (found) break;
				}
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground with a view for two guards round the shooter's start");

			std::vector<Npc*> guards;
			for (size_t i = 0; i < posts.size(); ++i)
			{
				const std::string post = "post_" + std::to_string(i);
				Kit::SpawnTaskPoint(ctx, post.c_str(), posts[i], "", 0.0f, Yaw(posts[i], floor));
				guards.push_back(&Kit::SpawnGuard(ctx, ("gunman_" + std::to_string(i)).c_str(), posts[i], Yaw(posts[i], floor), post));
			}
			ctx.Wait(3.0f);

			// Civilians on the navigation grid 10 to 15 m from where the shooter will appear: near enough to hear the fight, outside of it.
			std::vector<Npc*> crowd;
			std::vector<glm::vec3> places;
			std::vector<int> cells;
			NavGrid::CellsInRadius(floor, 15.0f, cells, 2.0f);
			for (const int cell : cells)
			{
				if (static_cast<int>(crowd.size()) == 4) break;

				const glm::vec3 spot = NavGrid::GetCell(cell).floor;
				const float distance = Flat(spot, floor);
				if (distance < 10.0f || distance > 15.0f) continue;

				bool clear = true;
				for (const glm::vec3& post : posts) clear &= Flat(spot, post) >= 4.0f;
				for (const glm::vec3& one : places) clear &= Flat(spot, one) >= 6.0f;
				if (clear == false) continue;

				places.push_back(spot);
				crowd.push_back(&Spawn(ctx, ("civilian_" + std::to_string(crowd.size())).c_str(), spot, Yaw(spot, floor), "civilian"));
			}
			if (static_cast<int>(crowd.size()) < 4)
				ctx.Abort("only %zu civilians on the navigation grid 10 to 15 m from the start", crowd.size());

			ctx.Wait(2.0f);

			// The shooter appears and the guards open fire. The place of the fight is where he stands at the first shot.
			ctx.puppet.TeleportTo(floor);
			ctx.puppet.Hold(Posture::Still);

			glm::vec3 fightPlace = floor;
			bool shot = false;
			const double opening = ctx.Now();
			bool opened = false;
			while (ctx.Now() - opening < 20.0)
			{
				if (HuntOf(ctx) != nullptr && ShotsFired(guards) >= 4)
				{
					opened = true;
					break;
				}

				ctx.Step();
				if (shot == false && ShotsFired(guards) > 0)
				{
					shot = true;
					fightPlace = ctx.puppet.Position();
				}
			}

			ctx.Check(opened, "the fight opens a status of the hunt");
			if (opened == false) return;

			// He hides and the guards lose him: the status stays on while they fight and then hunt him.
			glm::vec3 hidden{};
			bool hiding = false;
			for (float distance : { 10.0f, 8.0f, 6.0f })
				hiding = ctx.world.FindSpotHiddenFromAll(Kit::Eyes(ctx), floor, distance, 30.0f, hidden);
			if (hiding == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			StepFor(ctx, Kit::HideTime());
			ctx.puppet.Park(hidden + Kit::FarAway);

			// What each civilian did while the status was on: whether it was ever scared, whether it went Steady again, and how far back toward
			// the fight it came from the farthest it had got.
			struct Watched
			{
				bool scared = false;
				bool calmed = false;
				float farthest = 0.0f;
				float returned = 0.0f;
			};
			std::vector<Watched> watched(crowd.size());

			const double hunted = ctx.Now();
			double statusAlive = 0.0;
			while (ctx.Now() - hunted < 40.0 + NpcSituationTuning::Get().status.combatHold + NpcSituationTuning::Get().status.huntTime)
			{
				ctx.Step();

				if (HuntOf(ctx) == nullptr) break;
				statusAlive = ctx.Now() - hunted;

				for (size_t i = 0; i < crowd.size(); ++i)
				{
					const bool scared = crowd[i]->GetMind().Morale() != NpcMorale::Steady;
					watched[i].scared |= scared;
					watched[i].calmed |= watched[i].scared && scared == false;

					watched[i].farthest = std::max(watched[i].farthest, Flat(crowd[i]->Position, fightPlace));
					watched[i].returned = std::max(watched[i].returned, watched[i].farthest - Flat(crowd[i]->Position, fightPlace));
				}
			}

			int scared = 0, calmed = 0;
			float returned = 0.0f;
			for (const Watched& one : watched)
			{
				scared += one.scared ? 1 : 0;
				calmed += one.calmed ? 1 : 0;
				returned = std::max(returned, one.returned);
			}

			ctx.Info("the status was on for %.1f s; %d of %zu were scared, %d went Steady again, the most any came back toward the fight %.1f m",
				statusAlive, scared, crowd.size(), calmed, returned);
			for (size_t i = 0; i < crowd.size(); ++i)
				ctx.Info("%s: scared %s, calm again %s, farthest %.1f m, back %.1f m, now %s (fear %.2f)", crowd[i]->Name,
					watched[i].scared ? "yes" : "no", watched[i].calmed ? "yes" : "no", watched[i].farthest, watched[i].returned,
					Doing(*crowd[i]).c_str(), crowd[i]->GetMind().fear);

			ctx.Check(scared == static_cast<int>(crowd.size()), "every civilian was scared by the fight (%d of %zu)", scared, crowd.size());
			if (scared < static_cast<int>(crowd.size()))
				ctx.Abort("the setup did not scare every civilian (%d of %zu): nothing to test the fear against", scared, crowd.size());

			ctx.Check(calmed == 0, "and none of them settles down while the guards are still after him (%d went Steady again)", calmed);
			ctx.Check(returned <= 5.0f, "none of them comes back toward the fight (the most any came back %.1f m, 5 m at most)", returned);

			// The hunt is over: fear fades once no hostile has been in sight for `safeAfter`, and a whole meter takes `1 / safetyDecay` seconds.
			const NpcFearTuning& fear = NpcPerceptionTuning::Get().fear;
			const double calmWindow = fear.safeAfter + 1.0 / fear.safetyDecay + 5.0;

			const double ended = ctx.Now();
			bool calm = false;
			double calmAt = -1.0;
			while (ctx.Now() - ended < calmWindow)
			{
				ctx.Step();

				calm = true;
				for (const Npc* npc : crowd)
					calm &= npc->GetMind().Morale() == NpcMorale::Steady;

				if (calm)
				{
					calmAt = ctx.Now() - ended;
					break;
				}
			}

			ctx.Metric("seconds_status_alive", statusAlive);
			ctx.Metric("seconds_to_all_calm_after", calmAt);
			ctx.Metric("closest_return_m", returned);
			ctx.Check(calm, "once the hunt is over they are all Steady again within %.0f s (%.1f s)", calmWindow, calmAt);
		}
		// ── The scared civilians share the combat detection (10.1, decision 8) ─────────────────────────────────────────────────────────────────────
		//
		// A fight in the open with civilians that can see it: the shots scare them and they run. While the status of the hunt is in Combat the ones
		// that are scared hold their awareness of the shooter at full, as the fighters do, so the HUD does not draw a half-filled mark over every
		// one of them. Once he is gone and the status has left Combat, what they know of him fades again.
		void CiviliansShareCombatDetection(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			const std::string puppet = ctx.puppet.Id();

			// Two guards round the place the shooter will appear, each with a post of its own facing it.
			std::vector<glm::vec3> posts;
			bool found = false;
			for (float distance : { 12.0f, 10.0f, 8.0f })
			{
				for (float first : { 0.0f, 40.0f, 80.0f })
				{
					found = Kit::Ring(ctx, floor, 2, distance, first, posts);
					if (found) break;
				}
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground with a view for two guards round the shooter's start");
			for (size_t i = 0; i < posts.size(); ++i)
			{
				const std::string post = "post_" + std::to_string(i);
				Kit::SpawnTaskPoint(ctx, post.c_str(), posts[i], "", 0.0f, Yaw(posts[i], floor));
				Kit::SpawnGuard(ctx, ("gunman_" + std::to_string(i)).c_str(), posts[i], Yaw(posts[i], floor), post);
			}
			ctx.Wait(3.0f);

			// Civilians that can see the place the fight will be at: near enough to make the shooter out, outside of it.
			std::vector<Npc*> crowd;
			std::vector<glm::vec3> places;
			std::vector<int> cells;
			NavGrid::CellsInRadius(floor, 14.0f, cells, 2.0f);
			for (const int cell : cells)
			{
				if (static_cast<int>(crowd.size()) == 4) break;

				const glm::vec3 spot = NavGrid::GetCell(cell).floor;
				const float distance = Flat(spot, floor);
				if (distance < 6.0f || distance > 14.0f) continue;
				if (ctx.world.HasLineOfSight(floor + glm::vec3(0.0f, 1.0f, 0.0f), spot + glm::vec3(0.0f, 1.0f, 0.0f)) == false) continue;

				bool clear = true;
				for (const glm::vec3& post : posts) clear &= Flat(spot, post) >= 4.0f;
				for (const glm::vec3& one : places) clear &= Flat(spot, one) >= 5.0f;
				if (clear == false) continue;

				places.push_back(spot);
				crowd.push_back(&Spawn(ctx, ("civilian_" + std::to_string(crowd.size())).c_str(), spot, Yaw(spot, floor), "civilian"));
			}
			if (static_cast<int>(crowd.size()) < 3)
				ctx.Abort("only %zu civilians on the navigation grid 6 to 14 m from the start with a view of it", crowd.size());

			ctx.Wait(2.0f);

			// The shooter appears and the guards open fire on him.
			ctx.puppet.TeleportTo(floor);
			ctx.puppet.Hold(Posture::Still);

			const bool combat = ctx.WaitUntil([&]
			{
				const TargetStatus* status = HuntOf(ctx);
				return status != nullptr && status->phase == TargetPhase::Combat;
			}, 20.0f);
			ctx.Check(combat, "the fight opens a status of the hunt that is in Combat");
			if (combat == false) return;

			// What each civilian's awareness of him was while the status was in Combat: whether it had a meter of him at all, whether it was
			// scared, and on how many steps its meter was under the level the fighters are held at.
			struct Watched
			{
				bool meter = false;
				bool scared = false;
				int under = 0;
			};
			std::vector<Watched> watched(crowd.size());

			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			const double heldAt = ctx.Now();
			while (ctx.Now() - heldAt < 3.0)
			{
				ctx.Step();

				for (size_t i = 0; i < crowd.size(); ++i)
				{
					std::vector<Npc::AwarenessReading> readings;
					crowd[i]->GetAwareness(readings);

					float value = 0.0f;
					for (const Npc::AwarenessReading& reading : readings)
						if (reading.subject == puppet) value = std::max(value, reading.value);

					if (value <= 0.0f) continue;
					watched[i].meter = true;
					if (crowd[i]->GetMind().Morale() == NpcMorale::Steady) continue;

					watched[i].scared = true;
					if (value < meter.identify) ++watched[i].under;
				}
			}

			int known = 0, scared = 0, under = 0;
			for (const Watched& one : watched)
			{
				known += one.meter ? 1 : 0;
				scared += one.scared ? 1 : 0;
				under += one.under;
			}

			ctx.Info("%d of %zu had a meter of him, %d of them were scared, %d steps under %.2f", known, crowd.size(), scared, under, meter.identify);
			ctx.Check(known > 0, "the civilians that can see the fight have a meter of him (%d of %zu)", known, crowd.size());
			ctx.Check(scared > 0, "and some of them are scared by it (%d of %zu)", scared, crowd.size());
			ctx.Check(under == 0, "and every scared one of them holds it at full while the status is in Combat (%d steps under)", under);

			// He is gone: the status leaves Combat and what they know of him fades like any other's.
			ctx.puppet.Park(floor + Kit::FarAway);

			const double left = ctx.Now();
			bool gone = false;
			while (ctx.Now() - left < 40.0)
			{
				ctx.Step();
				const TargetStatus* status = HuntOf(ctx);
				if (status == nullptr || status->phase != TargetPhase::Combat)
				{
					gone = true;
					break;
				}
			}
			ctx.Check(gone, "once he is gone the status leaves Combat (%.1f s)", ctx.Now() - left);
			if (gone == false) return;

			// Their meters go down again: at least one of the ones that held it falls below the level within 30 s.
			const double faded = ctx.Now();
			bool decayed = false;
			float lowest = 1.0e9f;
			while (ctx.Now() - faded < 30.0)
			{
				ctx.Step();

				for (size_t i = 0; i < crowd.size(); ++i)
				{
					if (watched[i].meter == false) continue;

					std::vector<Npc::AwarenessReading> readings;
					crowd[i]->GetAwareness(readings);

					float value = 0.0f;
					for (const Npc::AwarenessReading& reading : readings)
						if (reading.subject == puppet) value = std::max(value, reading.value);

					lowest = std::min(lowest, value);
					if (value < meter.identify) decayed = true;
				}

				if (decayed) break;
			}

			ctx.Metric("seconds_to_leave_combat", gone ? ctx.Now() - left : -1.0);
			ctx.Metric("seconds_to_decay", decayed ? ctx.Now() - faded : -1.0);
			ctx.Metric("lowest_meter_after", lowest);
			ctx.Check(decayed, "and once the status is over their meters go down again (the lowest %.2f, under %.2f)", lowest, meter.identify);
		}

	void RegisterPanicScenarios()
	{
		static const struct
		{
			const char* name;
			void (*run)(Ctx&);
		} scenarios[] = {
			{ "panic_reaction_wave", ReactionWave },
			{ "panic_far_gunfire_scares", FarGunfireScares },
			{ "panic_sees_shooter_flees", SeesShooterFlees },
			{ "panic_blast_near_and_far", BlastNearAndFar },
			{ "panic_contagion_follows_the_crowd", ContagionFollowsTheCrowd },
			{ "panic_indoor_flight", IndoorFlight },
			{ "panic_crowd_spreads", CrowdSpreads },
			{ "panic_blocked_by_the_shooter_hides", BlockedByTheShooterHides },
			{ "panic_report_not_toward_the_danger", ReportNotTowardTheDanger },
			{ "panic_report_once_safe", ReportOnceSafe },
			{ "panic_crowd_budget", CrowdBudget },
			{ "panic_flees_far_out_of_sight", FleesFarOutOfSight },
			{ "panic_scatters_outward", ScattersOutward },
			{ "panic_keeps_running_while_shooting", KeepsRunningWhileShooting },
			{ "panic_trapped_hides_standing", TrappedHidesStanding },
			{ "panic_ignores_guard_while_broken", IgnoresGuardWhileBroken },
			{ "panic_moving_shooter", MovingShooter },
			{ "panic_stays_scared_while_hunted", StaysScaredWhileHunted },
			{ "panic_civilians_share_combat_detection", CiviliansShareCombatDetection },
			{ "panic_flight_stays_hidden", FlightStaysHidden },
		};

		for (const auto& entry : scenarios)
		{
			Scenario scenario;
			scenario.tier = "panic";
			scenario.name = entry.name;
			scenario.run = entry.run;
			Register(scenario);
		}
	}
}

#endif
