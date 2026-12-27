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

    void Update(float dt) override { step = dt; }
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>& jobs) override;   // patch spots -> records, next to the drops
    void PreFinalize() override;                           // build instances from the published records
    void FinalizeFrameData() override;
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override;
    float GetDistanceToCamera() override;                  // drawn before the splashes and the drops

    void SetLook(const std::string& look);                 // sets the atlas to the look's rain_patches.png
    bool TextureReady() const;

private:
    // What all patches of one frame share.
    struct Frame;

    void Simulate(float dt);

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
        float size = 1.0f;        // x the quad's near size
        uint8_t frame = 0;        // of the looping atlas row
        uint8_t row = 0;
        bool mirrored = false;
    };

    const Spot* SpotAt(int32_t gx, int32_t gz);   // nullptr = not open
    // One row of spots, dx rows of `reach` from the camera's: out to where the fine cover ends ...
    void AddFineSpots(const Frame& f, int reach, int dx);
    void AddCoarseSpots(const Frame& f, int reach, int dx);   // ... and from there on, on the coarse cover
    // One spot's two patches: strength and size as they should show, jitter in m around the point.
    void AddPatches(const Frame& f, const glm::vec3& point, const glm::vec3& normal, uint8_t surface,
                    const glm::vec3& radiance, uint32_t seed, float strength, float size, float jitter);
    // Look test: the ground under each patch's ends, and open air above it.
    void CheckFloating(const std::vector<Record>& records) const;

    RainSystem* owner = nullptr;
    float step = -1.0f;            // s this frame's job has to simulate; < 0 = no Update since the last one
    std::string texture;
    std::string look;

    static constexpr int kSpotWrap = 128;   // spots a side: more than the patches' reach both ways
    std::vector<Spot> spots = std::vector<Spot>(kSpotWrap * kSpotWrap);   // torus around the camera, like the cover
    std::vector<float> blockRates;          // landing rate per block of spots of this row (< 0: not yet)
    int32_t ratesX = 0;                     // the row of blocks they are for
    int rereads = 0;              // spots of a replaced cover grid still to be read again this frame
    float fineRadius = 0.0f;      // where the fine spots end and where all patches end; both fall back no faster than a
    float endRadius = 0.0f;       // set rate

    // The rebuild under way: a share of the rows each frame.
    struct Pass
    {
        int row = 0;                          // the next one
        float owed = 0.0f;                    // rows this frame has to do
        glm::vec2 camH = glm::vec2(0.0f);     // the camera in rain space when it began
    };
    Pass pass;
    std::vector<Record> building;    // the pass's patches so far
    std::vector<Record> drawn;       // the last whole pass's
    bool changed = false;            // `drawn` is new since the command got its instances
    std::vector<InstanceData> instances;
    float updateMs = 0.0f;

    RainDrawCommand patchCommand;
};
