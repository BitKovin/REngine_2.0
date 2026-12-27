#include "AiTest.h"
#include "AiTestShots.h"

#ifndef DISTRIBUTION

#include <EngineMain.h>
#include <Level.hpp>
#include <AssetRegistry.h>
#include <Logger.hpp>
#include <Time.hpp>
#include <FileSystem/FileSystem.h>
#include <Entities/Editor/LogicGraph.h>
#include <Helpers/StringHelper.h>
#include <Helpers/JsonHelper.hpp>

#include <SDL2/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <set>

#include "../../Entities/Npc/NpcBase.h"
#include "../../Entities/Npc/NpcTuning.h"
#include "../../Entities/Npc/Combat/CombatCoordinator.h"
#include "../../Entities/Player/Player.hpp"

namespace AiTest
{
	namespace
	{
		// Thrown out of a scenario when it runs past its simulated time limit or asks to stop (Abort has recorded its own failure).
		struct StopScenario
		{
			std::string reason;
			bool recorded = false;
		};

		std::string Format(const char* format, va_list args)
		{
			char buffer[1024];
			vsnprintf(buffer, sizeof(buffer), format, args);
			return buffer;
		}

		double g_timeLimit = 180.0;

		// "No knowledge without perception" (NPC_AI_DESIGN.md 4.1 rule 2): how many leaks a scenario reports.
		constexpr int KnowledgeReports = 3;

		// How many breaks of a body invariant a scenario reports, and how far a running body may face from its velocity (degrees).
		constexpr int BodyReports = 4;
		constexpr float RunFacingLimit = 30.0f;

		// A turn takes time (a start from a standstill, a turn about): a run that faces away for longer than this is running sideways or backwards.
		constexpr double RunFacingGrace = 0.6;

		// How far a body may face from the way it goes while it walks with the gun down (degrees), and how long the turn to it may take (s).
		constexpr float WalkFacingLimit = 50.0f;
		constexpr double WalkFacingGrace = 0.8;

		// The head looks ahead while the body walks: a glance back is a glance (a second or so), not how a body travels.
		constexpr float HeadAheadLimit = 70.0f;
		constexpr double HeadAheadGrace = 2.0;

		// A turn takes time: the mesh yaw may not change faster than this many times the profile's fastest body turn rate.
		constexpr float TurnRateSlack = 1.5f;

		// A bullet leaves along the head: the gaze is within this many degrees of the aim point when one leaves.
		constexpr float ShotGazeLimit = 15.0f;

		// The signed angle in degrees from `from` to `to`, in -180..180.
		float AngleDifference(float from, float to)
		{
			float difference = std::fmod(to - from, 360.0f);
			if (difference > 180.0f) difference -= 360.0f;
			if (difference < -180.0f) difference += 360.0f;
			return difference;
		}

		// Degrees between two flat directions, 0 to 180.
		float FlatAngle(const glm::vec3& first, const glm::vec3& second)
		{
			return std::abs(AngleDifference(glm::degrees(std::atan2(first.x, first.z)), glm::degrees(std::atan2(second.x, second.z))));
		}
	}

	const char* PostureName(Posture posture)
	{
		switch (posture)
		{
		case Posture::Still: return "still";
		case Posture::Walk: return "walk";
		case Posture::Run: return "run";
		case Posture::CrouchWalk: return "crouch_walk";
		case Posture::CrouchStill: return "crouch_still";
		}
		return "?";
	}

	// ── Ctx ──────────────────────────────────────────────────────────────────────────────────────────────────────

	void Ctx::Reset(const char* name, int newSeed, bool watch)
	{
		scenarioName = name;
		seed = newSeed;
		now = 0.0;
		lastPerceived = -1.0;
		lastPerceivedGame = -1.0;
		watchKnowledge = watch;
		npcLeaks = 0;
		bodyFailures = 0;
		reportedShotFacing.clear();
		reportedShotGaze.clear();
		runningOffSince.clear();
		walkOff.clear();
		headOffSince.clear();
		lastYaw.clear();
		lastPlace.clear();
		snapTurnReported.clear();
		failures = 0;
		log.clear();
		metrics.clear();
		probe.Begin(name);
	}

	void Ctx::Step()
	{
		if (now >= g_timeLimit)
			throw StopScenario{ "simulated time limit reached (" + std::to_string(static_cast<int>(g_timeLimit)) + " s)" };

		EngineMain* engine = EngineMain::MainInstance;

		const float dt = Shots::StepLength();
		puppet.Update(dt);

		Time::DeltaTimeF = dt;
		Time::DeltaTime = static_cast<double>(dt);
		Time::DeltaTimeFNoTimeScale = dt;
		Time::DeltaTimeNoTimeScale = static_cast<double>(dt);
		Time::GameTime += dt;
		Time::GameTimeNoPause += dt;

		// SimulatingGameTicks stays off: the player (and so its observation target) does not update while it is on.
		engine->RunGameStep();

		// Debug tool (-ai_shots): a picture of the running scenario. The camera is aimed here, after the game step (the player points
		// it during the step) and before the finish frame builds the view from it. See AiTestShots.h.
		const bool shot = Shots::AimCamera(*this);

		engine->RunFinishFrame();

		if (shot)
			Shots::Take(*this);

		// The perception system updates a quarter of its observers per frame, chosen by the frame counter.
		++engine->frame;

		now += dt;

		probe.Sample(now, puppet, world);
		if (probe.PuppetPerceived())
		{
			lastPerceived = now;
			lastPerceivedGame = Time::GameTime;
		}

		ReportPuppetProblem();
		if (watchKnowledge)
			CheckNpcKnowledge();

		CheckNpcBodies();
	}

	// What every body must do in every scenario, read from the NPCs themselves (NPC_AI_DESIGN.md 9.2, 25.19):
	//  - an NPC travelling at a run faces within RunFacingLimit degrees of its velocity (the legs run forward, never backwards or sideways);
	//  - an NPC walking with the gun down faces the way it goes, and its head looks ahead of it (a glance back is a glance, not a habit);
	//  - no body turns faster than its profile's turn rate allows (no snap turns);
	//  - no bullet leaves while the body faces more than the profile's `fireFacingAngle` away from the aim point, nor while the head
	//    looks more than ShotGazeLimit degrees away from it (one shoots where one looks);
	//  - while the gun is up (Aimed) the head is on the place the fight aims at: no glance, no look elsewhere;
	//  - an NPC of a kind that panics (civilians, servants) never asks for a crouch.
	void Ctx::CheckNpcBodies()
	{
		for (const NpcBase* npc : world.Npcs())
		{
			if (npc->CanAct() == false) continue;

			const NpcBody& body = npc->GetBody();
			const NpcProfile& profile = npc->GetProfile();

			// 1. Running
			const glm::vec3 velocity = npc->GetControllerVelocity();
			const glm::vec3 flat(velocity.x, 0.0f, velocity.z);
			const float speed = glm::length(flat);

			// A body committed to a blow, or lying in a ragdoll, is asked nothing of its facing: every check below leaves it alone.
			const bool posed = body.Committed() == false && npc->mesh != nullptr && npc->mesh->InRagdoll == false;

			// Degrees between the way the body faces and the way it goes (checks 1 and 5).
			float travelOff = 0.0f;
			if (posed)
				travelOff = FlatAngle(MathHelper::GetForwardVector(npc->mesh->Rotation), flat);

			bool facesAway = false;

			if (posed && body.Travelling() && speed > profile.body.runPace + 0.5f)
			{
				facesAway = travelOff > RunFacingLimit;

				if (facesAway)
				{
					const auto since = runningOffSince.emplace(npc->Id, now).first;

					if (now - since->second > RunFacingGrace)
					{
						since->second = now + 1.0e6; // said once per run
						++bodyFailures;
						if (bodyFailures <= BodyReports)
							Check(false, "%s runs at %.1f m/s facing %.0f degrees off its way for over %.1f s (skill %s)", npc->Name.c_str(), speed, travelOff, RunFacingGrace, npc->CurrentSkillId());
					}
				}
			}

			if (facesAway == false)
				runningOffSince.erase(npc->Id);

			// 5. Walking faces the way it goes: unless the body is squared up to something (FacingHeld: the gun up, a blow, a civilian
			// stepping back from a gunman it watches), it goes where it walks. A run is check 1's.
			const bool walking = posed && body.Travelling() && speed > 1.2f && speed <= profile.body.runPace + 0.5f && body.FacingHeld() == false;

			if (walking && travelOff > WalkFacingLimit)
			{
				WalkOff& off = walkOff[npc->Id];

				// A body that has just set off is still turning to its way, and a body cannot face the other way at once: a step in which the error
				// falls is a turn, and the wait starts over. What counts is a body that stays off its way while it goes.
				const bool turning = travelOff < off.error - 1.0f;
				off.error = travelOff;

				if (turning)
					off.since = 0.0;
				else if (off.since == 0.0)
					off.since = now;

				if (off.since > 0.0 && now - off.since > WalkFacingGrace)
				{
					off.since = now + 1.0e6; // said once per walk
					++bodyFailures;
					if (bodyFailures <= BodyReports)
						Check(false, "%s walks at %.1f m/s facing %.0f degrees off its way for over %.1f s (skill %s)", npc->Name.c_str(), speed, travelOff, WalkFacingGrace, npc->CurrentSkillId());
				}
			}

			if (walking == false)
				walkOff.erase(npc->Id);

			// 6. The head looks ahead while the body walks: a glance back is 0.7-1.5 s of looking behind, not the way a body travels.
			if (posed && body.Travelling() && speed > 1.2f && body.Weapon() != NpcWeaponState::Aimed)
			{
				const float headOff = FlatAngle(body.GazeDirection(), flat);

				if (headOff > HeadAheadLimit)
				{
					const auto since = headOffSince.emplace(npc->Id, now).first;

					if (now - since->second > HeadAheadGrace)
					{
						since->second = now + 1.0e6; // said once per look away
						++bodyFailures;
						if (bodyFailures <= BodyReports)
							Check(false, "%s walks at %.1f m/s with its head %.0f degrees off the way for over %.1f s (skill %s)", npc->Name.c_str(), speed, headOff, HeadAheadGrace, npc->CurrentSkillId());
					}
				}
				else
					headOffSince.erase(npc->Id);
			}
			else
				headOffSince.erase(npc->Id);

			// 7. No snap turns: the mesh yaw moves at the body's turn rate, never faster than TurnRateSlack times the fastest of the profile's three
			// rates. The reference yaw is kept every step, so a body that was committed or in a ragdoll last step is not blamed for the turn it makes
			// when it comes back to one.
			if (npc->mesh != nullptr)
			{
				const glm::vec3 facing = MathHelper::GetForwardVector(npc->mesh->Rotation);
				const float yaw = glm::degrees(std::atan2(facing.x, facing.z));

				const auto last = lastYaw.emplace(npc->Id, yaw).first; // the first step an NPC is seen is its own reference
				const auto place = lastPlace.emplace(npc->Id, npc->Position).first;

				const float turned = std::abs(AngleDifference(last->second, yaw));
				// A body the level put back where it was (a load) did not turn: its place jumped further than any body moves in a step.
				const bool putBack = glm::distance(place->second, npc->Position) > 1.0f;
				// A body on its feet again is turned at once the way it fell (NpcBase::StartReturnFromRagdoll): that is the ragdoll, not a turn.
				const bool onItsFeet = npc->ReturningFromRagdoll() == false;

				last->second = yaw;
				place->second = npc->Position;

				const float limit = TurnRateSlack * std::max({ profile.body.turnRateStand, profile.body.turnRateWalk, profile.body.turnRateRun }) * StepSeconds;

				if (posed && putBack == false && onItsFeet && turned > limit && snapTurnReported.insert(npc->Id).second)
				{
					++bodyFailures;
					if (bodyFailures <= BodyReports)
						Check(false, "%s turned %.0f degrees in one step (%.0f degrees a second, at most %.0f) (skill %s)", npc->Name.c_str(), turned, turned / StepSeconds, limit / StepSeconds, npc->CurrentSkillId());
				}
			}

			// 2. Shots
			if (const NpcFightStats* stats = npc->GetFightStats())
			{
				const float limit = profile.fight.fireFacingAngle + 1.0f;
				float& reported = reportedShotFacing[npc->Id];

				if (stats->worstShotFacing > limit && stats->worstShotFacing > reported + 1.0f)
				{
					reported = stats->worstShotFacing;
					++bodyFailures;
					if (bodyFailures <= BodyReports)
						Check(false, "%s fired with its body %.0f degrees off the aim point (at most %.0f)", npc->Name.c_str(), stats->worstShotFacing, profile.fight.fireFacingAngle);
				}

				// The head goes with the bullet: a shot leaves along the look, never across it.
				float& reportedGaze = reportedShotGaze[npc->Id];

				if (stats->worstShotGaze > ShotGazeLimit && stats->worstShotGaze > reportedGaze + 1.0f)
				{
					reportedGaze = stats->worstShotGaze;
					++bodyFailures;
					if (bodyFailures <= BodyReports)
						Check(false, "%s fired with its head %.0f degrees off the aim point (at most %.0f)", npc->Name.c_str(), stats->worstShotGaze, ShotGazeLimit);
				}
			}

			// 4. The kinds that panic never crouch (14.1, 25.22): not while fleeing, not at rest, not frozen at a shot
			if (profile.panics && npc->CrouchRequested())
			{
				++bodyFailures;
				if (bodyFailures <= BodyReports)
					Check(false, "%s, a kind that panics, crouches (skill %s: %s)", npc->Name.c_str(), npc->CurrentSkillId(), npc->CurrentSkillDescription(Time::GameTime).c_str());
			}

			// 3. The gun is up: the head is on the aim point
			if (body.Weapon() == NpcWeaponState::Aimed && std::string(npc->CurrentSkillId()) == "fight")
			{
				NpcOrder order;
				std::string subject;
				glm::vec3 gaze;

				if (CombatCoordinator::FindOrder(npc->Id, SituationKind::Combat, order, subject))
				{
					const NpcRecord* record = npc->GetMind().memory.Find(subject, NpcRecordKind::Person);

					if (record != nullptr && (body.GazeTargetPoint(gaze) == false || glm::distance(gaze, record->position) > 0.5f))
					{
						++bodyFailures;
						if (bodyFailures <= BodyReports)
							Check(false, "%s has the gun up and looks %.1f m from where it aims", npc->Name.c_str(), body.GazeTargetPoint(gaze) ? glm::distance(gaze, record->position) : -1.0f);
					}
				}
			}
		}
	}

	// Read from the memories themselves: nobody may hold a record about the puppet that is newer than the last time anybody
	// perceived it (a little slack: the senses run every fourth frame). The one exception is the know window (NPC_AI_DESIGN.md 4.1, 17.7): an
	// NPC that saw the player keeps his true place for `knowWindow` seconds after it lost sight, so a record is allowed that much more.
	void Ctx::CheckNpcKnowledge()
	{
		const double slack = 0.3 + NpcSituationTuning::Get().combat.knowWindow;
		const std::string playerId = puppet.Id();

		std::set<std::string> npcIds;
		for (const NpcBase* npc : world.Npcs())
			npcIds.insert(npc->Id);

		// Nobody holds a record about a person (the puppet, or another NPC) that is newer than the last time anything sensed that person.
		for (const NpcBase* npc : world.Npcs())
		{
			if (npc->CanAct() == false) continue;

			for (const NpcRecord& record : npc->GetMind().memory.Records())
			{
				if (record.kind != NpcRecordKind::Person) continue;
				if (record.source == NpcRecordSource::Felt) continue; // damage is felt, not seen: it names the attacker without a sighting

				const bool isPuppet = record.subject == playerId;
				if (isPuppet == false && npcIds.count(record.subject) == 0) continue;

				const double perceivedAt = isPuppet ? lastPerceivedGame : probe.PerceivedAt(record.subject);

				if (record.time > perceivedAt + slack)
				{
					++npcLeaks;
					if (npcLeaks <= KnowledgeReports)
						Check(false, "knowledge without perception: %s holds a record about %s from %.1f s ago, but nothing perceived it since %.1f s ago",
							npc->Name.c_str(), isPuppet ? "the puppet" : record.subject.c_str(), Time::GameTime - record.time, perceivedAt < 0.0 ? -1.0 : Time::GameTime - perceivedAt);
				}
			}
		}
	}

	void Ctx::ReportPuppetProblem()
	{
		const std::string problem = puppet.TakeProblem();
		if (problem.empty() == false)
			Check(false, "puppet: %s", problem.c_str());
	}

	bool Ctx::Travel(const glm::vec3& position, Posture posture, float timeout)
	{
		puppet.MoveTo(position, posture);
		ReportPuppetProblem(); // no path: said now, not at the next step

		const bool done = WaitUntil([&] { return puppet.Moving() == false; }, timeout);

		if (puppet.Arrived()) return true;

		// A move that ended without arriving was reported by the step; one still going just took too long.
		if (done == false)
			Check(false, "the puppet did not reach %.1f %.1f %.1f within %.0f s", position.x, position.y, position.z, timeout);
		return false;
	}

	// Two game frames with nothing scripted: what a scenario spawned and never stepped (an abort right after the setup) is added
	// to the level and visible to the renderer before the next level replaces it.
	void Ctx::Settle()
	{
		EngineMain* engine = EngineMain::MainInstance;

		for (int i = 0; i < 2; ++i)
		{
			engine->RunGameStep();
			engine->RunFinishFrame();
			++engine->frame;
		}
	}

	void Ctx::Wait(float seconds)
	{
		const double until = now + seconds;
		while (now < until)
			Step();
	}

	bool Ctx::WaitUntil(const std::function<bool()>& condition, float timeout)
	{
		const double until = now + timeout;
		while (true)
		{
			if (condition()) return true;
			if (now >= until) return false;
			Step();
		}
	}

	bool Ctx::HoldsFor(const std::function<bool()>& condition, float duration)
	{
		const double until = now + duration;
		while (now < until)
		{
			if (condition() == false) return false;
			Step();
		}
		return true;
	}

	void Ctx::Check(bool ok, const char* format, ...)
	{
		va_list args;
		va_start(args, format);
		const std::string text = Format(format, args);
		va_end(args);

		char prefix[64];
		snprintf(prefix, sizeof(prefix), "  [%7.2f s] ", now);

		if (ok)
		{
			log += std::string(prefix) + "ok    " + text + "\n";
		}
		else
		{
			++failures;
			log += std::string(prefix) + "FAIL  " + text + "\n";
		}
	}

	void Ctx::Info(const char* format, ...)
	{
		va_list args;
		va_start(args, format);
		const std::string text = Format(format, args);
		va_end(args);

		char prefix[64];
		snprintf(prefix, sizeof(prefix), "  [%7.2f s] ", now);
		log += std::string(prefix) + "      " + text + "\n";
	}

	void Ctx::Metric(const std::string& name, double value)
	{
		metrics.emplace_back(name, value);
	}

	void Ctx::Abort(const char* format, ...)
	{
		va_list args;
		va_start(args, format);
		const std::string text = Format(format, args);
		va_end(args);

		++failures;
		log += "  ABORT " + text + "\n";
		throw StopScenario{ text, true };
	}

	// ── Runner ───────────────────────────────────────────────────────────────────────────────────────────────────

	namespace
	{
		struct Result
		{
			std::string name;
			std::string tier;
			int run = 1;
			enum class Outcome { Passed, Failed } outcome = Outcome::Passed;
			std::string note;
			std::string log;
			double simulated = 0.0;
			double wallSeconds = 0.0;
			std::vector<std::pair<std::string, double>> metrics;
		};

		struct QueueItem
		{
			Scenario scenario;
			int run = 1;
		};

		enum class Phase
		{
			Start,
			Loading,
			Finished
		};

		std::vector<Scenario>& Registry()
		{
			static std::vector<Scenario> scenarios;
			return scenarios;
		}

		bool g_active = false;
		Phase g_phase = Phase::Start;
		std::vector<QueueItem> g_queue;
		size_t g_index = 0;
		std::vector<Result> g_results;
		Ctx g_ctx;

		uint16_t g_levelChangeBefore = 0;
		int g_readyFrames = 0;
		int g_loadFrames = 0;
		std::chrono::steady_clock::time_point g_loadStarted;

		const char* OutcomeName(Result::Outcome outcome)
		{
			return outcome == Result::Outcome::Passed ? "passed" : "failed";
		}

		bool Matches(const Scenario& scenario, const std::vector<std::string>& filters)
		{
			if (filters.empty()) return true;

			// A filter is a name or tier; several can be given, separated by commas.
			for (const std::string& argument : filters)
			{
				size_t start = 0;
				while (start <= argument.size())
				{
					size_t end = argument.find(',', start);
					if (end == std::string::npos) end = argument.size();
					const std::string filter = argument.substr(start, end - start);
					if (filter == "all" || filter == scenario.name || filter == scenario.tier)
						return true;
					start = end + 1;
				}
			}
			return false;
		}

		void WriteReports()
		{
			int passed = 0, failed = 0;
			for (const Result& result : g_results)
			{
				if (result.outcome == Result::Outcome::Passed) ++passed;
				else ++failed;
			}

			std::string summary;
			summary += "AI tests: " + std::to_string(passed) + " passed, " + std::to_string(failed) + " failed\n\n";

			json out;
			out["passed"] = passed;
			out["failed"] = failed;
			out["scenarios"] = json::array();

			for (const Result& result : g_results)
			{
				char head[256];
				snprintf(head, sizeof(head), "%-8s %-34s run %d  %6.1f s simulated, %5.1f s real",
					OutcomeName(result.outcome), result.name.c_str(), result.run, result.simulated, result.wallSeconds);
				summary += std::string(head) + "\n";

				if (result.note.empty() == false)
					summary += "    " + result.note + "\n";
				if (result.log.empty() == false)
					summary += result.log;
				for (const auto& metric : result.metrics)
				{
					char line[160];
					snprintf(line, sizeof(line), "    metric %-40s %.3f\n", metric.first.c_str(), metric.second);
					summary += line;
				}
				summary += "\n";

				json entry;
				entry["name"] = result.name;
				entry["tier"] = result.tier;
				entry["run"] = result.run;
				entry["outcome"] = OutcomeName(result.outcome);
				entry["note"] = result.note;
				entry["simulatedSeconds"] = result.simulated;
				json metrics = json::object();
				for (const auto& metric : result.metrics)
					metrics[metric.first] = metric.second;
				entry["metrics"] = metrics;
				out["scenarios"].push_back(entry);
			}

			FileSystemEngine::WriteFile("SaveData/ai_tests/summary.log", summary);
			FileSystemEngine::WriteFile("SaveData/ai_tests/result.json", out.dump(2));

			Logger::Log("AI tests: %d passed, %d failed (SaveData/ai_tests/summary.log)", passed, failed);
		}

		void Finish()
		{
			g_phase = Phase::Finished;
			WriteReports();

			SDL_Event quit;
			quit.type = SDL_QUIT;
			SDL_PushEvent(&quit);
		}

		// The map's level scripts (placed logic_graph entities and the automatic level graph) do not run in a test: a scenario sets up its own world,
		// and a script left in the test map (a trigger that teleports whoever enters it) would move its NPCs. Destroying one releases its event
		// subscriptions.
		void StopLevelScripts()
		{
			if (Level::Current == nullptr) return;

			std::vector<LogicGraph*> graphs;
			for (LevelObject* object : Level::Current->LevelObjects)
			{
				if (LogicGraph* graph = dynamic_cast<LogicGraph*>(object))
					graphs.push_back(graph);
			}
			for (LogicGraph* graph : graphs)
				graph->Destroy();

			if (graphs.empty() == false)
				Logger::Log("ai_test: stopped %d level script(s)", static_cast<int>(graphs.size()));
		}

		void RunCurrent()
		{
			const QueueItem& item = g_queue[g_index];

			StopLevelScripts();

			Result result;
			result.name = item.scenario.name;
			result.tier = item.scenario.tier;
			result.run = item.run;

			g_ctx.Reset(item.scenario.name, item.run, item.scenario.watchKnowledge);

			if (g_ctx.puppet.Bind() == false)
			{
				result.outcome = Result::Outcome::Failed;
				result.note = "no player in the level (the map needs an info_player_start)";
				g_results.push_back(result);
				return;
			}

			if (item.scenario.watchHostile)
				g_ctx.world.SpawnZone("", g_ctx.puppet.Position() - glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(500.0f, 80.0f, 500.0f), "hostile", "", "", "watch");

			g_timeLimit = item.scenario.timeLimit;
			const auto started = std::chrono::steady_clock::now();

			try
			{
				item.scenario.run(g_ctx);
			}
			catch (const StopScenario& stop)
			{
				if (stop.recorded == false)
					g_ctx.Check(false, "stopped: %s", stop.reason.c_str());
			}
			catch (const std::exception& exception)
			{
				g_ctx.Check(false, "exception: %s", exception.what());
			}

			g_ctx.puppet.Hold(Posture::Still);
			g_ctx.Settle();

			result.wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			result.simulated = g_ctx.Now();
			result.outcome = g_ctx.Failed() ? Result::Outcome::Failed : Result::Outcome::Passed;
			result.log = g_ctx.Log();
			result.metrics = g_ctx.Metrics();
			g_results.push_back(result);

			// Written at once: a crash right after a scenario still leaves what it said.
			FileSystemEngine::WriteFile("SaveData/ai_tests/last_scenario.log", std::string(item.scenario.name) + ": " + OutcomeName(result.outcome) + "\n" + result.log);

			const std::string runSuffix = item.run > 1 ? std::string("_run") + std::to_string(item.run) : std::string();
				FileSystemEngine::WriteFile(std::string("SaveData/ai_tests/trace_") + item.scenario.name + runSuffix + ".csv", g_ctx.probe.Csv());

			Logger::Log("ai_test %s: %s", item.scenario.name, OutcomeName(result.outcome));
		}

		// One main-loop frame. Returns true when it stepped the game itself (the loop then skips its own update).
		bool Frame()
		{
			if (g_phase == Phase::Finished) return true;

			if (g_phase == Phase::Start)
			{
				if (g_index >= g_queue.size())
				{
					Finish();
					return true;
				}

				const QueueItem& item = g_queue[g_index];

				Logger::Log("ai_test %s: loading %s", item.scenario.name, item.scenario.map);
				g_levelChangeBefore = Level::CurrentLevelChangeId;
				g_readyFrames = 0;
				g_loadFrames = 0;
				g_loadStarted = std::chrono::steady_clock::now();
				Level::LoadLevelFromFile(item.scenario.map);
				g_phase = Phase::Loading;
				return false;
			}

			// Loading: the normal frames run until the new level is in, its assets are loaded and the player exists.
			++g_loadFrames;

			const bool loaded = Level::Current != nullptr
				&& Level::CurrentLevelChangeId != g_levelChangeBefore
				&& Level::HasPendingLevelLoad() == false
				&& AssetRegistry::HasPendingWork() == false
				&& EngineMain::MainInstance->LoadingFrames == 0
				&& Player::Instance != nullptr;

			g_readyFrames = loaded ? g_readyFrames + 1 : 0;

			if (g_readyFrames >= 10)
			{
				RunCurrent();
				++g_index;
				g_phase = Phase::Start;
				return true;
			}

			const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_loadStarted).count();
			if (waited > 120.0)
			{
				Result result;
				result.name = g_queue[g_index].scenario.name;
				result.tier = g_queue[g_index].scenario.tier;
				result.run = g_queue[g_index].run;
				result.outcome = Result::Outcome::Failed;
				result.note = "the level did not finish loading in 120 s";
				g_results.push_back(result);
				++g_index;
				g_phase = Phase::Start;
			}

			return false;
		}
	}

	void Register(const Scenario& scenario)
	{
		Registry().push_back(scenario);
	}

	bool IsActive()
	{
		return g_active;
	}

	void InitFromArguments()
	{
		EngineMain* engine = EngineMain::MainInstance;
		if (engine == nullptr || g_active) return;

		const auto argument = engine->Arguments.find("ai_test");
		const auto look = engine->Arguments.find("reaction_look");
		if (argument == engine->Arguments.end() && look == engine->Arguments.end()) return;

		g_active = true;

		// The film cases are not tests of their own: they exist only when -reaction_look asks for them.
		const bool filming = argument == engine->Arguments.end();
		if (filming)
			RegisterReactionLook();
		else
			RegisterAllScenarios();

		int runs = 1;
		const auto runsArgument = engine->Arguments.find("ai_runs");
		if (runsArgument != engine->Arguments.end() && runsArgument->second.empty() == false)
			runs = std::max(1, std::atoi(runsArgument->second[0].c_str()));

		for (const Scenario& scenario : Registry())
		{
			if (filming)
			{
				// A case is named without the "look_" its scenario has.
				std::vector<std::string> names;
				for (const std::string& value : look->second)
				{
					size_t start = 0;
					while (start <= value.size())
					{
						const size_t end = std::min(value.find(',', start), value.size());
						const std::string name = value.substr(start, end - start);
						names.push_back(name == "all" ? name : "look_" + name);
						start = end + 1;
					}
				}
				if (Matches(scenario, names) == false) continue;
			}
			else if (Matches(scenario, argument->second) == false) continue;

			for (int run = 1; run <= runs; ++run)
				g_queue.push_back({ scenario, run });
		}

		Logger::Log("ai_test: %d scenario runs queued", static_cast<int>(g_queue.size()));

		if (filming == false)
		{
			engine->FrameHook = []() { return Frame(); };
			return;
		}

		// A film has one picture size whatever the window was.
		engine->FrameHook = [sized = false]() mutable
		{
			if (sized == false)
			{
				sized = true;
				SDL_SetWindowFullscreen(EngineMain::MainInstance->Window, 0);
				SDL_SetWindowSize(EngineMain::MainInstance->Window, 1280, 720);
			}
			Shots::PaceRender();   // the loading frames are rendered too
			return Frame();
		};
	}
}

#endif
