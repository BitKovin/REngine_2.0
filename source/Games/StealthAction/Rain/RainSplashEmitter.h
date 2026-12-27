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
    // A puff on soft ground: life (s) and size, x a crown's. The far patches match its strength.
    static constexpr float kPuffLife = 0.2f;
    static constexpr float kPuffSize = 1.2f;

    explicit RainSplashEmitter(RainSystem* owner);

    // Appends the quads of one splash as it looks now. The drop emitter calls it when a landing's block has its turn.
    void Build(const RainLanding& landing, std::vector<InstanceData>& out) const;

    void Update(float dt) override;
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // gathers the visible blocks' splashes
    void FinalizeFrameData() override;                     // texture + commit to splashCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&splashCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's rain_splashes.png
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

private:
    // Look test: trace every splash back to the surface it claims to land on.
    void CheckFloating() const;

    RainSystem* owner = nullptr;

    std::vector<InstanceData> instances;

    RainDrawCommand splashCommand;     // ParticleEmitter::drawCommand is private; we own ours
};
