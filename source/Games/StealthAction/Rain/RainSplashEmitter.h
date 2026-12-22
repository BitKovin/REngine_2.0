// RainSplashEmitter - near splashes, splats, soft puffs and ripples (RAIN_DESIGN.md 8, phase 2a).
// Reads the drop emitter's landings, turns them into atlas quads on rain_splashes.png, same pattern as RainDropEmitter.

#pragma once

#include <Particle/ParticleEmitter.h>
#include "RainDrawCommand.h"

#include "RainDropEmitter.h"   // RainLanding

#include <glm/glm.hpp>
#include <vector>
#include <string>

class RainSystem;

class RainSplashEmitter : public ParticleEmitter
{
public:
    explicit RainSplashEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: landings -> splash records, publish
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published records
    void FinalizeFrameData() override;                     // texture + commit to splashCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&splashCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's rain_splashes.png
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

private:
    // One atlas quad, fully resolved in Update (age, side, alpha, cell) - PreFinalize only places it.
    struct SplashRecord
    {
        glm::vec3 point;
        glm::vec3 normal;
        glm::vec3 radiance;    // lit, before fog
        float side = 0.0f;     // m
        float alpha = 0.0f;    // final, visibility and life fade applied
        float angle = 0.0f;    // flat quads: rotation around the normal, rad
        bool flat = false;
        bool mid = false;      // from a mid-ring slot instead of a landed drop (RAIN_DESIGN.md 8.2 "Mid")
        uint8_t row = 0;
        uint8_t col = 0;       // flipbook frame or variant
    };

    // Look test: trace every record published this frame back to the surface it claims to land on.
    void CheckFloating(const std::vector<SplashRecord>& records) const;

    RainSystem* owner = nullptr;

    std::vector<SplashRecord> building;    // filled by Update on the game thread
    std::vector<SplashRecord> published;   // read by PreFinalize under particlesMutex
    std::vector<SplashRecord> scratch;     // PreFinalize swaps it with published, so the records are never copied
    std::vector<InstanceData> instances;

    RainDrawCommand splashCommand;     // ParticleEmitter::drawCommand is private; we own ours
};
