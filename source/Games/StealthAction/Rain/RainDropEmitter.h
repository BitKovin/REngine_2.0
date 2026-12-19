// RainDropEmitter - bands D (near streaks) and B (bokeh drops), RAIN_DESIGN.md 6.1.
// Builds its own instances and owns its own draw command, like RibbonEmitter does, so the generic
// per-particle path (forced lighting / BSP cull) never runs for rain.

#pragma once

#include <Particle/ParticleEmitter.h>

#include "RainCover.h"

#include <glm/glm.hpp>
#include <unordered_map>
#include <vector>
#include <string>

class RainSystem;

struct RainLanding            // one near drop that has landed and is still within its splash life
{
    glm::vec3 point;          // splash position on the surface (spread within the cell's free radius)
    glm::vec3 normal;         // surface normal of the sample
    float age;                // s since landing
    float diameter;           // drop diameter, mm
    uint32_t seed;            // the drop's per-cycle seed (cs), for variant / rotation picks
    uint8_t surface;          // RainSurface of the sample
    float fade = 1.0f;        // distance cross-fade; the mid ring fades at both ring edges, near landings do not
    bool mid = false;         // true = a mid-ring slot (RAIN_DESIGN.md 8.2 "Mid"), not a landed drop
};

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
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

    const std::vector<RainLanding>& Landings() const { return landings; }   // valid after Update, same thread

private:
    // One band's slot loop (RAIN_DESIGN.md 6.1 / spec 7.2).
    void SimulateBand(uint8_t band);
    void SimulateMidRing();   // stateless splash slots of the mid ring (RAIN_DESIGN.md 8.2 "Mid")
    float FreeRadiusOf(const RainCover& cover, int32_t ix, int32_t iz);   // FreeRadius, memoised per cell for this frame
    void CheckFloatingEnd(const RainCoverSample& smp, const glm::vec3& end, float yBot);   // look test: ground under a drop's end?
    void ProbeFloatingEnds();   // look test: trace the drop ends collected this frame back to the ground

    // One drop end to probe: the sample is copied, because the cover slots are reused as the camera moves.
    struct FloatEnd
    {
        RainCoverSample sample;
        glm::vec3 end;
        float yBot;   // slab bottom of this drop: a steep sample below it ends the drop by design, not on a wall
    };

    RainSystem* owner = nullptr;

    std::vector<RainDrop> building;     // filled by Update on the game thread
    std::vector<RainDrop> published;    // read by PreFinalize under particlesMutex
    std::vector<RainDrop> scratch;      // PreFinalize swaps it with published, so the drops are never copied
    std::vector<RainLanding> landings;  // band-0 landings of this Update, read by RainSplashEmitter
    std::unordered_map<uint64_t, float> freeRadius;   // splash spread radius per cell, cleared each Update
    std::vector<FloatEnd> floatEnds;   // drop ends the look test probes, cleared each Update
    std::vector<float> steepGaps;      // distance of the steep drop ends from their wall plane (m), look test
    std::vector<InstanceData> instances;

    ParticleDrawCommand rainCommand;    // ParticleEmitter::drawCommand is private; we own ours

    CameraHeightHistory history;
    glm::vec3 lastCamPos = glm::vec3(0.0f);
    bool hasLastCamPos = false;
};
