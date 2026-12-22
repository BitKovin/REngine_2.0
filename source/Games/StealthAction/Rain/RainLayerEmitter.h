// RainLayerEmitter - the second distant rain method (RAIN_DESIGN.md 6.2, distantMode 1): rings of quads around
// the camera, one ring per slab of distance, textured with the same nested streak textures and density model as
// the sheets. Cover is per pixel: the shader reads the mid and coarse cover cascades from two small textures.

#pragma once

#include "RainCover.h"
#include "RainDrawCommand.h"

#include <Particle/ParticleEmitter.h>

#include <bgfx/bgfx.h>
#include <glm/glm.hpp>
#include <array>
#include <vector>
#include <string>

class RainSystem;

// The rain's draw, plus the textures and uniforms fs_rain_layer reads on top.
class RainLayerDrawCommand : public RainDrawCommand
{
public:
    static constexpr int kMaxRings = 16;   // fs_rain_layer.sc u_rainRings

    Texture* TextureE2 = nullptr;      // the extra streaks of density levels 1 and 2 (ResolvedTexture is level 0)
    Texture* TextureE3 = nullptr;
    bgfx::TextureHandle CoverMid = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle CoverCoarse = BGFX_INVALID_HANDLE;
    glm::vec4 CoverParams = glm::vec4(0.0f);   // xy = cover slope, z = cover time, w = cell fade (s)
    float LayerAlpha = 1.0f;           // scales the three density levels' alphas
    float Haze = 0.0f;                 // alpha of the even veil per unit of rho
    // Per ring: x = angle between two segments, y = 1 / tan of it, z = 1 for the coarse cover cascade.
    std::array<glm::vec4, kMaxRings> Rings{};

protected:
    void Bind(Shader& shader) const override;
};

// One cover cascade as the layer shader reads it: an R32F texture of SIZE x 2 SIZE texels on the cascade's torus,
// the first SIZE rows the landing height of each cell, the next SIZE rows the cover time it became known. Only
// the span of each row that changed is uploaded.
class RainCoverImage
{
public:
    static constexpr int SIZE = 64;
    static_assert(SIZE == RainCover::MID_N && SIZE == RainCover::COARSE_N, "one texel per cascade slot");

    void Sync(const RainCover& cover, bool coarse);   // game thread: copy the slots, remember what changed
    int Upload(bgfx::TextureHandle texture);          // main thread: returns the bytes uploaded
    bool Synced() const { return synced; }

private:
    struct Span { int first = SIZE, last = -1; };   // the changed texels of one row

    std::array<float, SIZE * SIZE * 2> texels{};
    std::array<Span, SIZE> dirty{};
    bool synced = false;   // false: the first Sync marks everything, the texture holds nothing of this level yet
};

class RainLayerEmitter : public ParticleEmitter
{
public:
    explicit RainLayerEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: cover images, segment density and light
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances of the segments in view
    void FinalizeFrameData() override;                     // textures, cover upload, commit to the draw command
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&command); }

    void SetLook(const std::string& look);                 // the same three density textures the sheets use

    // Behind the near drops and splashes, like the sheets (RAIN_DESIGN.md 4 "Draw order").
    float GetDistanceToCamera() override { return 2.0f; }

private:
    static constexpr int kMaxRings = RainLayerDrawCommand::kMaxRings;

    // One ring segment: everything that does not depend on the camera of the drawn frame.
    struct Segment
    {
        glm::vec2 dir;          // rain-space direction from the camera to the segment's centre
        int index = 0;          // around the ring: its direction is index * step
        int ring = 0;
        float step = 0.0f;      // rad between two segments of the ring
        float radius = 0.0f;    // m, the ring's radius
        float halfWidth = 0.0f; // m, the quad reaches the neighbours' centres
        bool coarse = false;    // cover from the coarse cascade
        float tileWidth = 1.0f; // m of one streak texture variant across
        float tileHeight = 1.0f;    // m of world height of one texture
        float rho = 0.0f;       // coverage relative to the d1 texture's mean alpha
        float uPhase = 0.0f;    // hashed, in variant widths
        float vPhase = 0.0f;    // fall scroll and hashed phase, wrapped
        glm::vec3 radiance;     // lit, before fog
    };

    void Simulate();
    void BuildRing(int ring, float radius, float slabEnd, float fade);

    RainSystem* owner = nullptr;

    std::vector<Segment> building;    // filled by Update on the game thread
    std::vector<Segment> published;   // read by PreFinalize under particlesMutex
    std::vector<Segment> scratch;     // PreFinalize swaps it with published
    std::vector<InstanceData> instances;
    std::array<glm::vec4, kMaxRings> ringParams{};   // the drawn rings' RainLayerDrawCommand::Rings
    std::array<float, kMaxRings> ringFade{};   // a ring fades in once its cascade knows that far
    RainCoverImage midImage, coarseImage;

    std::string textureD1, textureE2, textureE3;
    RainLayerDrawCommand command;
};
