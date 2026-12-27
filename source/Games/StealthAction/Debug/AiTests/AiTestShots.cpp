#include "AiTestShots.h"
#include "AiTest.h"

#ifndef DISTRIBUTION

#include <EngineMain.h>
#include <SDL2/SDL_timer.h>
#include <Camera.h>
#include <DebugDraw.hpp>
#include <Logger.hpp>
#include <MathHelper.hpp>
#include <Screenshot.h>

#include "../../Entities/Npc/NpcBase.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <random>
#include <string>

namespace AiTest
{
	namespace Shots
	{
		namespace
		{
			const char* Directory = "SaveData/ai_shots";

			struct Options
			{
				bool enabled = false;
				double interval = 0.0;    // simulated seconds between two pictures
				bool oblique = false;     // false: straight down from `height` metres above the action
				float height = 22.0f;     // how high the top view stands when -ai_shot_height was given
				bool heightGiven = false; // -ai_shot_height was given; without it the top view frames the crowd itself
				std::string follow;       // -ai_shot_follow: centre the pictures on this NPC ("" for none)
			};

			Options g_options;
			bool g_read = false;

			// The run the pictures were prepared for ("" before the first one), the time of the next picture and the time of the
			// picture the last AimCamera announced.
			std::string g_prepared;
			double g_nextShot = 0.0;
			double g_shotTime = 0.0;
			bool g_followWarned = false;   // the -ai_shot_follow name was not found: warned once per run

			// NPC id -> where it stood at the previous step and how fast it moves now (horizontal, m/s): the green velocity mark
			// measures the movement the same way the trace's speed column does.
			std::map<std::string, glm::vec3> g_lastPositions;
			std::map<std::string, glm::vec3> g_velocities;

			// The film being taken (Film / StopFilm).
			struct FilmState
			{
				bool active = false;
				std::string directory;
				glm::vec3 eye = glm::vec3(0.0f);
				glm::vec3 target = glm::vec3(0.0f);
				int step = 0;
				int frames = 0;
				float nextPicture = 0.0f;   // scenario seconds left until the next picture
			};

			FilmState g_film;

			void RenderFrame()
			{
				EngineMain* engine = EngineMain::MainInstance;
				if (engine == nullptr) return;

				PaceRender();
				engine->Render();
				engine->FinishRender();
			}

			// The command line does not change while the game runs: the options are read once, at the first step.
			void ReadOptions()
			{
				EngineMain* engine = EngineMain::MainInstance;
				if (engine == nullptr) return;

				const auto shots = engine->Arguments.find("ai_shots");
				if (shots == engine->Arguments.end() || shots->second.empty()) return;

				const double interval = std::atof(shots->second[0].c_str());
				if (interval <= 0.0)
				{
					Logger::Warning("ai_shots: '%s' is not a positive number of seconds; no pictures", shots->second[0].c_str());
					return;
				}

				g_options.enabled = true;
				g_options.interval = interval;

				const auto view = engine->Arguments.find("ai_shot_view");
				if (view != engine->Arguments.end() && view->second.empty() == false)
				{
					const std::string name = view->second[0];
					if (name == "oblique") g_options.oblique = true;
					else if (name != "top") Logger::Warning("ai_shot_view: '%s' is neither top nor oblique; using top", name.c_str());
				}

				const auto height = engine->Arguments.find("ai_shot_height");
				if (height != engine->Arguments.end() && height->second.empty() == false)
				{
					g_options.height = std::max(1.0f, static_cast<float>(std::atof(height->second[0].c_str())));
					g_options.heightGiven = true;
				}

				const auto follow = engine->Arguments.find("ai_shot_follow");
				if (follow != engine->Arguments.end() && follow->second.empty() == false)
					g_options.follow = follow->second[0];

				char suffix[256] = "";
				if (g_options.follow.empty() == false)
					snprintf(suffix, sizeof(suffix), ", following %s", g_options.follow.c_str());

				const char* viewName = g_options.oblique ? "oblique" : "top";
				if (g_options.heightGiven)
					Logger::Log("ai_shots: a picture every %.1f s in %s/ (%s view, %.1f m%s)", interval, Directory, viewName, g_options.height, suffix);
				else
					Logger::Log("ai_shots: a picture every %.1f s in %s/ (%s view, auto height%s)", interval, Directory, viewName, suffix);
			}

			// The pictures of one scenario run are named after it; only files with this prefix are removed when the run starts, so
			// the pictures of another scenario (or of another run) are left alone.
			std::string Prefix(const std::string& scenarioName, int run)
			{
				char prefix[192];
				snprintf(prefix, sizeof(prefix), "%s_run%d_", scenarioName.c_str(), run);
				return prefix;
			}

			void RemoveOld(const std::string& prefix)
			{
				std::error_code ec;
				const std::filesystem::path directory(Directory);

				if (std::filesystem::is_directory(directory, ec) == false) return;

				int removed = 0;

				for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
				{
					if (ec) break;
					if (entry.is_regular_file() == false) continue;

					const std::string name = entry.path().filename().string();
					if (name.size() < prefix.size() || name.compare(0, prefix.size(), prefix) != 0) continue;

					std::filesystem::remove(entry.path(), ec);
					if (ec) Logger::Warning("ai_shots: could not remove %s/%s", Directory, name.c_str());
					else ++removed;
				}

				if (removed > 0)
					Logger::Log("ai_shots: removed %d picture(s) of an earlier %s run", removed, prefix.c_str());
			}

			// The facing and velocity marks of the picture, 2 m above each head (above the head so the body does not hide them):
			// red where the head looks, green where it moves. DebugDraw lines are 1 px wide, so each line is drawn three times,
			// side by side, to show. Drawn in AimCamera (before the finish frame, whose Finalize snapshots them) and cleared by
			// Take right after rendering, so they appear in the picture frame only.
			void DrawMarks(const Ctx& ctx, const glm::vec3& puppet)
			{
				const float duration = 10.0f;

				for (NpcBase* npc : ctx.world.Npcs())
				{
					if (npc->IsAlive() == false) continue;

					const glm::vec3 mark = npc->Position + glm::vec3(0.0f, 2.0f, 0.0f);

					// Where the body faces: the same yaw the trace's yaw column writes (the observer's gaze when there is one).
					float yaw = npc->Rotation.y;
					if (npc->observer)
						yaw = glm::degrees(std::atan2(npc->observer->forward.x, npc->observer->forward.z));

					const float rad = glm::radians(yaw);
					const glm::vec3 facing(std::sin(rad), 0.0f, std::cos(rad));
					const glm::vec3 side(std::cos(rad), 0.0f, -std::sin(rad));

					for (const float offset : { -0.03f, 0.0f, 0.03f })
					{
						const glm::vec3 from = mark + side * offset;
						DebugDraw::Line(from, from + facing * 1.5f, duration, 0.02f, DebugColor::Red);
					}

					// The horizontal velocity: half a second of travel, nothing when the NPC is nearly still.
					const auto velocity = g_velocities.find(npc->Id);
					if (velocity != g_velocities.end())
					{
						const float speed = glm::length(glm::vec2(velocity->second.x, velocity->second.z));
						if (speed >= 0.2f)
						{
							const glm::vec3 direction = velocity->second / speed;
							const glm::vec3 velocitySide(-direction.z, 0.0f, direction.x);
							const float length = speed * 0.5f;

							for (const float offset : { -0.03f, 0.0f, 0.03f })
							{
								const glm::vec3 from = mark + velocitySide * offset;
								DebugDraw::Line(from, from + direction * length, duration, 0.02f, DebugColor::Green);
							}
						}
					}
				}

				// The puppet (the shooter/player stand-in).
				DebugDraw::Point(puppet + glm::vec3(0.0f, 2.0f, 0.0f), duration, 0.5f, DebugColor::Magenta);
			}
		}

		void Film(const std::string& directory, const glm::vec3& eye, const glm::vec3& target)
		{
			std::error_code ec;
			std::filesystem::create_directories(directory, ec);
			for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
			{
				if (ec) break;
				if (entry.path().extension() == ".png")
					std::filesystem::remove(entry.path(), ec);
			}

			g_film = FilmState();
			g_film.active = true;
			g_film.directory = directory;
			g_film.eye = eye;
			g_film.target = target;
		}

		float StepLength()
		{
			if (g_film.active == false)
				return StepSeconds;

			const auto& arguments = EngineMain::MainInstance->Arguments;
			const auto fps = arguments.find("look_fps");
			if (fps == arguments.end() || fps->second.empty())
				return StepSeconds;

			const auto jitter = arguments.find("look_jitter");
			const float share = jitter != arguments.end() && jitter->second.empty() == false ? static_cast<float>(std::atof(jitter->second[0].c_str())) : 0.25f;
			static std::mt19937 random(1);
			return std::uniform_real_distribution<float>(1.0f - share, 1.0f + share)(random) / std::max(10.0f, static_cast<float>(std::atof(fps->second[0].c_str())));
		}

		void MoveFilm(const glm::vec3& target)
		{
			g_film.eye += target - g_film.target;
			g_film.target = target;
		}

		void StopFilm()
		{
			if (g_film.active == false) return;
			g_film.active = false;

			// The last pictures are written while later frames are rendered.
			for (int i = 0; i < 3; i++)
				RenderFrame();
		}

		int FilmFrames()
		{
			return g_film.frames;
		}

		bool AimCamera(const Ctx& ctx)
		{
			if (g_film.active)
			{
				Camera::position = g_film.eye;
				Camera::rotation = MathHelper::FindLookAtRotation(g_film.eye, g_film.target);
				Camera::FOV = 45.0f;
				return true;
			}

			if (g_read == false)
			{
				g_read = true;
				ReadOptions();
			}

			if (g_options.enabled == false) return false;

			// The first step of a scenario run: its own schedule and no pictures of the run before it.
			const std::string prefix = Prefix(ctx.scenarioName, ctx.seed);
			if (prefix != g_prepared)
			{
				g_prepared = prefix;
				g_nextShot = g_options.interval;
				g_followWarned = false;
				g_lastPositions.clear();
				g_velocities.clear();
				RemoveOld(prefix);
			}

			// Where every NPC stood at the previous step: the green mark measures the movement like the trace's speed column.
			for (NpcBase* npc : ctx.world.Npcs())
			{
				if (npc->IsAlive() == false) continue;

				const auto last = g_lastPositions.find(npc->Id);
				if (last == g_lastPositions.end()) g_velocities.erase(npc->Id);
				else
				{
					const glm::vec3 moved = npc->Position - last->second;
					g_velocities[npc->Id] = glm::vec3(moved.x, 0.0f, moved.z) * (1.0f / StepSeconds);
				}

				g_lastPositions[npc->Id] = npc->Position;
			}

			const double time = ctx.Now() + StepSeconds;   // the scenario time this step ends at
			if (time < g_nextShot - 1.0e-6) return false;

			g_shotTime = time;
			g_nextShot += g_options.interval;

			// The flat bounding box of the living NPCs and the puppet, grown by 3 m on every side; its middle is the centre.
			const glm::vec3 puppet = ctx.puppet.Position();
			float minX = puppet.x, maxX = puppet.x, minZ = puppet.z, maxZ = puppet.z;

			for (NpcBase* npc : ctx.world.Npcs())
			{
				if (npc->IsAlive() == false) continue;

				minX = std::min(minX, npc->Position.x);
				maxX = std::max(maxX, npc->Position.x);
				minZ = std::min(minZ, npc->Position.z);
				maxZ = std::max(maxZ, npc->Position.z);
			}

			minX -= 3.0f; maxX += 3.0f;
			minZ -= 3.0f; maxZ += 3.0f;

			glm::vec3 centre((minX + maxX) * 0.5f, puppet.y, (minZ + maxZ) * 0.5f);
			const float halfSize = std::max(maxX - minX, maxZ - minZ) * 0.5f;

			// -ai_shot_follow: centre on that NPC instead of framing the crowd.
			bool followed = false;
			if (g_options.follow.empty() == false)
			{
				for (NpcBase* npc : ctx.world.Npcs())
				{
					if (npc->IsAlive() == false) continue;

					if (npc->Name == g_options.follow)
					{
						centre = glm::vec3(npc->Position.x, puppet.y, npc->Position.z);
						followed = true;
						break;
					}
				}

				if (followed == false && g_followWarned == false)
				{
					g_followWarned = true;
					Logger::Warning("ai_shots: no living NPC named '%s'; framing the whole crowd instead", g_options.follow.c_str());
				}
			}

			glm::vec3 eye;
			glm::vec3 target = centre;

			if (g_options.oblique)
			{
				if (followed)
					eye = centre + glm::vec3(0.0f, 5.0f, -5.0f);
				else
				{
					// 14 m up and 14 m back, scaled so a wide crowd still fits.
					const float scale = std::max(1.0f, halfSize / 10.0f);
					eye = centre + glm::vec3(0.0f, 14.0f * scale, -14.0f * scale);
				}
			}
			else
			{
				float height;
				if (g_options.heightGiven) height = g_options.height;
				else if (followed) height = 7.0f;
				else
				{
					// Camera::FOV is the vertical field of view in degrees and the aspect is Camera::AspectRatio: require both box
					// half extents to fit both half angles (the larger half size against the smaller half angle).
					const float halfVertical = glm::radians(Camera::FOV) * 0.5f;
					const float halfHorizontal = std::atan(std::tan(halfVertical) * Camera::AspectRatio);
					height = std::max(8.0f, halfSize / std::tan(std::min(halfVertical, halfHorizontal)));
				}

				eye = centre + glm::vec3(0.0f, height, 0.0f);
				target += glm::vec3(0.0f, 0.0f, 0.01f);   // straight down has no yaw of its own
			}

			Camera::position = eye;
			Camera::rotation = MathHelper::FindLookAtRotation(eye, target);

			DrawMarks(ctx, puppet);

			return true;
		}

		void PaceRender()
		{
			static Uint64 last = 0;
			const Uint64 since = SDL_GetTicks64() - last;
			if (since < 34)
				SDL_Delay(static_cast<Uint32>(34 - since));
			last = SDL_GetTicks64();
		}

		void Take(const Ctx& ctx)
		{
			if (g_film.active)
			{
				// What is drawn lags the game: the first steps only render, or picture 0 would miss what the camera just turned to.
				const int step = g_film.step++;
				g_film.nextPicture -= Time::DeltaTimeF;
				if (step >= 3 && g_film.nextPicture < 0.001f)
				{
					g_film.nextPicture = std::max(0.0f, g_film.nextPicture + 1.0f / 15.0f);
					char frame[32];
					snprintf(frame, sizeof(frame), "/frame_%04d.png", g_film.frames++);
					Screenshot::Request(g_film.directory + frame);
				}
				RenderFrame();
				return;
			}

			char name[256];
			snprintf(name, sizeof(name), "%s/%s_run%d_t%05.1f.png", Directory, ctx.scenarioName, ctx.seed, g_shotTime);

			Screenshot::Request(name);

			// Nothing is rendered during a scenario, so the frame the picture comes from has to be rendered here.
			EngineMain* engine = EngineMain::MainInstance;
			if (engine == nullptr) return;

			engine->Render();
			engine->FinishRender();

			// The marks belong to the picture frame only.
			DebugDraw::ClearCommands();
		}
	}
}

#endif
