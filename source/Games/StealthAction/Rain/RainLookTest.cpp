#include "RainLookTest.h"
#include "RainSystem.h"

#include <EngineMain.h>
#include <Level.hpp>
#include <Renderer/Renderer.h>
#include <Renderer/PostProcess/PostProcessStack.h>
#include <Renderer/PostProcess/CompositeEffect.h>
#include <Logger.hpp>
#include <Screenshot.h>
#include <MapParser.h>
#include <LevelObjectFactory.h>
#include <Camera.h>
#include <MathHelper.hpp>
#include "Entities/Player/Player.hpp"

#include <SDL2/SDL.h>
#include <Time.hpp>

#include <bgfx/bgfx.h>

#include <chrono>
#include <fstream>
#include <iterator>
#include <sstream>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace RainLookTest
{
    namespace
    {
        std::string ArgOr(const std::map<std::string, std::vector<std::string>>& args, const char* name, const std::string& def)
        {
            auto it = args.find(name);
            if (it == args.end() || it->second.empty())
                return def;
            return it->second[0];
        }

        bool Has(const std::map<std::string, std::vector<std::string>>& args, const char* name)
        {
            return args.find(name) != args.end();
        }

        // Reads "a<sep>b<sep>c" into the given numbers; false when one is missing. Portable, unlike sscanf_s.
        template <typename... T>
        bool ParseNumbers(const std::string& text, char separator, T&... out)
        {
            std::string spaced = text;
            std::replace(spaced.begin(), spaced.end(), separator, ' ');
            std::istringstream in(spaced);
            return static_cast<bool>((in >> ... >> out));
        }

        // SDL window calls from the game update thread deadlock, so the resize runs once from the engine's
        // main-thread frame hook (which returns false: the frame is stepped as usual).
        void ResizeWindowOnMainThread(const glm::ivec2& size)
        {
            EngineMain::MainInstance->FrameHook = [size, done = false]() mutable
            {
                if (!done)
                {
                    SDL_SetWindowFullscreen(EngineMain::MainInstance->Window, 0);
                    SDL_SetWindowSize(EngineMain::MainInstance->Window, size.x, size.y);
                    done = true;
                }
                return false;
            };
        }

        // -rain_spawnkey "<profile string>" (no value: no key): spawns the rain the way a level does, from a BSP
        // entity text block, and checks that the loaded profile is the string's.
        void SpawnFromKey(const std::vector<std::string>& value)
        {
            std::string block = "{\n\"classname\" \"rain\"\n\"origin\" \"0 0 0\"\n";
            if (!value.empty())
                block += "\"profile\" \"" + value[0] + "\"\n";
            block += "}\n";
            const EntityData data = MapParser::ParseBSPEntities(block).at(0);

            Entity* e = LevelObjectFactory::instance().create(data.Classname);
            e->FromData(data);
            Level::Current->AddEntity(e);
            e->LoadAssetsIfNeeded();
            e->Start();

            RainProfile expected;   // the default when the string does not parse
            if (!value.empty())
                RainProfile::FromProfileString(value[0], expected);
            const std::string loaded = RainSystem::Instance->LoadedProfile().ToProfileString();
            if (loaded == expected.ToProfileString())
                Logger::Log("rain_spawnkey: ok " + std::to_string(loaded.size()));
            else
                Logger::Log("rain_spawnkey: FAIL\n  expected: " + expected.ToProfileString() + "\n  loaded: " + loaded);
            Logger::Log("rain_spawnkey loaded: " + loaded);
        }

        // Puts the keys of a profile string on top of p, so a change names only what it changes.
        bool Overlay(std::string text, RainProfile& p)
        {
            std::replace(text.begin(), text.end(), '\'', '"');
            const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
            return !j.is_discarded() && p.FromJson(j);
        }

        // The changes over time, started 100 frames after the textures are ready: -rain_ramp "<keys>" over
        // -rain_rampsec <s>, -rain_rampstop <s> (Stop), -rain_rampstart <s> (Start; alone the rain begins stopped,
        // after a Stop it follows half way through). -rain_rampshots takes five shots across the change
        // (<file>_0..4), -rain_swapshot the frames before, at and after the next cover swap (<file>_swap0..2, the
        // swap log line says which is which).
        void Ramps(const std::map<std::string, std::vector<std::string>>& args, RainSystem& rain, int frame, int texReadyFrame,
                   const std::string& file)
        {
            static float elapsed = 0.0f;   // s since the change started
            static int shots = 0;
            static int swapFrom = 0;       // the cover grid when the swap shots began, 0 = done
            const auto seconds = [&args](const char* name)
            {
                return static_cast<float>(std::atof(ArgOr(args, name, "0").c_str()));
            };
            const float rampSec = seconds("rain_rampsec"), stopSec = seconds("rain_rampstop"), startSec = seconds("rain_rampstart");
            const bool stop = Has(args, "rain_rampstop"), start = Has(args, "rain_rampstart");

            if (frame == 10 && start && !stop)
                rain.Stop(0.0f);
            if (texReadyFrame < 0 || frame < texReadyFrame + 100)
                return;

            const bool first = frame == texReadyFrame + 100;
            const float before = elapsed;
            elapsed = first ? 0.0f : elapsed + Time::DeltaTimeF;
            if (first)
            {
                shots = 0;
                swapFrom = Has(args, "rain_swapshot") ? rain.Cover().Generation() : 0;
                RainProfile target = rain.GetProfile();
                if (Has(args, "rain_ramp") && Overlay(ArgOr(args, "rain_ramp", ""), target))
                    rain.ApplyProfile(target, rampSec);
                if (stop)
                    rain.Stop(stopSec);
                else if (start)
                    rain.Start(startSec);
            }
            if (stop && start && before < 0.5f * stopSec && elapsed >= 0.5f * stopSec)
                rain.Start(startSec);

            const float length = Has(args, "rain_ramp") ? rampSec : stop ? stopSec : startSec;
            if (Has(args, "rain_rampshots") && shots < 5 && elapsed >= length * shots / 4.0f)
                Screenshot::Request(file + "_" + std::to_string(shots++));
            if (swapFrom != 0)
            {
                Screenshot::Request(file + "_swap" + std::to_string(frame % 3));
                if (rain.Cover().Generation() != swapFrom)
                {
                    Logger::Log("rain_look: swap shots: before _swap" + std::to_string((frame - 2) % 3) + " swap _swap"
                                + std::to_string((frame - 1) % 3) + " after _swap" + std::to_string(frame % 3));
                    swapFrom = 0;
                }
            }
        }

        // -rain_perf <frames>: once -rain_wait frames have passed, times that many frames and logs mean / median / 99th
        // percentile. frame = wall time from frame to frame, gpu = the whole frame's GPU time, sys = RainSystem's
        // AsyncUpdate, the rest its parts. -rain_off spawns no rain, for the game's own time.
        void Perf(int frames, int since, const RainSystem* rain)
        {
            static const char* const names[] = { "frame", "gpu", "sys", "cover", "drops_upd", "drops_pre", "splash_upd", "splash_pre",
                                                 "layer_upd", "patch", "spray" };
            constexpr size_t kinds = std::size(names);
            static std::vector<float> values[kinds];
            static auto last = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            const float wall = std::chrono::duration<float, std::milli>(now - last).count();
            last = now;
            if (since <= 0 || since > frames)
                return;

            const bgfx::Stats* gpu = bgfx::getStats();
            values[0].push_back(wall);
            values[1].push_back(gpu->gpuTimerFreq > 0 ? static_cast<float>(1000.0 * static_cast<double>(gpu->gpuTimeEnd - gpu->gpuTimeBegin)
                                                                         / static_cast<double>(gpu->gpuTimerFreq)) : 0.0f);
            if (rain != nullptr)
            {
                const RainStats& s = rain->stats;
                const float parts[] = { s.systemMs, s.coverMs, s.updateMs, s.preFinalizeMs, s.splashUpdateMs, s.splashPreFinalizeMs,
                                        s.layerUpdateMs, s.patchUpdateMs, s.sprayUpdateMs };
                static_assert(std::size(parts) + 2 == kinds);
                for (size_t i = 0; i < std::size(parts); ++i)
                    values[i + 2].push_back(parts[i]);
            }
            if (since < frames)
                return;

            std::ostringstream line;
            line.precision(3);
            line << std::fixed << "rain_perf: " << frames << " frames";
            for (size_t i = 0; i < kinds; ++i)
            {
                std::vector<float>& v = values[i];
                if (v.empty())
                    continue;
                std::sort(v.begin(), v.end());
                double sum = 0.0;
                for (const float x : v)
                    sum += x;
                line << " | " << names[i] << " " << sum / static_cast<double>(v.size()) << " / " << v[v.size() / 2] << " / " << v[v.size() * 99 / 100];
            }
            Logger::Log(line.str());
        }

        // Comma-separated names of the post effects active on the main camera's post stack (RENDERING_PLAN.md 5.9).
        std::string PostList()
        {
            if (Renderer::Instance == nullptr)
                return "n/a";
            std::string out;
            bool any = false;
            for (const auto& eff : Renderer::Instance->MainCamera.PostProcess.Effects)
            {
                if (eff == nullptr || !eff->Enabled || !eff->IsActive())
                    continue;
                std::string name = typeid(*eff).name();
                const std::string cls = "class ";
                if (name.compare(0, cls.size(), cls) == 0)
                    name.erase(0, cls.size());
                while (!name.empty() && (name.back() == ' ' || name.back() == '*'))
                    name.pop_back();
                if (any)
                    out += ",";
                out += name;
                any = true;
            }
            return any ? out : std::string("none");
        }
    }

    void Update()
    {
        static int lastLevel = -1;   // Level::CurrentLevelChangeId: a new level can be allocated where the old one was
        static int frame = 0;
        static double turnYaw = 0.0;     // accumulated -rain_turn offset, reset on a level change
        static double turnYawLast = 0.0;
        static int texReadyFrame = -1;   // first frame all rain textures are uploaded; the wait count starts here
        static bool roundtripDone = false;
        static double sumUpd = 0.0, sumPre = 0.0, sumSupd = 0.0, sumSpre = 0.0, sumCupd = 0.0, sumFupd = 0.0;   // frames [wait - 100, wait)
        static double sumLupd = 0.0, sumUpload = 0.0, sumSpray = 0.0, sumPatch = 0.0;
        static int avgFrames = 0;

        auto& args = EngineMain::MainInstance->Arguments;
        if (args.find("rain_look") == args.end() || args["rain_look"].empty())
            return;

        // AA smears thin streaks and hides noise, so every rain look test runs with FXAA and MSAA off. Runtime
        // only, the same path VideoSettingsData::ApplyToEngine uses; GameSettings.cfg is never written. -rain_aa keeps
        // the player's settings.
        static bool aaOffDone = Has(args, "rain_aa");
        if (!aaOffDone && EngineMain::MainInstance->MainRenderer != nullptr)
        {
            EngineMain::MainInstance->MainRenderer->MultiSampleCount = 0;
            if (CompositeEffect* composite = EngineMain::MainInstance->MainRenderer->MainCamera.PostProcess.Get<CompositeEffect>())
                composite->FxaaEnabled = false;
            aaOffDone = true;
            Logger::Log("rain_look: aa off");
        }
        if (Player::Instance == nullptr || Level::Current == nullptr)
            return;

        if (lastLevel != static_cast<int>(Level::CurrentLevelChangeId))
        {
            lastLevel = static_cast<int>(Level::CurrentLevelChangeId);
            frame = 0;
            texReadyFrame = -1;
            roundtripDone = false;
            sumUpd = sumPre = sumSupd = sumSpre = sumCupd = sumFupd = sumLupd = sumUpload = 0.0;
            sumSpray = sumPatch = 0.0;
            avgFrames = 0;
            turnYaw = turnYawLast = 0.0;
        }
        ++frame;

        const std::string look = args["rain_look"][0];
        const float intensity = static_cast<float>(std::atof(ArgOr(args, "rain_int", "0.8").c_str()));
        const int wait = std::atoi(ArgOr(args, "rain_wait", "200").c_str());
        const std::string file = ArgOr(args, "rain_file", "rain_look");
        const bool quitAtEnd = Has(args, "rain_quit");
        const bool roundtrip = Has(args, "rain_roundtrip");
        const bool freeze = Has(args, "rain_freeze");
        const bool floatCheck = Has(args, "rain_floatcheck");
        const double fixedTime = std::atof(ArgOr(args, "rain_time", "-1").c_str());
        const std::string poplogFile = ArgOr(args, "rain_poplog", "");

        // Frame 5, after the saved video settings are applied: -rain_res WxH asks for another window size.
        glm::ivec2 res(0);
        if (frame == 5 && ParseNumbers(ArgOr(args, "rain_res", ""), 'x', res.x, res.y))
            ResizeWindowOnMainThread(res);

        // Frame 5: -rain_fps <n> limits the frame rate.
        if (frame == 5 && Has(args, "rain_fps"))
            Time::SetTargetFrameRate(std::atof(ArgOr(args, "rain_fps", "60").c_str()));

        const int perf = std::atoi(ArgOr(args, "rain_perf", "0").c_str());
        if (perf > 0)
        {
            Perf(perf, frame - wait, RainSystem::Instance);
            if (quitAtEnd && frame == wait + perf + 5)
            {
                SDL_Event quit{};
                quit.type = SDL_QUIT;
                SDL_PushEvent(&quit);
            }
        }
        if (Has(args, "rain_off"))
            return;

        // Frame 5: spawn the rain entity if the level did not.
        if (frame == 5 && Has(args, "rain_spawnkey"))
            SpawnFromKey(args["rain_spawnkey"]);
        else if (frame == 5 && RainSystem::Instance == nullptr)
        {
            Entity* e = Entity::Spawn("rain");
            if (e != nullptr)
            {
                e->LoadAssetsIfNeeded();
                e->Start();
            }
        }

        RainSystem* rain = RainSystem::Instance;
        if (rain == nullptr)
            return;

        // The shot waits for the rain textures' async upload: before it lands the shader draws its black fallback.
        if (texReadyFrame < 0 && rain->TexturesReady())
            texReadyFrame = frame;

        // Hold the rain time from the first frame on, so two runs draw the same rain. -rain_timestart <s> holds it
        // there only until shortly before the changes: the rain then runs on as if that long had passed.
        const bool settling = texReadyFrame < 0 || frame < texReadyFrame + 50;
        rain->debug.fixedTime = Has(args, "rain_timestart") && settling ? std::atof(ArgOr(args, "rain_timestart", "0").c_str())
                                                                        : fixedTime;
        rain->debug.floatCheck = floatCheck;
        rain->debug.nearBand = !Has(args, "rain_nodrops");   // shows the distant sheets alone
        // The shot line is logged before this frame's particle update, so the probes have to run on the frame
        // before it to be reported by it.
        rain->debug.floatProbe = floatCheck && frame == texReadyFrame + wait - 1;

        // Frame 10: optional profile, then look and intensity, once: changes over time would be undone otherwise.
        if (frame == 10)
        {
            const std::string prof = ArgOr(args, "rain_profile", "");
            if (!prof.empty() && !rain->ApplyProfileString(prof))
                Logger::Log("rain_look: profile string did not parse, using defaults");
            RainProfile p = rain->GetProfile();
            p.look = look;
            p.intensity = intensity;
            rain->SetProfile(p);
        }
        Ramps(args, *rain, frame, texReadyFrame, file);

        // From frame 10: position and rotation.
        if (frame >= 10)
        {
            rain->debug.freeze = freeze && frame >= 150;

            // -rain_move <m/s> walks from frame 60 on along the horizontal camera forward, turned by
            // -rain_movedir <deg> (90 or -90 walks sideways). Starts at -rain_pos, else where the player stands.
            // Timed at the speed the game runs at (-rain_perf), else at 60 frames a second whatever that is.
            static double walkSeconds = 0.0;
            walkSeconds = frame <= 60 ? 0.0 : walkSeconds + (Has(args, "rain_perf") ? static_cast<double>(Time::DeltaTimeF) : 1.0 / 60.0);
            const auto walked = [&args]()
            {
                const float speed = static_cast<float>(std::atof(ArgOr(args, "rain_move", "0").c_str()));
                const float dir = static_cast<float>(std::atof(ArgOr(args, "rain_movedir", "0").c_str()));
                glm::vec3 fwd = MathHelper::GetForwardVector(Camera::rotation);
                fwd.y = 0.0f;
                if (glm::length(fwd) <= 1e-4f)
                    return glm::vec3(0.0f);
                const float a = glm::radians(dir);
                fwd = glm::normalize(fwd);
                const glm::vec3 turned(fwd.x * std::cos(a) + fwd.z * std::sin(a), 0.0f, fwd.z * std::cos(a) - fwd.x * std::sin(a));
                return turned * speed * static_cast<float>(walkSeconds);
            };
            if (Has(args, "rain_pos"))
            {
                glm::vec3 pos(0.0f);
                if (ParseNumbers(args["rain_pos"][0], ',', pos.x, pos.y, pos.z))
                {
                    if (Has(args, "rain_move") && frame >= 60)
                        pos += walked();
                    Player::Instance->Teleport(pos);
                }
            }
            else if (Has(args, "rain_move") && frame >= 60)
            {
                static glm::vec3 moveStart(0.0f);
                if (frame == 60)
                    moveStart = Player::Instance->Position;
                Player::Instance->Teleport(moveStart + walked());
            }
            if (Has(args, "rain_rot"))
            {
                glm::vec3 rot(0.0f);
                if (ParseNumbers(args["rain_rot"][0], ',', rot.x, rot.y))
                    Player::Instance->cameraRotation = rot;
            }
            // -rain_turn <deg/s>: turn in place (Part H shimmer measurement). The rot argument re-seeds the
            // yaw every frame, so the turn accumulates as an offset on top of it.
            if (Has(args, "rain_turn") && texReadyFrame >= 0 && frame >= texReadyFrame + 50)
            {
                // By frames since the textures arrived, where the shot's wait also starts: two runs look the same way
                // on the shot frame.
                turnYaw = std::atof(args["rain_turn"][0].c_str())
                          * (Has(args, "rain_perf") ? walkSeconds : (frame - texReadyFrame - 50) / 60.0);
                // -rain_rot re-seeds the yaw every frame and needs the whole turn on top; without it only the step.
                Player::Instance->cameraRotation.y += static_cast<float>(Has(args, "rain_rot") ? turnYaw : turnYaw - turnYawLast);
                turnYawLast = turnYaw;
            }
        }

        // -rain_poplog <file>: per frame after warm-up, each emitter's drawn instance alpha sum, the draws on unknown
        // cover cells (unk_draw is 0 by construction: no emitter draws on an unknown cell), the weather, the cover
        // grid and the game thread's rain time.
        if (!poplogFile.empty() && texReadyFrame >= 0 && frame > texReadyFrame + 60)
        {
            std::ofstream pl(poplogFile, std::ios::app);
            const RainProfile now = rain->GetProfile();
            pl.precision(9);
            pl << "poplog " << frame
               << " drops " << rain->stats.dropAlphaSum.load()
               << " splashes " << rain->stats.splashAlphaSum.load()
               << " cards " << rain->stats.cardAlphaSum.load()
               << " far " << rain->stats.farAlphaSum.load()
               << " layers " << rain->stats.layerAlphaSum.load()
               << " upload " << rain->stats.layerUploadBytes.load()
               << " spray " << rain->stats.sprayAlphaSum.load()
               << " patches " << rain->stats.patchAlphaSum.load()
               << " unk_draw " << rain->stats.unkDraw.load()
               << " time " << rain->Weather().Time()
               << " intensity " << rain->Intensity()
               << " wd " << now.windDir
               << " ws " << now.windSpeed
               << " slope_x " << rain->Cover().Slope().x
               << " slope_z " << rain->Cover().Slope().y
               << " grid " << rain->Cover().Generation()
               << " changing " << rain->CoverChanging()
               << " sheet_x " << rain->Weather().SheetOffset().x
               << " sheet_z " << rain->Weather().SheetOffset().y
               << " sys_ms " << rain->stats.systemMs.load()
               << " cover_ms " << rain->stats.coverMs.load()
               << " pre_ms " << rain->stats.preFinalizeMs.load()
               << " upd_ms " << rain->stats.updateMs.load()
               << " patch_ms " << rain->stats.patchUpdateMs.load()
               << " dt " << Time::DeltaTimeF << "\n";
        }

        // Frame 20: profile string roundtrip.
        if (roundtrip && !roundtripDone && frame >= 20)
        {
            roundtripDone = true;
            const std::string s1 = rain->GetProfile().ToProfileString();
            RainProfile p2;
            const bool ok = RainProfile::FromProfileString(s1, p2);
            const std::string s2 = ok ? p2.ToProfileString() : std::string();
            if (ok && s1 == s2)
                Logger::Log("rain_roundtrip: ok " + std::to_string(s1.size()));
            else
                Logger::Log("rain_roundtrip: FAIL\n  first: " + s1 + "\n  second: " + s2);
            Logger::Log("rain_profile: " + s1);
        }

        // Averages over the 100 frames before the shot; the wait counts from the frame the textures are ready.
        if (frame >= texReadyFrame + wait - 100 && frame < texReadyFrame + wait)
        {
            sumUpd += rain->stats.updateMs.load();
            sumPre += rain->stats.preFinalizeMs.load();
            sumSupd += rain->stats.splashUpdateMs.load();
            sumSpre += rain->stats.splashPreFinalizeMs.load();
            sumCupd += rain->stats.cardUpdateMs.load();
            sumFupd += rain->stats.farUpdateMs.load();
            sumLupd += rain->stats.layerUpdateMs.load();
            sumUpload += rain->stats.layerUploadBytes.load();
            sumSpray += rain->stats.sprayUpdateMs.load();
            sumPatch += rain->stats.patchUpdateMs.load();
            ++avgFrames;
        }

        // Frame texReadyFrame + wait: screenshot and one stats line.
        if (frame == texReadyFrame + wait && perf <= 0)
        {
            Screenshot::Request(file);
            const glm::vec3 cam = Camera::position;
            const glm::vec3 rot = Camera::rotation;
            const double avgN = avgFrames > 0 ? static_cast<double>(avgFrames) : 1.0;
            std::string line = "rain_look: shot " + file
                + " tex_ready_frame " + std::to_string(texReadyFrame)
                + " look " + look
                + " res " + std::to_string(EngineMain::MainInstance->ScreenSize.x) + "x"
                + std::to_string(EngineMain::MainInstance->ScreenSize.y)
                + " near " + std::to_string(rain->stats.nearDrops.load())
                + " bokeh " + std::to_string(rain->stats.bokehDrops.load())
                + " instances " + std::to_string(rain->stats.instances.load())
                + " known " + std::to_string(rain->Cover().KnownCount()) + "/" + std::to_string(RainCover::N * RainCover::N)
                + " fine_known_r " + std::to_string(rain->Cover().FineKnownRadius())
                + " traces " + std::to_string(rain->Cover().TracesLastFrame())
                + " outdoor " + std::to_string(rain->OutdoorFactor())
                + " update_ms " + std::to_string(rain->stats.updateMs.load())
                + " prefinalize_ms " + std::to_string(rain->stats.preFinalizeMs.load())
                + " upd_avg " + std::to_string(sumUpd / avgN)
                + " pre_avg " + std::to_string(sumPre / avgN)
                + " supd_avg " + std::to_string(sumSupd / avgN)
                + " spre_avg " + std::to_string(sumSpre / avgN)
                + " cupd_avg " + std::to_string(sumCupd / avgN)
                + " fupd_avg " + std::to_string(sumFupd / avgN)
                + " lupd_avg " + std::to_string(sumLupd / avgN)
                + " upload_avg " + std::to_string(sumUpload / avgN)
                + " layers " + std::to_string(rain->stats.layers.load())
                + " spray " + std::to_string(rain->stats.spray.load())
                + " spray_avg " + std::to_string(sumSpray / avgN)
                + " patches " + std::to_string(rain->stats.patches.load())
                + " patch_avg " + std::to_string(sumPatch / avgN)
                + " rad_mean " + std::to_string(rain->stats.radLumMean.load())
                + " rad_max " + std::to_string(rain->stats.radLumMax.load())
                + " alpha_mean " + std::to_string(rain->stats.alphaMean.load())
                + " width_px " + std::to_string(rain->stats.widthPxMean.load())
                + " length_px " + std::to_string(rain->stats.lengthPxMean.load())
                + " splashes " + std::to_string(rain->stats.splashes.load())
                + " splash_inst " + std::to_string(rain->stats.splashInstances.load())
                + " cards " + std::to_string(rain->stats.cards.load())
                + " mid_known " + std::to_string(rain->Cover().MidKnownCount()) + "/" + std::to_string(RainCover::MID_N * RainCover::MID_N)
                + " mid_traces " + std::to_string(rain->Cover().MidTracesLastFrame())
                + " far " + std::to_string(rain->stats.far.load())
                + " coarse_known " + std::to_string(rain->Cover().CoarseKnownCount()) + "/" + std::to_string(RainCover::COARSE_N * RainCover::COARSE_N)
                + " coarse_traces " + std::to_string(rain->Cover().CoarseTracesLastFrame())
                + " post " + PostList()
                // LightManager keeps the per-frame light list (m_finalLights) private with no public count
                // accessor (source/Engine/LightSystem/LightManager.h:80), so the renderer's dynamic-light
                // count is not available to the look test.
                + " lights n/a"
                + " cam " + std::to_string(cam.x) + "," + std::to_string(cam.y) + "," + std::to_string(cam.z)
                + " rot " + std::to_string(rot.x) + "," + std::to_string(rot.y) + "," + std::to_string(rot.z);
            // Floating checks only run when -rain_floatcheck is set, so the line stays short otherwise.
            if (rain->debug.floatCheck)
                line += " card_bad " + std::to_string(rain->stats.cardBad.load())
                      + " far_bad " + std::to_string(rain->stats.farBad.load())
                      + " float_bad " + std::to_string(rain->stats.splashFloatBad.load())
                      + "/" + std::to_string(rain->stats.splashFloatChecked.load())
                      + " mid " + std::to_string(rain->stats.splashMid.load())
                      + " spray_bad " + std::to_string(rain->stats.sprayFloatBad.load())
                      + "/" + std::to_string(rain->stats.sprayFloatChecked.load())
                      + " patch_bad " + std::to_string(rain->stats.patchFloatBad.load())
                      + "/" + std::to_string(rain->stats.patchFloatChecked.load())
                      + " drop_float " + std::to_string(rain->stats.dropFloatBad.load())
                      + "/" + std::to_string(rain->stats.dropFloatChecked.load())
                      + " ceil " + std::to_string(rain->stats.dropFloatCeiling.load())
                      + " slab " + std::to_string(rain->stats.dropFloatSlab.load())
                      + " steep " + std::to_string(rain->stats.dropFloatSteep.load())
                      + " steep_gap " + std::to_string(rain->stats.dropFloatSteepGapMean.load()) + "/"
                      + std::to_string(rain->stats.dropFloatSteepGapP90.load()) + "/"
                      + std::to_string(rain->stats.dropFloatSteepGapMax.load());
            Logger::Log(line);
            // Cover samples along +x from the camera, for checks.
            std::string dg = "rain_diag:";
            for (int dx = -10; dx <= 10; dx += 2)
            {
                const glm::vec2 hh = rain->Cover().ToRainSpace(cam + glm::vec3(static_cast<float>(dx), 0.0f, 0.0f));
                const RainCoverSample* sm = rain->Cover().Find(static_cast<int32_t>(std::floor(hh.x / RainCover::CELL)),
                                                               static_cast<int32_t>(std::floor(hh.y / RainCover::CELL)));
                dg += " [" + std::to_string(dx) + ": " + (sm ? std::to_string(sm->flags) + " y" + std::to_string(sm->landY) + " s" + std::to_string(sm->surface)
                                                   : std::string("unknown")) + "]";
            }
            Logger::Log(dg + " slope " + std::to_string(rain->Cover().Slope().x) + "," + std::to_string(rain->Cover().Slope().y));
        }

        if (quitAtEnd && perf <= 0 && frame == texReadyFrame + wait + 20)
        {
            SDL_Event quit{};
            quit.type = SDL_QUIT;
            SDL_PushEvent(&quit);
        }
    }
}
