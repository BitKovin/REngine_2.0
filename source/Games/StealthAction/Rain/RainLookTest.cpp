#include "RainLookTest.h"
#include "RainSystem.h"

#include <EngineMain.h>
#include <Level.hpp>
#include <Logger.hpp>
#include <Screenshot.h>
#include <Camera.h>
#include <MathHelper.hpp>
#include "Entities/Player/Player.hpp"

#include <SDL2/SDL.h>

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
    }

    void Update()
    {
        static int lastLevel = -1;   // Level::CurrentLevelChangeId: a new level can be allocated where the old one was
        static int frame = 0;
        static bool roundtripDone = false;

        auto& args = EngineMain::MainInstance->Arguments;
        if (args.find("rain_look") == args.end() || args["rain_look"].empty())
            return;
        if (Player::Instance == nullptr || Level::Current == nullptr)
            return;

        if (lastLevel != static_cast<int>(Level::CurrentLevelChangeId))
        {
            lastLevel = static_cast<int>(Level::CurrentLevelChangeId);
            frame = 0;
            roundtripDone = false;
        }
        ++frame;

        const std::string look = args["rain_look"][0];
        const float intensity = static_cast<float>(std::atof(ArgOr(args, "rain_int", "0.8").c_str()));
        const int wait = std::atoi(ArgOr(args, "rain_wait", "200").c_str());
        const std::string file = ArgOr(args, "rain_file", "rain_look");
        const bool quitAtEnd = Has(args, "rain_quit");
        const bool roundtrip = Has(args, "rain_roundtrip");
        const bool freeze = Has(args, "rain_freeze");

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

            if (Has(args, "rain_pos"))
            {
                glm::vec3 pos(0.0f);
                if (sscanf_s(args["rain_pos"][0].c_str(), "%f,%f,%f", &pos.x, &pos.y, &pos.z) == 3)
                {
                    if (Has(args, "rain_move") && frame >= 60)
                    {
                        // Move along the horizontal camera forward from frame 60 on.
                        const float speed = static_cast<float>(std::atof(args["rain_move"][0].c_str()));
                        const double secs = (frame - 60) / 60.0;
                        const glm::vec3 f = Camera::rotation;
                        glm::vec3 fwd = MathHelper::GetForwardVector(f);
                        fwd.y = 0.0f;
                        if (glm::length(fwd) > 1e-4f)
                            fwd = glm::normalize(fwd);
                        pos += fwd * speed * static_cast<float>(secs);
                    }
                    Player::Instance->Teleport(pos);
                }
            }
            else if (Has(args, "rain_move") && frame >= 60)
            {
                // Without rain_pos: start from the player's position at frame 60,
                // then move along the horizontal camera forward.
                static glm::vec3 moveStart(0.0f);
                if (frame == 60)
                    moveStart = Player::Instance->Position;
                const float speed = static_cast<float>(std::atof(args["rain_move"][0].c_str()));
                const double secs = (frame - 60) / 60.0;
                const glm::vec3 f = Camera::rotation;
                glm::vec3 fwd = MathHelper::GetForwardVector(f);
                fwd.y = 0.0f;
                if (glm::length(fwd) > 1e-4f)
                    fwd = glm::normalize(fwd);
                Player::Instance->Teleport(moveStart + fwd * speed * static_cast<float>(secs));
            }
            if (Has(args, "rain_rot"))
            {
                glm::vec3 rot(0.0f);
                if (sscanf_s(args["rain_rot"][0].c_str(), "%f,%f", &rot.x, &rot.y) == 2)
                    Player::Instance->cameraRotation = rot;
            }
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

        // Frame wait: screenshot and one stats line.
        if (frame == wait)
        {
            Screenshot::Request(file);
            const glm::vec3 cam = Camera::position;
            const glm::vec3 rot = Camera::rotation;
            Logger::Log("rain_look: shot " + file
                + " look " + look
                + " near " + std::to_string(rain->stats.nearDrops.load())
                + " bokeh " + std::to_string(rain->stats.bokehDrops.load())
                + " instances " + std::to_string(rain->stats.instances.load())
                + " known " + std::to_string(rain->Cover().KnownCount()) + "/" + std::to_string(RainCover::N * RainCover::N)
                + " traces " + std::to_string(rain->Cover().TracesLastFrame())
                + " outdoor " + std::to_string(rain->OutdoorFactor())
                + " update_ms " + std::to_string(rain->stats.updateMs.load())
                + " prefinalize_ms " + std::to_string(rain->stats.preFinalizeMs.load())
                + " rad_mean " + std::to_string(rain->stats.radLumMean.load())
                + " rad_max " + std::to_string(rain->stats.radLumMax.load())
                + " alpha_mean " + std::to_string(rain->stats.alphaMean.load())
                + " width_px " + std::to_string(rain->stats.widthPxMean.load())
                + " length_px " + std::to_string(rain->stats.lengthPxMean.load())
                + " cam " + std::to_string(cam.x) + "," + std::to_string(cam.y) + "," + std::to_string(cam.z)
                + " rot " + std::to_string(rot.x) + "," + std::to_string(rot.y) + "," + std::to_string(rot.z));
            // Cover samples along +x from the camera, for checks.
            std::string dg = "rain_diag:";
            for (int dx = -10; dx <= 10; dx += 2)
            {
                const glm::vec2 hh = rain->Cover().ToRainSpace(cam + glm::vec3(static_cast<float>(dx), 0.0f, 0.0f));
                const RainCoverSample* sm = rain->Cover().Find(static_cast<int32_t>(std::floor(hh.x / RainCover::CELL)),
                                                               static_cast<int32_t>(std::floor(hh.y / RainCover::CELL)));
                dg += " [" + std::to_string(dx) + ": " + (sm ? std::to_string(sm->flags) + " y" + std::to_string(sm->landY) : std::string("unknown")) + "]";
            }
            Logger::Log(dg + " slope " + std::to_string(rain->Cover().Slope().x) + "," + std::to_string(rain->Cover().Slope().y));
        }

        if (quitAtEnd && frame == wait + 20)
        {
            SDL_Event quit{};
            quit.type = SDL_QUIT;
            SDL_PushEvent(&quit);
        }
    }
}
