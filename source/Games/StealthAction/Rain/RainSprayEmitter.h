// RainSprayEmitter - ground spray (RAIN_DESIGN.md 8.3): some of the near drops that land on hard ground throw up a
// small puff of water that rises, spreads and falls apart. Stateless: a puff is a near landing younger than its life.

#pragma once

#include "RainDrawCommand.h"
#include "RainDropEmitter.h"   // RainLanding

#include <Particle/ParticleEmitter.h>

#include <glm/glm.hpp>
#include <string>
#include <vector>

class RainSystem;

class RainSprayEmitter : public ParticleEmitter
{
public:
    explicit RainSprayEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: landings -> puffs, publish
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published puffs
    void FinalizeFrameData() override;
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override;

    void SetLook(const std::string& look);                 // sets the droplet atlas to the look's rain_splashes.png
    bool TextureReady() const;

private:
    struct Puff
    {
        glm::vec3 ground;      // the landing point the puff jumps from
        glm::vec3 drift;       // sideways movement since the landing, m
        glm::vec3 radiance;    // lit, before fog
        float width = 0.0f;    // m, at this age
        float rise = 0.0f;     // m, how far it has lifted off the ground
        float alpha = 0.0f;    // all fades applied
        uint32_t seed = 0;     // places the droplet groups
        uint8_t col = 0;       // droplet atlas frame
        uint8_t wisp = 0;      // tile of rain_mist.png
    };

    // Look test: the ground under each puff's edges, and open air above it.
    void CheckFloating(const std::vector<Puff>& puffs) const;

    RainSystem* owner = nullptr;
    std::string dropletTexture;

    std::vector<RainLanding> landings;
    std::vector<Puff> building;    // filled by Update on the game thread
    std::vector<Puff> published;   // read by PreFinalize under particlesMutex
    std::vector<Puff> scratch;     // PreFinalize swaps it with published, so the puffs are never copied
    std::vector<InstanceData> dropletInstances;
    std::vector<InstanceData> wispInstances;
    float updateMs = 0.0f;

    RainDrawCommand dropletCommand;
    RainDrawCommand wispCommand;
};
