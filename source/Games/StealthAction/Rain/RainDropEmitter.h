// RainDropEmitter - bands D (near streaks) and B (bokeh drops), RAIN_DESIGN.md 6.1.
// Builds its own instances and owns its own draw command, like RibbonEmitter does, so the generic
// per-particle path (forced lighting / BSP cull) never runs for rain.

#pragma once

#include <Particle/ParticleEmitter.h>

#include "RainCover.h"

#include <glm/glm.hpp>
#include <vector>
#include <string>

class RainSystem;

struct RainDrop
{
    glm::vec3 head;        // leading end (the drop), world
    glm::vec3 axis;        // unit motion direction
    float length = 0.0f;   // m
    float coreWidth = 0.0f;    // m, physical x art (band D) or the bokeh width (band B)
    float alpha = 0.0f;
    glm::vec3 radiance;    // lit, before fog
    uint8_t tile = 0;      // 0..6
    uint8_t band = 0;      // 0 = near (D), 1 = bokeh (B)
};

// Camera height over rain time: the drop slab is tied to the camera height at the cycle's start,
// so moving the camera does not drag the rain with it.
class CameraHeightHistory
{
public:
    void Reset(double t, float y);
    void Push(double t, float y);
    float At(double t) const;    // linear between samples; older -> oldest, newer -> newest

private:
    static constexpr int CAP = 256;   // 12 s at one sample per 0.05 s, plus slack
    double times[CAP] = {};
    float ys[CAP] = {};
    int head = 0;
    int count = 0;
    double lastPush = -1e18;
    int idx(int i) const { return (head + i) % CAP; }
};

class RainDropEmitter : public ParticleEmitter
{
public:
    explicit RainDropEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: simulate, publish drops
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published drops
    void FinalizeFrameData() override;                     // texture + commit to rainCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&rainCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's rain_streaks.png

private:
    // One band's slot loop (RAIN_DESIGN.md 6.1 / spec 7.2).
    void SimulateBand(uint8_t band, float dt);

    RainSystem* owner = nullptr;

    std::vector<RainDrop> building;     // filled by Update on the game thread
    std::vector<RainDrop> published;    // read by PreFinalize under particlesMutex
    std::vector<InstanceData> instances;

    ParticleDrawCommand rainCommand;    // ParticleEmitter::drawCommand is private; we own ours

    CameraHeightHistory history;
    glm::vec3 lastCamPos = glm::vec3(0.0f);
    bool hasLastCamPos = false;
};
