// Tier "panic": how a crowd of civilians reacts to a shot, a blast and a shooter, and runs (NPC_AI_DESIGN.md §14, §25.15, Phase L). The reaction comes
// later the farther away it is and is classified by the threat to the civilian (the shooter in view: a flight; a shot or blast heard from afar:
// a fright); the flight follows one flee field per Panic situation (targets calculated on the navigation grid, never past the danger, never in
// his line of fire, doorways shared); a witness never goes toward the danger to report; and a crowd of 120 stays inside a frame budget.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/Brain/NpcSounds.h"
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
			ctx.Check(end >= PanicData().targetMin * 0.5f, "%.0f m from him (%.1f m)", PanicData().targetMin * 0.5f, end);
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

		// The shooter stands at the only way out: it does not run past him, it stays down out of the way.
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
			Watch cowered;
			while (ctx.Now() - at < 12.0)
			{
				ctx.Step();
				closest = std::min(closest, Flat(civilian.Position, corner.threat));
				cowered.Note(Doing(civilian) == "cower", ctx.Now(), at);
			}

			ctx.Check(civilian.GetMind().Morale() == NpcMorale::Broken, "its nerve is broken");
			ctx.Check(closest >= start - 0.8f, "it does not run past him (%.1f m at the nearest, from %.1f m)", closest, start);
			ctx.Check(cowered.Seen() && Doing(civilian) == "cower", "it stays down where it is (%s)", Doing(civilian).c_str());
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

			const NpcSituation* situation = NpcDirector::Get()->FindSituation(SituationKind::Panic, "gunman");
			ctx.Check(situation != nullptr && situation->Members().size() == crowd.size(), "all %d are in one Panic situation", situation ? static_cast<int>(situation->Members().size()) : 0);
			ctx.Check(situationMean <= 4.0 && situationWorst <= 12.0, "the situation costs %.2f ms on average, %.2f ms at the most (budget 4 and 12)", situationMean, situationWorst);
			ctx.Check(mean - idle <= 8.0, "a frame with the panic costs %.2f ms more than one without (%.2f against %.2f; budget 8)", mean - idle, mean, idle);

			int safe = 0, moved = 0;
			for (size_t i = 0; i < crowd.size(); ++i)
			{
				const bool far = Flat(crowd[i]->Position, danger) >= 20.0f;
				const bool hiding = Doing(*crowd[i]) == "hide" || Doing(*crowd[i]) == "cower";
				safe += far || hiding ? 1 : 0;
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
			ctx.Check(safe >= static_cast<int>(crowd.size()) * 8 / 10, "%d of %d ended far from the danger or hiding", safe, static_cast<int>(crowd.size()));
			ctx.Check(moved >= static_cast<int>(crowd.size()) * 8 / 10, "%d of %d ran", moved, static_cast<int>(crowd.size()));
		}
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
