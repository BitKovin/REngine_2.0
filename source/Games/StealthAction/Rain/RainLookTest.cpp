#include "RainLookTest.h"
#include "RainSystem.h"

#include <EngineMain.h>
#include <Level.hpp>
#include <Renderer/Renderer.h>
#include <Renderer/PostProcess/PostProcessStack.h>
#include <Renderer/PostProcess/CompositeEffect.h>
#include <Logger.hpp>
#include <Screenshot.h>
#include <Camera.h>
#include <MathHelper.hpp>
#include "Entities/Player/Player.hpp"

#include <SDL2/SDL.h>
#include <Time.hpp>

#include <fstream>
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
        // only, the same path VideoSettingsData::ApplyToEngine uses; GameSettings.cfg is never written.
        static bool aaOffDone = false;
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
        const bool additive = Has(args, "rain_additive");
        const double fixedTime = std::atof(ArgOr(args, "rain_time", "-1").c_str());
        const std::string poplogFile = ArgOr(args, "rain_poplog", "");

        // Frame 5, after the saved video settings are applied: -rain_res WxH asks for another window size.
        glm::ivec2 res(0);
        if (frame == 5 && ParseNumbers(ArgOr(args, "rain_res", ""), 'x', res.x, res.y))
            ResizeWindowOnMainThread(res);

        // Frame 5: spawn the rain entity if the level did not.
        if (frame == 5 && RainSystem::Instance == nullptr)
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

        // Hold the rain time from the first frame on, so two runs draw the same rain.
        rain->debug.fixedTime = fixedTime;
        rain->debug.floatCheck = floatCheck;
        rain->debug.additive = additive;
        rain->debug.nearBand = !Has(args, "rain_nodrops");   // shows the distant sheets alone
        // The shot line is logged before this frame's particle update, so the probes have to run on the frame
        // before it to be reported by it.
        rain->debug.floatProbe = floatCheck && frame == texReadyFrame + wait - 1;

        // From frame 10: optional profile, look, intensity, position, rotation.
        if (frame >= 10)
        {
            if (frame == 10)
            {
                const std::string prof = ArgOr(args, "rain_profile", "");
                if (!prof.empty() && !rain->ApplyProfileString(prof))
                    Logger::Log("rain_look: profile string did not parse, using defaults");
            }
            {
                RainProfile p = rain->GetProfile();
                p.look = look;
                p.intensity = intensity;
                rain->SetProfile(p);
            }
            rain->debug.freeze = freeze && frame >= 150;

            // -rain_move <m/s> walks from frame 60 on along the horizontal camera forward, turned by
            // -rain_movedir <deg> (90 or -90 walks sideways). Starts at -rain_pos, else where the player stands.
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
                return turned * speed * static_cast<float>((frame - 60) / 60.0);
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
                turnYaw = std::atof(args["rain_turn"][0].c_str()) * (frame - texReadyFrame - 50) / 60.0;
                // -rain_rot re-seeds the yaw every frame and needs the whole turn on top; without it only the step.
                Player::Instance->cameraRotation.y += static_cast<float>(Has(args, "rain_rot") ? turnYaw : turnYaw - turnYawLast);
                turnYawLast = turnYaw;
            }
        }

        // -rain_poplog <file>: per frame after warm-up, each emitter's drawn instance alpha sum and the draws
        // on unknown cover cells (Part D). unk_draw is 0 by construction: no emitter draws on an unknown cell.
        if (!poplogFile.empty() && texReadyFrame >= 0 && frame > texReadyFrame + 60)
        {
            std::ofstream pl(poplogFile, std::ios::app);
            pl << "poplog " << frame
               << " drops " << rain->stats.dropAlphaSum.load()
               << " splashes " << rain->stats.splashAlphaSum.load()
               << " cards " << rain->stats.cardAlphaSum.load()
               << " far " << rain->stats.farAlphaSum.load()
               << " layers " << rain->stats.layerAlphaSum.load()
               << " upload " << rain->stats.layerUploadBytes.load()
               << " spray " << rain->stats.sprayAlphaSum.load()
               << " patches " << rain->stats.patchAlphaSum.load()
               << " unk_draw " << rain->stats.unkDraw.load() << "\n";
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
        if (frame == texReadyFrame + wait)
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

        if (quitAtEnd && frame == texReadyFrame + wait + 20)
        {
            SDL_Event quit{};
            quit.type = SDL_QUIT;
            SDL_PushEvent(&quit);
        }
    }
}
