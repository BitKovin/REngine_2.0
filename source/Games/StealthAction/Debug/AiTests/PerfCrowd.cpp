#include "PerfCrowd.h"

#ifndef DISTRIBUTION

#include <EngineMain.h>
#include <Level.hpp>
#include <AssetRegistry.h>
#include <Logger.hpp>
#include <Time.hpp>
#include <Navigation/NavGrid.h>
#include <FileSystem/FileSystem.h>

#include <SDL2/SDL.h>

#include "../../Entities/Npc/Npc.h"
#include "../../Entities/Npc/NpcPerf.h"
#include "../../Entities/Player/Player.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unordered_set>

namespace AiTest
{
	namespace
	{
		constexpr int LayerCount = static_cast<int>(NpcPerf::Layer::Count);

		// Characters stand with their centre this far above the floor.
		constexpr float CentreHeight = 1.4f;

		uint64_t SpotKey(int x, int z)
		{
			return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z);
		}

		const char* PhaseName(PerfCrowd::Phase phase)
		{
			switch (phase)
			{
			case PerfCrowd::Phase::Calm: return "calm";
			case PerfCrowd::Phase::Hostile: return "hostile";
			case PerfCrowd::Phase::Search: return "search";
			default: return "done";
			}
		}
	}

	CrowdTuning CrowdTuning::Load()
	{
		CrowdTuning tuning;

		const std::string text = FileSystemEngine::ReadFile("GameData/ai/perf_crowd.json");
		if (text.empty() == false)
		{
			const json parsed = json::parse(text, nullptr, false);
			if (parsed.is_discarded() == false)
				tuning = parsed.get<CrowdTuning>();
			else
				Logger::Error("GameData/ai/perf_crowd.json is not valid JSON");
		}
		return tuning;
	}

	// ── The crowd ────────────────────────────────────────────────────────────────────────────────────────────────

	bool PerfCrowd::Spawn(Puppet& puppet, const CrowdTuning& newTuning, std::string& problem)
	{
		tuning = newTuning;
		world.RemoveNpcs();

		// The player stands in the middle of the crowd, unarmed: nobody has a reason to mind him until the script says so.
		puppet.SetLoadout(Loadout::Unarmed);
		puppet.Hold(Posture::Still);

		std::vector<int> cells;
		NavGrid::CellsInRadius(puppet.Position(), tuning.maxRadius, cells, 0.0f);

		tourRandom.seed(20261203u);
		std::mt19937 random(20261203u);

		// The crowd is a blob round the player, the nearest ground first, so the guards at its heart can all see a gunman in it.
		const glm::vec3 centre = puppet.Position();
		std::sort(cells.begin(), cells.end(), [&](int a, int b)
			{
				return glm::distance(NavGrid::GetCell(a).floor, centre) < glm::distance(NavGrid::GetCell(b).floor, centre);
			});

		// No two NPCs closer than the spacing: a grid of spacing-sized squares, one NPC to a square.
		std::unordered_set<uint64_t> taken;
		std::vector<int> spots;
		for (const int cell : cells)
		{
			const glm::vec3& floor = NavGrid::GetCell(cell).floor;
			const uint64_t key = SpotKey(static_cast<int>(std::floor(floor.x / tuning.spacing)), static_cast<int>(std::floor(floor.z / tuning.spacing)));
			if (taken.insert(key).second == false) continue;

			spots.push_back(cell);
			if (static_cast<int>(spots.size()) >= tuning.count) break;
		}

		if (static_cast<int>(spots.size()) < tuning.count)
		{
			char text[160];
			snprintf(text, sizeof(text), "the map has room for %d NPCs %.1f m apart within %.0f m of the player, not %d", static_cast<int>(spots.size()),
				tuning.spacing, tuning.maxRadius, tuning.count);
			problem = text;
			return false;
		}

		// The map has no zones of its own: the whole crowd stands in a public one (outside a zone the guards take a stranger for an intruder).
		glm::vec3 low(1.0e9f), high(-1.0e9f);
		for (const int cell : spots)
		{
			low = glm::min(low, NavGrid::GetCell(cell).floor);
			high = glm::max(high, NavGrid::GetCell(cell).floor);
		}
		const glm::vec3 margin(8.0f, 0.0f, 8.0f);
		const glm::vec3 zoneCentre((low.x + high.x) * 0.5f, low.y, (low.z + high.z) * 0.5f);
		const glm::vec3 size(high.x - low.x + margin.x * 2.0f, high.y - low.y + 8.0f, high.z - low.z + margin.z * 2.0f);
		if (world.SpawnZone("perf_zone", zoneCentre, size, "public") == nullptr)
		{
			problem = "could not spawn the public zone";
			return false;
		}

		float mixTotal = 0.0f;
		for (const auto& entry : tuning.guardMix)
			mixTotal += entry.second;

		std::uniform_real_distribution<float> unit(0.0f, 1.0f);

		const int civilians = static_cast<int>(std::round(static_cast<float>(tuning.count) * tuning.civilianShare));
		const int guards = tuning.count - civilians;
		std::vector<std::string> profiles;
		for (int i = 0; i < tuning.count; ++i)
		{
			if (i >= guards)
			{
				profiles.push_back("civilian");
				continue;
			}

			// The guards are the mix of roles in proportion: the next one whose share of the guards so far is the furthest short.
			std::string best;
			float bestShort = -1.0e9f;
			for (const auto& entry : tuning.guardMix)
			{
				const int have = static_cast<int>(std::count(profiles.begin(), profiles.end(), entry.first));
				const float shortBy = static_cast<float>(i + 1) * entry.second / mixTotal - static_cast<float>(have);
				if (shortBy > bestShort)
				{
					bestShort = shortBy;
					best = entry.first;
				}
			}
			profiles.push_back(best);
		}

		// The guards stand nearest the player, the civilians round them; the roles are mixed among the guards.
		std::shuffle(profiles.begin(), profiles.begin() + guards, random);

		for (int i = 0; i < tuning.count; ++i)
		{
			const NavGrid::Cell& start = NavGrid::GetCell(spots[static_cast<size_t>(i)]);

			// The route: a walk along the grid from where it stands, so the end can be reached.
			int cell = spots[static_cast<size_t>(i)];
			int previous = -1;
			for (int step = 0; step < tuning.routeSteps; ++step)
			{
				std::vector<int> options;
				for (int link = 0; link < NavGrid::LinkCount; ++link)
				{
					const int next = NavGrid::GetCell(cell).link[link];
					if (next >= 0 && next != previous)
						options.push_back(next);
				}
				if (options.empty()) break;

				previous = cell;
				cell = options[static_cast<size_t>(random() % options.size())];
			}

			const std::string from = "perf_from_" + std::to_string(i);
			const std::string to = "perf_to_" + std::to_string(i);
			const bool guard = profiles[static_cast<size_t>(i)] != "civilian";
			const bool post = guard && (random() % 2 == 0);

			// A post is where it stands; the rest walk between their two points and wait at each.
			const float waitFrom = tuning.waitMin + unit(random) * (tuning.waitMax - tuning.waitMin);
			const float waitTo = tuning.waitMin + unit(random) * (tuning.waitMax - tuning.waitMin);

			std::map<std::string, std::string> keys;
			keys["waitTime"] = std::to_string(post ? 0.0f : waitFrom);
			if (post == false)
				keys["target"] = to;
			if (world.SpawnEntity("nav_point", from, start.floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, keys) == nullptr)
			{
				problem = "could not spawn a task point";
				return false;
			}

			if (post == false)
			{
				keys.clear();
				keys["waitTime"] = std::to_string(waitTo);
				keys["target"] = from;
				world.SpawnEntity("nav_point", to, NavGrid::GetCell(cell).floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, keys);
			}

			std::map<std::string, std::string> npcKeys;
			npcKeys["profile"] = profiles[static_cast<size_t>(i)];
			npcKeys["target"] = from;
			if (world.SpawnNpc("npc", "perf_npc_" + std::to_string(i), start.floor + glm::vec3(0.0f, CentreHeight, 0.0f), unit(random) * 360.0f, npcKeys) == nullptr)
			{
				problem = "could not spawn an NPC of the profile " + profiles[static_cast<size_t>(i)];
				return false;
			}
		}

		npcCount = static_cast<size_t>(tuning.count);
		phase = Phase::Calm;
		settleLeft = tuning.settleSeconds;
		return true;
	}

	void PerfCrowd::BeginPhase(Phase next, Puppet& puppet)
	{
		phase = next;
		current = CrowdPhaseReport();
		current.name = PhaseName(next);
		frameTimes.clear();
		samples = 0;
		sampleTimer = 0.0f;
		shotTimer = 0.0f;

		switch (next)
		{
		case Phase::Calm:
			phaseLeft = tuning.calmSeconds;
			break;

		case Phase::Hostile:
			// A gunman who runs through them, firing.
			phaseLeft = tuning.hostileSeconds;
			puppet.SetLoadout(Loadout::Gun);
			break;

		case Phase::Search:
			// He is gone: nobody sees him and nothing he does is heard (parked far off, as the tests do it).
			phaseLeft = tuning.searchSeconds;
			puppet.Park(puppet.Position() + glm::vec3(300.0f, 100.0f, 300.0f));
			break;

		default:
			break;
		}

		for (int i = 0; i < LayerCount; ++i)
			NpcPerf::Take(static_cast<NpcPerf::Layer>(i));
		NpcPerf::enabled = true;

		// A profiler waits for this line (stdout is flushed: it is a file or a pipe in those runs).
		Logger::Log("perf_crowd: phase %s begins", current.name.c_str());
		fflush(stdout);
	}

	void PerfCrowd::EndPhase()
	{
		NpcPerf::enabled = false;

		current.frames = static_cast<int>(frameTimes.size());
		if (frameTimes.empty() == false)
		{
			double sum = 0.0;
			for (const double ms : frameTimes)
				sum += ms;
			current.meanMs = sum / static_cast<double>(frameTimes.size());

			std::sort(frameTimes.begin(), frameTimes.end());
			current.worstMs = frameTimes.back();
			current.p99Ms = frameTimes[std::min(frameTimes.size() - 1, static_cast<size_t>(static_cast<double>(frameTimes.size()) * 0.99))];

			for (int i = 0; i < LayerCount; ++i)
				current.layerMs[i] = NpcPerf::Take(static_cast<NpcPerf::Layer>(i)) / static_cast<double>(frameTimes.size());
		}

		for (auto& entry : current.census)
			entry.second /= static_cast<double>(std::max(1, samples));

		reports.push_back(current);
	}

	// What the NPCs are doing, counted.
	void PerfCrowd::Sample()
	{
		++samples;

		for (const Npc* npc : world.Npcs())
		{
			if (npc->IsAlive() == false)
			{
				current.census["dead"] += 1.0;
				continue;
			}

			current.census[NpcAlertName(npc->GetAlert())] += 1.0;
			if (npc->GetMind().Panicking())
				current.census["panicking"] += 1.0;
			if (npc->CanAct())
				current.census[std::string("skill:") + (npc->CurrentSkillId()[0] != '\0' ? npc->CurrentSkillId() : "none")] += 1.0;
		}
	}

	bool PerfCrowd::Frame(Puppet& puppet, double frameMs, float dt)
	{
		if (phase == Phase::Done) return false;

		if (settleLeft > 0.0f)
		{
			settleLeft -= dt;
			if (settleLeft <= 0.0f)
				BeginPhase(Phase::Calm, puppet);
			return true;
		}

		frameTimes.push_back(frameMs);

		if (phase == Phase::Hostile)
		{
			// He runs from one guard to the next through the crowd, firing as he goes: those who see him fight, and shout to those who do not.
			if (puppet.Moving() == false)
			{
				std::vector<glm::vec3> guards;
				for (const Npc* npc : world.Npcs())
				{
					if (npc->IsAlive() && npc->GetFractionTag() != "citizen" && glm::distance(npc->Position, puppet.Position()) > 8.0f)
						guards.push_back(npc->Position);
				}
				if (guards.empty() == false)
				{
					const glm::vec3 target = guards[static_cast<size_t>(tourRandom() % guards.size())];
					glm::vec3 floor;
					if (world.SnapToFloor(target, floor))
						puppet.MoveTo(floor, Posture::Run);
				}
			}

			shotTimer += dt;
			if (shotTimer >= tuning.shotInterval)
			{
				shotTimer = 0.0f;
				puppet.Shoot();
			}
		}

		sampleTimer += dt;
		if (sampleTimer >= tuning.sampleInterval)
		{
			sampleTimer = 0.0f;
			Sample();
		}

		phaseLeft -= dt;
		if (phaseLeft > 0.0f) return true;

		EndPhase();

		switch (phase)
		{
		case Phase::Calm: BeginPhase(Phase::Hostile, puppet); break;
		case Phase::Hostile: BeginPhase(Phase::Search, puppet); break;
		default: phase = Phase::Done; break;
		}

		return phase != Phase::Done;
	}

	std::string PerfCrowd::Text() const
	{
		std::string text;
		char line[512];

		snprintf(line, sizeof(line), "perf_crowd: %d NPCs (%.0f%% civilians)\n", Count(), tuning.civilianShare * 100.0f);
		text += line;

		for (const CrowdPhaseReport& report : reports)
		{
			snprintf(line, sizeof(line), "perf_crowd: %-8s %5d frames  mean %6.2f ms (%6.1f fps)  p99 %6.2f ms  worst %6.2f ms\n", report.name.c_str(),
				report.frames, report.meanMs, report.meanMs > 0.0 ? 1000.0 / report.meanMs : 0.0, report.p99Ms, report.worstMs);
			text += line;

			text += "perf_crowd:          layers, thread ms per frame:";
			for (int i = 0; i < LayerCount; ++i)
			{
				snprintf(line, sizeof(line), " %s %.2f", NpcPerf::Name(static_cast<NpcPerf::Layer>(i)), report.layerMs[i]);
				text += line;
			}
			text += "\n";

			text += "perf_crowd:          NPCs (mean of the samples):";
			for (const auto& entry : report.census)
			{
				snprintf(line, sizeof(line), " %s %.0f", entry.first.c_str(), entry.second);
				text += line;
			}
			text += "\n";
		}

		return text;
	}

	// ── The -perf_crowd run ──────────────────────────────────────────────────────────────────────────────────────

	namespace
	{
		enum class Stage { Start, Loading, Running, Finished };

		Stage g_stage = Stage::Start;
		uint16_t g_levelChangeBefore = 0;
		PerfCrowd g_crowd;
		Puppet g_puppet;
		CrowdTuning g_tuning;
		int g_readyFrames = 0;
		std::chrono::steady_clock::time_point g_lastFrame;
		bool g_haveLast = false;

		void Finish()
		{
			g_stage = Stage::Finished;

			const std::string text = g_crowd.Text();
			Logger::Log("%s", text.c_str());
			FileSystemEngine::WriteFile("SaveData/perf_crowd.log", text);

			SDL_Event quit;
			quit.type = SDL_QUIT;
			SDL_PushEvent(&quit);
		}

		// Called once a frame before the game's update; never steps the game itself.
		bool Frame()
		{
			if (g_stage == Stage::Finished) return false;

			// The level is opened the way the test runner does it (the run starts with -no_map), once the game has started.
			if (g_stage == Stage::Start)
			{
				const std::string path = "GameData/maps/" + g_tuning.map;

				Logger::Log("perf_crowd: loading %s", path.c_str());
				g_levelChangeBefore = Level::CurrentLevelChangeId;
				Level::LoadLevelFromFile(path);
				g_stage = Stage::Loading;
				return false;
			}

			if (g_stage == Stage::Loading)
			{
				const bool loaded = Level::Current != nullptr
					&& Level::CurrentLevelChangeId != g_levelChangeBefore
					&& Level::HasPendingLevelLoad() == false
					&& AssetRegistry::HasPendingWork() == false
					&& EngineMain::MainInstance->LoadingFrames == 0
					&& Player::Instance != nullptr
					&& NavGrid::IsReady();

				g_readyFrames = loaded ? g_readyFrames + 1 : 0;
				if (g_readyFrames < 10) return false;

				std::string problem;
				if (g_puppet.Bind() == false || g_crowd.Spawn(g_puppet, g_tuning, problem) == false)
				{
					Logger::Error("perf_crowd: %s", problem.empty() ? "no player in the level" : problem.c_str());
					Finish();
					return false;
				}

				// What was spawned is added to the level by the game's own step: the renderer must not see it before that.
				for (int i = 0; i < 2; ++i)
				{
					EngineMain::MainInstance->RunGameStep();
					EngineMain::MainInstance->RunFinishFrame();
					++EngineMain::MainInstance->frame;
				}

				Logger::Log("perf_crowd: %d NPCs spawned", g_crowd.Count());
				g_stage = Stage::Running;
				g_haveLast = false;
				return false;
			}

			// Spawned NPCs load their assets first: the frames of that are not measured.
			const auto now = std::chrono::steady_clock::now();
			const double frameMs = g_haveLast ? std::chrono::duration<double, std::milli>(now - g_lastFrame).count() : 0.0;
			g_lastFrame = now;
			g_haveLast = true;

			if (AssetRegistry::HasPendingWork())
				return false;

			const float dt = Time::DeltaTimeF;
			g_puppet.Update(dt);

			if (g_crowd.Frame(g_puppet, frameMs, dt) == false)
				Finish();

			return false;
		}
	}

	void InitPerfCrowdFromArguments()
	{
		EngineMain* engine = EngineMain::MainInstance;
		if (engine == nullptr) return;

		const auto argument = engine->Arguments.find("perf_crowd");
		if (argument == engine->Arguments.end()) return;

		g_tuning = CrowdTuning::Load();
		const auto map = engine->Arguments.find("map");
		if (map != engine->Arguments.end() && map->second.empty() == false)
			g_tuning.map = map->second[0];
		if (argument->second.size() > 0)
			g_tuning.count = std::max(1, std::atoi(argument->second[0].c_str()));
		if (argument->second.size() > 1)
			g_tuning.civilianShare = std::clamp(static_cast<float>(std::atof(argument->second[1].c_str())), 0.0f, 1.0f);

		Logger::Log("perf_crowd: %d NPCs queued", g_tuning.count);
		engine->FrameHook = []() { return Frame(); };
	}
}

#endif
