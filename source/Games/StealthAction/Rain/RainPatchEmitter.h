// RainPatchEmitter - far splash patches (RAIN_DESIGN.md 8.4): where single splashes thin out, upright strips of
// many tiny impacts (rain_patches.png) stand on open, level, hard ground and carry on their brightness per m^2.

#pragma once

#include "RainDrawCommand.h"

#include <Particle/ParticleEmitter.h>

#include <glm/glm.hpp>
#include <string>
#include <vector>

class RainSystem;

class RainPatchEmitter : public ParticleEmitter
{
public:
    explicit RainPatchEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: patch spots -> records, publish
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published records
    void FinalizeFrameData() override;
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override;
    float GetDistanceToCamera() override;                  // drawn before the splashes and the drops

    void SetLook(const std::string& look);                 // sets the atlas to the look's rain_patches.png
    bool TextureReady() const;

private:
    // What the cover says about one patch spot. Static ground never changes, so an open spot stays open.
    struct Spot
    {
        int32_t gx = 0, gz = 0;   // the spot this slot holds
        bool read = false;
        int grid = 0;             // the cover grid it was read from
        glm::vec3 point;          // on the ground, at the spot's centre
        glm::vec3 normal;
        float knownAt = 0.0f;     // cover time, newest of its cells
        float retryAt = 0.0f;     // closed spots are looked at again from here
        uint8_t surface = 0;
        bool open = false;
    };

    struct Record
    {
        glm::vec3 base;           // on the ground
        glm::vec3 radiance;       // lit, before fog
        float alpha = 0.0f;       // all fades applied
        uint8_t frame = 0;        // of the looping atlas row
        bool mirrored = false;
    };

    const Spot* SpotAt(int32_t gx, int32_t gz);   // nullptr = not open
    // Look test: the ground under each patch's ends, and open air above it.
    void CheckFloating(const std::vector<Record>& records) const;

    RainSystem* owner = nullptr;
    std::string texture;
    std::string look;

    static constexpr int kSpotWrap = 128;   // spots a side: more than the patches' reach both ways
    std::vector<Spot> spots = std::vector<Spot>(kSpotWrap * kSpotWrap);   // torus around the camera, like the cover
    std::vector<float> blockRates;          // landing rate per block of spots this frame (< 0: not yet)
    int rereads = 0;              // spots of a replaced cover grid still to be read again this frame
    float drawRadius = 0.0f;      // the drawn outer edge falls back no faster than a set rate

    std::vector<Record> building;    // filled by Update on the game thread
    std::vector<Record> published;   // read by PreFinalize under particlesMutex
    std::vector<Record> scratch;     // PreFinalize swaps it with published, so the records are never copied
    std::vector<InstanceData> instances;
    float updateMs = 0.0f;

    RainDrawCommand patchCommand;
};
