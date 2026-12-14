// Tier "sense": what a single NPC sees and hears (NPC_AI_DESIGN.md §5, §6.2), and what the HUD shows. The checks are
// derived from the perception tuning and the formulas of the Mind, with tolerances for the update granularity:
//
//   strength = zone factor x distance factor x visibility x light            (Observer, the vision profile)
//   fill/s   = fillRate x strength x motion x state x acuity x suspicion     (NpcMind::SenseSight)
//
// So the meter's rise has to match the sum of what the formula gives for what the guard's eyes report each step, and
// the eyes' strength has to match the formula for the reported zone and distance. Distance, crouching and motion
// matter because the numbers in the file say so.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/NpcBase.h"
#include "../../../UI/Player/UiNpcAwareness.h"

#include <AiPerception/Observer.h>
#include <AiPerception/ObservationTarget.h>
#include <Time.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

namespace AiTest
{
	namespace
	{
		constexpr const char* NpcClass = "npc_guard";
		constexpr const char* GuardName = "test_guard";

		constexpr float FillTolerance = 0.15f;     // meter rise against the formula
		constexpr float StrengthTolerance = 0.08f; // eyes against the formula
		constexpr float TimeTolerance = 0.20f;     // seconds of attention against the formula

		// A level of the meter inside the yellow half, where the alert stays what it was (yellow full raises it).
		float YellowLevel() { return NpcPerceptionTuning::Get().meter.suspect * 0.9f; }

		// The meter before the two-stage meter (Phase G): one rate, Suspect 0.7, Identify 1.0, the alert Wary from Suspect.
		// A shadow of it follows the same sightings, so the time to be identified can be held against what it was.
		struct LegacyMeter
		{
			static constexpr float FillRate = 0.6f;
			static constexpr float Suspect = 0.7f;
			static constexpr float Identify = 1.0f;
		};

		struct Placement
		{
			glm::vec3 position{};
			float yaw = 0.0f;
		};

		// A fresh guard of `className` on the floor where the puppet starts, after the map's own NPCs are gone. The guard
		// settles and turns to its post; the placement says where it ended up looking. The puppet is parked far away.
		Placement PlaceGuard(Ctx& ctx, const char* className, const glm::vec3& start)
		{
			ctx.world.RemoveNpcs();

			glm::vec3 floor;
			if (ctx.world.SnapToFloor(start, floor) == false)
				ctx.Abort("the start position has no navigation grid cell");

			const glm::vec3 spawn = floor + glm::vec3(0.0f, 1.4f, 0.0f);
			if (ctx.world.SpawnNpc(className, GuardName, spawn, 0.0f) == nullptr)
				ctx.Abort("could not spawn %s", className);

			ctx.puppet.Park(spawn + glm::vec3(300.0f, 100.0f, 300.0f));
			ctx.Wait(2.0f);

			const Snapshot* snapshot = ctx.probe.Find(GuardName);
			if (snapshot == nullptr)
				ctx.Abort("the spawned guard is not in the level");

			return { snapshot->position, snapshot->yaw };
		}

		NpcBase& GuardNpc(Ctx& ctx)
		{
			NpcBase* npc = dynamic_cast<NpcBase*>(ctx.world.FindNpc(GuardName));
			if (npc == nullptr)
				ctx.Abort("the guard is not an npc");
			return *npc;
		}

		float MeterOf(Ctx& ctx)
		{
			return GuardNpc(ctx).GetMind().MeterValue(ctx.puppet.Id());
		}

		// What the guard's eyes report about the puppet this step (null when it is not seen).
		const SightResult* SightOf(Ctx& ctx)
		{
			const NpcBase& guard = GuardNpc(ctx);
			if (guard.observer == nullptr) return nullptr;

			for (const SightResult& result : guard.observer->sightResults)
			{
				if (result.sense == SenseKind::Sight && result.target && result.target->ownerId == ctx.puppet.Id())
					return &result;
			}
			return nullptr;
		}

		float Saturate(float value) { return std::clamp(value, 0.0f, 1.0f); }

		// The vision profile's strength of a sighting (Observer::UpdateVisibilityProfiled) for the zone and distance it
		// reports, as it is once the target has been in view for a while (the zone's range grows by the hysteresis).
		float ExpectedStrength(const SightResult& result, float rangeScale)
		{
			const NpcVisionTuning& vision = NpcPerceptionTuning::Get().vision;

			float zoneFactor = vision.nearFactor;
			float zoneRange = vision.nearRange;
			if (result.zone == VisionZone::Focus)
			{
				zoneFactor = 1.0f;
				zoneRange = vision.focusRange * rangeScale;
			}
			else if (result.zone == VisionZone::Peripheral)
			{
				zoneFactor = vision.peripheralFactor;
				zoneRange = vision.peripheralRange * rangeScale;
			}
			zoneRange *= 1.0f + vision.hysteresis;

			const float distance = result.distance / result.target->noticeMaxDistanceMultiplier;
			float distanceFactor = 1.0f;
			if (distance > vision.closeDistance && zoneRange > vision.closeDistance)
				distanceFactor = glm::mix(1.0f, vision.farFactor, Saturate((distance - vision.closeDistance) / (zoneRange - vision.closeDistance)));

			const float light = glm::mix(vision.darkFactor, 1.0f, Saturate(result.target->lightLevel / std::max(vision.litLevel, 0.001f)));
			return zoneFactor * distanceFactor * Saturate(result.target->visibility) * light;
		}

		float MotionFactor(TargetMotion motion)
		{
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			switch (motion)
			{
			case TargetMotion::Still: return meter.motionStill;
			case TargetMotion::Run: return meter.motionRun;
			case TargetMotion::CrouchWalk: return meter.motionCrouchWalk;
			case TargetMotion::CrouchStill: return meter.motionCrouchStill;
			default: return meter.motionWalk;
			}
		}

		TargetMotion MotionOf(Posture posture)
		{
			switch (posture)
			{
			case Posture::Run: return TargetMotion::Run;
			case Posture::CrouchWalk: return TargetMotion::CrouchWalk;
			case Posture::CrouchStill: return TargetMotion::CrouchStill;
			case Posture::Walk: return TargetMotion::Walk;
			default: return TargetMotion::Still;
			}
		}

		// Watches the meter fill. Every step it adds what the Mind's formula gives for what the eyes reported, so the sum
		// can be held against the real rise of the meter.
		struct Gauge
		{
			double expectedRise = 0.0;     // sum of fill x dt
			double strengthSeconds = 0.0;  // integral of the sighting strength
			double seconds = 0.0;          // time the puppet was seen
			double motionMatches = 0.0;    // seconds the puppet's motion was the one asked for
			double steps = 0.0;
			float start = 0.0f;
			float lastStrength = 0.0f;
			float legacyValue = 0.0f;      // the meter as it was before Phase G, fed the same sightings
			double legacyIdentifiedAt = -1.0; // seconds in sight when it got to Identify

			void Begin(Ctx& ctx) { *this = Gauge(); start = MeterOf(ctx); }

			// One step of the scenario with the bookkeeping.
			void Step(Ctx& ctx, TargetMotion wanted)
			{
				const NpcBase& guard = GuardNpc(ctx);
				const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
				const NpcAlert alert = guard.GetMind().alert; // what the Mind multiplied by during this step

				ctx.Step();

				const SightResult* sight = SightOf(ctx);
				steps += StepSeconds;
				if (sight == nullptr) return;

				const TargetMotion motion = sight->target->motion;
				const float fill = meter.fillRate * sight->strength * MotionFactor(motion) * meter.stateMul[static_cast<int>(alert)]
					* guard.GetProfile().acuity * NpcFactionTable::Get().suspicion.hostile;

				const float legacyState = legacyValue >= LegacyMeter::Suspect ? meter.stateMul[static_cast<int>(NpcAlert::Wary)] : meter.stateMul[0];
				legacyValue += LegacyMeter::FillRate * sight->strength * MotionFactor(motion) * legacyState
					* guard.GetProfile().acuity * NpcFactionTable::Get().suspicion.hostile * StepSeconds;
				if (legacyValue >= LegacyMeter::Identify && legacyIdentifiedAt < 0.0)
					legacyIdentifiedAt = seconds;

				expectedRise += fill * StepSeconds;
				strengthSeconds += sight->strength * StepSeconds;
				seconds += StepSeconds;
				lastStrength = sight->strength;
				if (motion == wanted) motionMatches += StepSeconds;
			}

			float Rise(Ctx& ctx) const { return MeterOf(ctx) - start; }
		};

		// Steps until the meter reaches `level` or `timeout` runs out; returns the seconds it took (-1: never).
		double FillTo(Ctx& ctx, Gauge& gauge, TargetMotion wanted, float level, float timeout, const std::function<void()>& upkeep = nullptr)
		{
			const double started = ctx.Now();
			while (MeterOf(ctx) < level)
			{
				if (ctx.Now() - started > timeout) return -1.0;
				if (upkeep) upkeep();
				gauge.Step(ctx, wanted);
			}
			return ctx.Now() - started;
		}

		void CheckGauge(Ctx& ctx, const Gauge& gauge, const char* what)
		{
			const float rise = gauge.Rise(ctx);
			ctx.Check(std::abs(rise - gauge.expectedRise) <= FillTolerance * std::max(rise, 0.1f),
				"%s: the meter rose %.2f, the formula (fillRate x strength x motion x state x acuity x suspicion) gives %.2f", what, rise, gauge.expectedRise);
		}

		// ── Sight ────────────────────────────────────────────────────────────────────────────────────────────

		// A still player in front of the guard, 5, 12 and 20 m away: the nearer, the faster, as the distance factor says.
		void SightDistances(Ctx& ctx)
		{
			const glm::vec3 start = ctx.puppet.Position();
			const float distances[3] = { 5.0f, 12.0f, 20.0f };
			double times[3] = { -1.0, -1.0, -1.0 };
			float strengths[3] = { 0.0f, 0.0f, 0.0f };

			for (int i = 0; i < 3; ++i)
			{
				// A fresh guard for every trial: one that has already noticed keeps its meter up for a long time.
				const Placement placed = PlaceGuard(ctx, NpcClass, start);

				glm::vec3 spot;
				if (ctx.world.FindClearSpot(placed.position, distances[i], placed.yaw, 12.0f, spot) == false)
				{
					ctx.Info("no open ground %.0f m in front of the guard", distances[i]);
					continue;
				}

				ctx.puppet.TeleportTo(spot);
				ctx.puppet.Hold(Posture::Still);

				Gauge gauge;
				gauge.Begin(ctx);
				times[i] = FillTo(ctx, gauge, TargetMotion::Still, YellowLevel(), 40.0f);

				char name[64];
				snprintf(name, sizeof(name), "seconds_to_reach_%.2f_standing_%.0fm", YellowLevel(), distances[i]);
				ctx.Metric(name, times[i]);

				const SightResult* sight = SightOf(ctx);
				ctx.Check(times[i] > 0.0 && sight != nullptr, "a standing player %.0f m in front of the guard fills its meter to %.2f (%.1f s)", distances[i], YellowLevel(), times[i]);
				if (sight == nullptr) continue;

				strengths[i] = sight->strength;
				ctx.Check(sight->zone == VisionZone::Focus, "%.0f m in front is seen by the focus zone", distances[i]);

				const float expected = ExpectedStrength(*sight, 1.0f);
				ctx.Check(std::abs(sight->strength - expected) <= StrengthTolerance * expected,
					"%.0f m: the eyes report strength %.2f, the vision profile gives %.2f at %.1f m", distances[i], sight->strength, expected, sight->distance);

				CheckGauge(ctx, gauge, name);
			}

			if (times[0] > 0.0 && times[1] > 0.0)
				ctx.Check(times[0] < times[1], "closer is faster: 5 m %.1f s, 12 m %.1f s", times[0], times[1]);
			if (times[1] > 0.0 && times[2] > 0.0)
				ctx.Check(times[1] < times[2], "closer is faster: 12 m %.1f s, 20 m %.1f s", times[1], times[2]);
			if (times[0] > 0.0 && times[2] > 0.0 && strengths[0] > 0.0f && strengths[2] > 0.0f)
			{
				const double ratio = times[2] / times[0];
				const double expected = strengths[0] / strengths[2];
				ctx.Check(std::abs(ratio - expected) <= TimeTolerance * expected, "20 m takes %.2f times as long as 5 m, the strengths give %.2f", ratio, expected);
			}
		}

		// The zones of the vision profile: what each reports at a place around the guard.
		void SightZones(Ctx& ctx)
		{
			const NpcVisionTuning& vision = NpcPerceptionTuning::Get().vision;
			const glm::vec3 start = ctx.puppet.Position();

			struct Place
			{
				const char* what;
				float distance;
				float yawOffset;
				VisionZone expected;
			};

			const Place places[] = {
				{ "in front", 6.0f, 0.0f, VisionZone::Focus },
				{ "to the side", 6.0f, 85.0f, VisionZone::Peripheral },
				{ "behind", 6.0f, 180.0f, VisionZone::None },
				{ "in front beyond the focus range", vision.focusRange + 6.0f, 0.0f, VisionZone::None }
			};

			Placement placed;

			for (const Place& place : places)
			{
				// A fresh guard each time: one that has noticed the puppet turns to it.
				placed = PlaceGuard(ctx, NpcClass, start);

				glm::vec3 spot;
				if (ctx.world.FindClearSpot(placed.position, place.distance, placed.yaw + place.yawOffset, 15.0f, spot, 2.5f) == false)
				{
					ctx.Info("no open ground %s (%.0f m)", place.what, place.distance);
					continue;
				}

				ctx.puppet.TeleportTo(spot);
				ctx.puppet.Hold(Posture::Still);
				ctx.Wait(0.8f);

				const SightResult* sight = SightOf(ctx);
				const VisionZone zone = sight ? sight->zone : VisionZone::None;
				ctx.Check(zone == place.expected, "%s (%.0f m): zone %d, expected %d (0 none, 1 focus, 2 peripheral)", place.what, place.distance,
					static_cast<int>(zone), static_cast<int>(place.expected));

				if (sight != nullptr && zone == place.expected)
				{
					const float expected = ExpectedStrength(*sight, 1.0f);
					ctx.Check(std::abs(sight->strength - expected) <= StrengthTolerance * expected, "%s: strength %.2f, the profile gives %.2f", place.what, sight->strength, expected);
				}
				if (place.expected == VisionZone::None)
					ctx.Check(MeterOf(ctx) <= 0.01f, "%s: nothing fills the meter (%.2f)", place.what, MeterOf(ctx));
			}

			// Behind a wall.
			placed = PlaceGuard(ctx, NpcClass, start);

			glm::vec3 hidden;
			if (ctx.world.FindHiddenSpot(placed.position, 4.0f, 14.0f, hidden))
			{
				ctx.puppet.TeleportTo(hidden);
				ctx.puppet.Hold(Posture::Still);
				ctx.Wait(8.0f);
				ctx.Check(SightOf(ctx) == nullptr && MeterOf(ctx) <= 0.01f, "a player out of line of sight fills nothing (%.2f)", MeterOf(ctx));
			}
			else
			{
				ctx.Info("no spot out of the guard's sight 4 to 14 m away");
			}
		}

		// Posture and motion, 14 to 20 m in front (outside the 8 m a footstep is heard at): the strength-seconds the meter needs
		// per unit are 1 / (fillRate x motion factor), so crouching is slower than standing, walking faster, running fastest.
		void SightMotion(Ctx& ctx)
		{
			const glm::vec3 start = ctx.puppet.Position();
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			Placement placed = PlaceGuard(ctx, NpcClass, start);

			glm::vec3 nearSpot, farSpot;
			if (ctx.world.FindClearSpot(placed.position, 14.0f, placed.yaw, 10.0f, nearSpot) == false
				|| ctx.world.FindClearSpot(placed.position, 20.0f, placed.yaw, 10.0f, farSpot) == false)
			{
				ctx.Info("no open ground 14 and 20 m in front of the guard");
				return;
			}

			const Posture postures[] = { Posture::CrouchStill, Posture::CrouchWalk, Posture::Still, Posture::Walk, Posture::Run };
			const float level = YellowLevel();
			double needed[5] = {};

			for (int i = 0; i < 5; ++i)
			{
				const Posture posture = postures[i];
				const bool moving = posture == Posture::Walk || posture == Posture::Run || posture == Posture::CrouchWalk;

				placed = PlaceGuard(ctx, NpcClass, start);

				ctx.puppet.TeleportTo(nearSpot);
				ctx.puppet.Hold(posture);

				bool toFar = true;
				auto pace = [&]
				{
					if (moving && ctx.puppet.Moving() == false)
					{
						ctx.puppet.MoveTo(toFar ? farSpot : nearSpot, posture);
						toFar = !toFar;
					}
				};

				Gauge gauge;
				gauge.Begin(ctx);
				const double seconds = FillTo(ctx, gauge, MotionOf(posture), level, 60.0f, pace);

				char name[64];
				snprintf(name, sizeof(name), "seconds_to_reach_%.2f_%s", level, PostureName(posture));
				ctx.Metric(name, seconds);

				ctx.Check(seconds > 0.0, "%s: the meter reaches %.1f (%.1f s)", PostureName(posture), level, seconds);
				if (seconds <= 0.0) continue;

				CheckGauge(ctx, gauge, PostureName(posture));

				ctx.Check(gauge.motionMatches >= 0.7 * gauge.seconds, "%s: the puppet looked like it (%.0f%% of the time)", PostureName(posture),
					100.0 * gauge.motionMatches / std::max(gauge.seconds, 1.0e-3));

				// Strength-seconds needed for the level: level / (fillRate x motion) when it stays Calm.
				needed[i] = gauge.strengthSeconds;
				const double expected = level / (meter.fillRate * MotionFactor(MotionOf(posture)));
				const double tolerance = moving ? 0.35 : TimeTolerance; // a moving puppet spends its first seconds getting to pace
				snprintf(name, sizeof(name), "strength_seconds_to_reach_%.2f_%s", level, PostureName(posture));
				ctx.Metric(name, needed[i]);
				ctx.Check(std::abs(needed[i] - expected) <= tolerance * expected, "%s: %.2f strength-seconds to reach %.1f, the motion factor gives %.2f",
					PostureName(posture), needed[i], level, expected);
			}

			// Crouching still < crouch-walking < standing < walking < running, by the motion factors.
			for (int i = 0; i + 1 < 5; ++i)
			{
				if (needed[i] > 0.0 && needed[i + 1] > 0.0)
					ctx.Check(needed[i] > needed[i + 1], "%s needs more strength-seconds (%.2f) than %s (%.2f)", PostureName(postures[i]), needed[i],
						PostureName(postures[i + 1]), needed[i + 1]);
			}
		}

		// From a first glimpse to being identified at 8 m: noticed, yellow full (the alert goes up and the fill with it),
		// red full. The strength-seconds follow the staged formula.
		void SightIdentify(Ctx& ctx)
		{
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			const Placement placed = PlaceGuard(ctx, NpcClass, ctx.puppet.Position());

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(placed.position, 8.0f, placed.yaw, 10.0f, spot) == false)
			{
				ctx.Info("no open ground 8 m in front of the guard");
				return;
			}

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			Gauge gauge;
			gauge.Begin(ctx);

			const double noticed = FillTo(ctx, gauge, TargetMotion::Still, meter.notice, 30.0f);
			const double suspected = FillTo(ctx, gauge, TargetMotion::Still, meter.suspect, 30.0f);
			const double identified = FillTo(ctx, gauge, TargetMotion::Still, meter.identify, 30.0f);
			ctx.Metric("seconds_to_notice", noticed);
			ctx.Metric("seconds_to_yellow_full_total", suspected);
			ctx.Metric("seconds_to_red_full_total", identified);

			ctx.Check(noticed > 0.0 && suspected > 0.0 && identified > 0.0, "noticed %.1f s, yellow full %.1f s, red full %.1f s after the first glimpse", noticed, suspected, identified);
			if (identified <= 0.0) return;

			CheckGauge(ctx, gauge, "identify");

			// Strength-seconds: up to yellow full in Calm, the rest at the Wary multiplier (the Curious concern raises the alert).
			const double base = meter.fillRate * MotionFactor(TargetMotion::Still) * GuardNpc(ctx).GetProfile().acuity * NpcFactionTable::Get().suspicion.hostile;
			const double expected = meter.suspect / (base * meter.stateMul[0]) + (meter.identify - meter.suspect) / (base * meter.stateMul[1]);
			ctx.Check(std::abs(gauge.strengthSeconds - expected) <= TimeTolerance * expected, "%.2f strength-seconds to be identified, the staged formula gives %.2f",
				gauge.strengthSeconds, expected);

			ctx.Check(ctx.WaitUntil([&] { return GuardNpc(ctx).GetMind().TopConcern() != nullptr
				&& GuardNpc(ctx).GetMind().TopConcern()->type == NpcConcernType::Threat; }, 3.0f), "a seen, identified armed player is a threat to the guard");

			// Save and load: the concern comes back, still pointing at the place the Person record holds.
			const NpcMind& mind = GuardNpc(ctx).GetMind();
			const NpcConcern* top = mind.TopConcern();
			if (top == nullptr) return;

			NpcMind loaded;
			loaded.Deserialize(mind.Serialize(Time::GameTime), Time::GameTime);

			const NpcConcern* back = loaded.TopConcern();
			ctx.Check(back != nullptr && back->subject == top->subject && back->type == top->type, "the saved concern is loaded back");
			ctx.Check(back != nullptr && glm::distance(loaded.ConcernPosition(*back), mind.ConcernPosition(*top)) < 0.01f,
				"and it points at the same place (%.1f m apart)", back ? glm::distance(loaded.ConcernPosition(*back), mind.ConcernPosition(*top)) : -1.0f);
			ctx.Check(std::abs(loaded.MeterValue(top->subject) - mind.MeterValue(top->subject)) < 0.001f, "and so is the meter (%.2f vs %.2f)",
				loaded.MeterValue(top->subject), mind.MeterValue(top->subject));
		}

		// The time to be identified (red full) at `distance`, against what it was before the two-stage meter: the same sightings fed to
		// the old meter give the old time. It is 15 to 25 % longer. Beyond the 8 m a footstep is heard at, one guard to a scenario (the
		// first identification puts a floor under the alert of the area), the time counted is the time the player was in sight.
		void SightRedFullAgainstLegacy(Ctx& ctx, float distance)
		{
			const Placement placed = PlaceGuard(ctx, NpcClass, ctx.puppet.Position());

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(placed.position, distance, placed.yaw, 12.0f, spot) == false)
			{
				ctx.Info("no open ground %.0f m in front of the guard", distance);
				return;
			}

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			Gauge gauge;
			gauge.Begin(ctx);
			const double reached = FillTo(ctx, gauge, TargetMotion::Still, NpcPerceptionTuning::Get().meter.identify, 80.0f);
			const double now = gauge.seconds;
			const double before = gauge.legacyIdentifiedAt;
			const double ratio = before > 0.0 ? now / before : -1.0;

			ctx.Metric("seconds_in_sight_to_red_full", now);
			ctx.Metric("seconds_in_sight_to_identify_before", before);
			ctx.Metric("ratio", ratio);

			ctx.Check(reached > 0.0 && before > 0.0, "%.0f m: red full after %.2f s in sight, identified after %.2f s with the old meter", distance, now, before);
			ctx.Check(ratio >= 1.12 && ratio <= 1.27, "%.0f m: %.0f %% longer than before (15 to 25 %% wanted)", distance, (ratio - 1.0) * 100.0);
		}

		// Yellow full: the guard has seen something and looks into it, while red (it saw the target) is still to come.
		void SightYellowFullInvestigates(Ctx& ctx)
		{
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			const Placement placed = PlaceGuard(ctx, NpcClass, ctx.puppet.Position());

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(placed.position, 8.0f, placed.yaw, 10.0f, spot) == false)
			{
				ctx.Info("no open ground 8 m in front of the guard");
				return;
			}

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			Gauge gauge;
			gauge.Begin(ctx);
			const double yellow = FillTo(ctx, gauge, TargetMotion::Still, meter.suspect, 30.0f);
			ctx.Check(yellow > 0.0, "the meter gets to yellow full (%.2f s)", yellow);
			if (yellow <= 0.0) return;

			const NpcMind& mind = GuardNpc(ctx).GetMind();
			const NpcConcern* concern = mind.TopConcern();
			ctx.Check(concern != nullptr && concern->type == NpcConcernType::Curious, "yellow full raises a curious concern, not a threat");
			ctx.Check(mind.MeterValue(ctx.puppet.Id()) < meter.identify, "and red is not reached (%.2f)", mind.MeterValue(ctx.puppet.Id()));

			const CombatCoordinator* director = CombatCoordinator::Get();
			const bool investigates = ctx.WaitUntil([&] { return director->IsMember(GuardNpc(ctx).Id, SituationKind::Investigate, ctx.puppet.Id()); }, 1.0f);
			ctx.Check(investigates, "the guard goes to look into it");
			ctx.Check(mind.MeterValue(ctx.puppet.Id()) < meter.identify, "before it has seen the target (%.2f)", mind.MeterValue(ctx.puppet.Id()));
		}

		// ── HUD ──────────────────────────────────────────────────────────────────────────────────────────────

		// The markers: shown while the meter rises, yellow then red; none at red full or in combat; faded out when it holds or falls.
		void HudMarkers(Ctx& ctx)
		{
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			const float fadeTime = NpcPerceptionTuning::Get().hud.fadeTime;
			const glm::vec3 start = ctx.puppet.Position();
			const Placement placed = PlaceGuard(ctx, NpcClass, start);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(placed.position, 8.0f, placed.yaw, 10.0f, spot) == false)
			{
				ctx.Info("no open ground 8 m in front of the guard");
				return;
			}

			const NpcBase& guard = GuardNpc(ctx);
			const std::string playerId = ctx.puppet.Id();
			NpcAwarenessMarkers markers;

			auto read = [&](const NpcBase& npc, NpcAwarenessMarkers& tracker)
			{
				const AwarenessMarker marker = tracker.Read(npc, playerId, Time::GameTime);
				tracker.EndFrame(Time::GameTime);
				return marker;
			};

			// Rising: a marker, yellow below the half and red above it.
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			int yellowShown = 0, redShown = 0, wrongColour = 0, hiddenWhileRising = 0, shownAtFull = 0;
			float last = 0.0f;

			// The markers read the NPC's snapshot for the HUD, so the meter is the one they report.
			for (int i = 0; i < 600 && MeterOf(ctx) < meter.identify; ++i)
			{
				ctx.Step();
				const AwarenessMarker marker = read(guard, markers);
				const float value = marker.value;

				if (value > last + 0.0001f && last > 0.02f && value < meter.identify)
				{
					if (marker.alpha < 0.99f) ++hiddenWhileRising;
					if (marker.red) ++redShown; else ++yellowShown;
					if (std::abs(value - meter.suspect) > 0.05f && marker.red != (value >= meter.suspect)) ++wrongColour;
				}
				if (value >= meter.identify && marker.alpha > 0.0f) ++shownAtFull;
				last = value;
			}

			ctx.Check(yellowShown > 3 && redShown > 3, "while the meter rises there is a marker, yellow in the first half (%d frames) and red in the second (%d frames)", yellowShown, redShown);
			ctx.Check(hiddenWhileRising == 0 && wrongColour == 0, "fully shown and in the colour of its half every frame (%d hidden, %d wrong)", hiddenWhileRising, wrongColour);
			ctx.Check(shownAtFull == 0 && read(guard, markers).alpha == 0.0f, "no marker at red full");

			// In combat nothing is shown: the guard is under the Combat status, so its meter stays full (shared combat is full detection, 10.1)
			// and there is no rise to show.
			ctx.puppet.Park(spot + glm::vec3(300.0f, 100.0f, 300.0f));
			ctx.Wait(4.0f);

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			int framesInCombat = 0, notFullInCombat = 0, shownInCombat = 0;
			for (int i = 0; i < 90; ++i)
			{
				ctx.Step();
				const AwarenessMarker marker = read(guard, markers);

				if (guard.GetAlert() != NpcAlert::Combat) continue;

				++framesInCombat;
				if (marker.value < meter.identify) ++notFullInCombat;
				if (marker.alpha > 0.0f) ++shownInCombat;
			}

			ctx.Check(framesInCombat > 60, "the guard was still in combat (%d frames)", framesInCombat);
			ctx.Check(notFullInCombat == 0, "and its meter stayed full through the Combat status (%d frames below)", notFullInCombat);
			ctx.Check(shownInCombat == 0, "so a guard in combat shows no marker (%d frames)", shownInCombat);

			// Holding and falling: the marker fades out over the fade time and stays out.
			const Placement second = PlaceGuard(ctx, NpcClass, start);
			if (ctx.world.FindClearSpot(second.position, 8.0f, second.yaw, 10.0f, spot) == false)
			{
				ctx.Info("no open ground 8 m in front of the second guard");
				return;
			}

			const NpcBase& watcher = GuardNpc(ctx);
			NpcAwarenessMarkers fadeMarkers;

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);

			float peak = 0.0f;
			while (MeterOf(ctx) < 0.4f && ctx.Now() < 60.0)
			{
				ctx.Step();
				peak = std::max(peak, read(watcher, fadeMarkers).alpha);
			}
			ctx.Check(peak > 0.99f, "a rising meter shows its marker in full (%.2f)", peak);

			ctx.puppet.Park(spot + glm::vec3(300.0f, 100.0f, 300.0f));

			const double lastRise = Time::GameTime;
			float previous = 1.0f;
			bool monotone = true;
			double gone = -1.0;

			for (int i = 0; i < 60; ++i)
			{
				ctx.Step();
				const AwarenessMarker marker = read(watcher, fadeMarkers);

				monotone &= marker.alpha <= previous + 0.001f;
				previous = marker.alpha;
				if (gone < 0.0 && marker.alpha <= 0.0f) gone = Time::GameTime - lastRise;
			}

			ctx.Metric("seconds_marker_fades_out", gone);
			ctx.Check(monotone && gone > 0.0 && gone <= fadeTime + 0.2, "when the meter holds the marker fades out within the fade time (%.2f s of %.2f)", gone, fadeTime);
			ctx.Check(MeterOf(ctx) > 0.01f && read(watcher, fadeMarkers).alpha == 0.0f, "the meter is still there (%.2f) and the marker stays out while it holds and falls", MeterOf(ctx));
		}

		// The HUD reads the same value the guard holds (UiNpcAwareness reads it through GetAwareness).
		void HudMeterFollowsDetection(Ctx& ctx, const char* className)
		{
			const Placement placed = PlaceGuard(ctx, className, ctx.puppet.Position());

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(placed.position, 8.0f, placed.yaw, 10.0f, spot) == false)
			{
				ctx.Info("no open ground 8 m in front of the guard");
				return;
			}

			NpcBase* guard = ctx.world.FindNpc(GuardName);
			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(3.0f);

			std::vector<NpcBase::AwarenessReading> readings;
			guard->GetAwareness(readings);

			float hudValue = 0.0f;
			for (const auto& reading : readings)
			{
				if (reading.subject == ctx.puppet.Id()) hudValue = reading.value;
			}

			const Snapshot* snapshot = ctx.probe.Find(GuardName);
			ctx.Check(guard->GetMind().Sees(ctx.puppet.Id()) || (snapshot && snapshot->perceives), "the guard sees the player in the open");
			ctx.Check(hudValue > 0.05f, "the HUD has a meter value for a guard that is watching the player (%.2f)", hudValue);
			ctx.Check(snapshot != nullptr && std::abs(hudValue - snapshot->detection) < 0.15f, "the HUD value matches the guard's detection (%.2f vs %.2f)", hudValue,
				snapshot ? snapshot->detection : -1.0f);
		}

		void HudMeterNpc(Ctx& ctx) { HudMeterFollowsDetection(ctx, NpcClass); }

		// ── Map classes ──────────────────────────────────────────────────────────────────────────────────────

		// Every NPC class name makes an NPC of its faction that stands in the level and runs its brain.
		void MapClasses(Ctx& ctx)
		{
			struct Mapping
			{
				const char* className;
				const char* faction;
			};

			const Mapping mappings[] =
			{
				{ "npc_guard", "watch" }, { "npc_guard_melee", "watch" }, { "npc_guard_hybrid", "watch" }, { "npc_officer", "watch" },
				{ "npc_bandit", "bandit" }, { "npc_bandit_melee", "bandit" }, { "npc_bandit_hybrid", "bandit" },
				{ "npc_civilian", "citizen" }, { "npc_guard_dog", "watch" },
			};

			ctx.world.RemoveNpcs();

			glm::vec3 floor;
			if (ctx.world.SnapToFloor(ctx.puppet.Position(), floor) == false)
				ctx.Abort("the start position has no navigation grid cell");

			int index = 0;
			for (const Mapping& mapping : mappings)
			{
				const glm::vec3 spawn = floor + glm::vec3(1.5f * index++, 1.4f, 0.0f);
				NpcBase* npc = ctx.world.SpawnNpc(mapping.className, std::string("class_") + mapping.className, spawn, 0.0f);

				ctx.Check(npc != nullptr, "%s makes an Npc", mapping.className);
				if (npc == nullptr) continue;

				ctx.Check(npc->GetFractionTag() == mapping.faction, "%s is of the faction %s (%s)", mapping.className, mapping.faction, npc->GetFractionTag().c_str());
				ctx.Check(npc->ClassName == mapping.className, "and keeps its class name (%s)", npc->ClassName.c_str());
			}

			ctx.puppet.Park(floor + glm::vec3(300.0f, 100.0f, 300.0f));
			ctx.Wait(2.0f);

			for (const Mapping& mapping : mappings)
			{
				const Snapshot* snapshot = ctx.probe.Find(std::string("class_") + mapping.className);
				ctx.Check(snapshot != nullptr && snapshot->alive, "%s stands in the level and runs its brain", mapping.className);
			}
		}

		// ── Hearing ──────────────────────────────────────────────────────────────────────────────────────────

		// A gunshot is heard inside its radius (40 m) and not from outside the world: an Alarmed guard goes to look.
		void HearingGunshot(Ctx& ctx)
		{
			const Placement placed = PlaceGuard(ctx, NpcClass, ctx.puppet.Position());
			const glm::vec3 home = placed.position;

			auto reacted = [&]
			{
				const Snapshot* guard = ctx.probe.Find(GuardName);
				return guard && (guard->speed > 0.5f || glm::distance(guard->position, home) > 1.0f);
			};

			// Far outside the world: not heard.
			ctx.puppet.Park(home + glm::vec3(400.0f, 100.0f, 400.0f));
			ctx.Wait(1.0f);
			ctx.puppet.Shoot();
			ctx.Wait(8.0f);
			ctx.Check(reacted() == false && GuardNpc(ctx).GetAlert() == NpcAlert::Calm, "a shot 560 m away is not heard");

			// 20 m away, a wall or not: heard (the gunshot radius is 40 m).
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(home, 20.0f, placed.yaw, 180.0f, spot, 4.0f) == false
				&& ctx.world.FindHiddenSpot(home, 15.0f, 25.0f, spot) == false)
			{
				ctx.Info("no floor 15 to 25 m from the guard");
				return;
			}

			ctx.puppet.TeleportTo(spot);
			ctx.Wait(1.0f);
			ctx.puppet.Shoot();
			const bool heard = ctx.WaitUntil(reacted, 8.0f);
			ctx.Check(heard, "a gunshot 20 m away makes the guard react within 8 s");
			ctx.Check(ctx.WaitUntil([&] { return GuardNpc(ctx).GetAlert() >= NpcAlert::Alarmed; }, 2.0f), "and an alarm sound makes it at least Alarmed");
		}

		// A footstep is heard inside its radius (8 m) and adds to the awareness of whoever made it, though it never identifies.
		void HearingFootsteps(Ctx& ctx)
		{
			const NpcSoundTuning& footstep = NpcPerceptionTuning::Get().SoundFor("footstep");
			const glm::vec3 start = ctx.puppet.Position();

			for (const float distance : { footstep.radius * 0.6f, footstep.radius * 2.0f })
			{
				const Placement placed = PlaceGuard(ctx, NpcClass, start);

				glm::vec3 spot;
				if (ctx.world.FindClearSpot(placed.position, distance, placed.yaw + 180.0f, 20.0f, spot, 2.0f) == false)
				{
					ctx.Info("no open ground %.1f m behind the guard", distance);
					continue;
				}

				ctx.puppet.TeleportTo(spot);
				ctx.puppet.Hold(Posture::Still);
				ctx.Wait(1.0f);
				ctx.puppet.Emit(NpcSoundType::Footstep);
				ctx.Wait(0.5f);

				const float value = MeterOf(ctx);
				if (distance < footstep.radius)
					ctx.Check(value > 0.02f && value < 1.0f, "a footstep %.1f m behind the guard (radius %.0f m) raises its awareness without identifying (%.2f)", distance, footstep.radius, value);
				else
					ctx.Check(value <= 0.01f, "a footstep %.1f m away (radius %.0f m) is not heard (%.2f)", distance, footstep.radius, value);
			}
		}
	}

	void RegisterSenseScenarios()
	{
		Scenario scenario;
		scenario.tier = "sense";
		scenario.timeLimit = 400.0f;

		scenario.name = "sense_sight_distances";
		scenario.run = SightDistances;
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_sight_zones";
		scenario.run = SightZones;
		Register(scenario);

		scenario.name = "sense_sight_motion";
		scenario.run = SightMotion;
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_sight_identify";
		scenario.run = SightIdentify;
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_red_full_against_legacy_10m";
		scenario.run = [](Ctx& ctx) { SightRedFullAgainstLegacy(ctx, 10.0f); };
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_red_full_against_legacy_15m";
		scenario.run = [](Ctx& ctx) { SightRedFullAgainstLegacy(ctx, 15.0f); };
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_red_full_against_legacy_20m";
		scenario.run = [](Ctx& ctx) { SightRedFullAgainstLegacy(ctx, 20.0f); };
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_yellow_full_investigates";
		scenario.run = SightYellowFullInvestigates;
		scenario.watchHostile = true;
		Register(scenario);
		scenario.watchHostile = false;

		scenario.name = "sense_hud_markers";
		scenario.run = HudMarkers;
		Register(scenario);

		scenario.name = "sense_hud_meter_npc";
		scenario.run = HudMeterNpc;
		Register(scenario);

		scenario.name = "sense_map_classes";
		scenario.run = MapClasses;
		Register(scenario);

		scenario.name = "sense_hearing_gunshot";
		scenario.run = HearingGunshot;
		Register(scenario);

		scenario.name = "sense_hearing_footsteps";
		scenario.run = HearingFootsteps;
		Register(scenario);
	}
}

#endif
