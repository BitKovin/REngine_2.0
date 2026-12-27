// RainLayerEmitter - the second distant rain method (RAIN_DESIGN.md 6.2, distantMode 1): rings around the camera, one
// per slab of distance, with the same nested streak textures and density model as the sheets. One draw that fills the
// screen adds them up per pixel; cover is per pixel too, read from the mid and coarse cover cascades.

#pragma once

#include "RainCover.h"
#include "RainDrawCommand.h"

#include <Particle/ParticleEmitter.h>

#include <bgfx/bgfx.h>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class RainSystem;

// The full-screen draw and the one that completes it in front of characters: rain_layers.sh's textures and uniforms.
class RainLayerDrawCommand : public RainDrawCommand
{
public:
    static constexpr int kMaxRings = 16;   // rain_layers.sh MAX_RINGS

    // rain_layers.sh u_rainRings.
    struct Ring
    {
        float radius = 0.0f;               // m, 0 = this ring is not drawn
        float step = 1.0f;                 // rad between two segments
        float perTileWidth = 1.0f;         // 1 / m of one streak texture variant across
        float perTileHeight = 1.0f;        // 1 / m of one texture in height
        float streaks = 0.0f;              // optical depth of its streaks at density sheet 1, 0 = haze only
        float haze = 0.0f;                 // and of its haze
        float coarse = 0.0f;               // 1 = cover from the coarse cascade
        float hazeLight = 1.0f;            // brightness of the haze, x the light in it
    };

    bool Visible = false;
    std::array<Ring, kMaxRings> Rings{};
    int RingCount = 0;
    bgfx::TextureHandle Cover = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle Light = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle Noise = BGFX_INVALID_HANDLE;
    glm::vec4 CoverParams = glm::vec4(0.0f);   // xy = cover slope, z = cover time, w = cell fade (s)
    float LayerAlpha = 1.0f;               // scales the three density levels' alphas
    float PerTexAlpha = 1.0f;              // 1 / mean alpha of density level 0
    float Streaks = 1.0f;                  // share of the streak columns that hold a streak
    float Fall = 0.0f;                     // texture heights fallen, wrapped
    glm::vec4 Veil = glm::vec4(0.0f);      // xz = drift, y = fall of the haze's shafts (m), w = their contrast, 0..1

    void DrawForward(const mat4& view, const mat4& projection) override;

protected:
    void Bind(Shader& shader) const override;

private:
    // What stands closer than the rain and is not in the depth texture the shaders read: characters.
    bool FindCloser(float from, const mat4& view, const mat4& projection, glm::ivec4& area) const;
    void MarkCloser(const mat4& turn, const mat4& projection, const glm::ivec4& area) const;
    void DrawRings(const mat4& turn, const mat4& projection, const glm::ivec4& area) const;
};

// The cover as the layer shader reads it: an RG32F texture, the mid cascade in its left half and the coarse one in its
// right half, both on the cascades' torus. Upper half: landing height and the cover time each cell became known. Lower
// half: the height over which a cell and its neighbours are all open, and the one under which they are all closed, so
// most pixels need no more than that. Only the span of each row that changed is uploaded.
class RainCoverImage
{
public:
    static constexpr int SIZE = 64;
    static_assert(SIZE == RainCover::MID_N && SIZE == RainCover::COARSE_N, "one texel per cascade slot");

    void Sync(const RainCover& cover);                // game thread: copies what changed, at most every kPeriod s
    int Upload(bgfx::TextureHandle texture);          // main thread: returns the bytes uploaded
    bool Synced() const { return synced; }

private:
    static constexpr float kPeriod = 0.05f;           // s: a movable's cover changes this late at most
    static constexpr float kSoftGround = 0.4f;        // m, rain_layers.sh SOFT_GROUND

    struct Span { int first = 2 * SIZE, last = -1; }; // the changed texels of one row

    void SyncCascade(const RainCover& cover, bool coarse, bool all);
    void Write(int x, int z, const glm::vec2& value);

    std::vector<glm::vec2> texels = std::vector<glm::vec2>(static_cast<size_t>(4 * SIZE * SIZE));
    std::array<Span, 2 * SIZE> dirty{};
    int version[2] = { -1, -1 };                      // RainCover::SmallVersion each cascade was copied at
    bool fading[2] = { false, false };                // it holds cells that still fade in: their bounds will change
    int generation = -1;
    int turn = 0;
    float syncedAt = 0.0f;
    bool synced = false;                              // false: the texture holds nothing of this level yet
};

class RainLayerEmitter : public ParticleEmitter
{
public:
    explicit RainLayerEmitter(RainSystem* owner);

    void Update(float dt) override { step = dt; }
    // Cover image, ring density and light, next to the drops' jobs.
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>& jobs) override;
    void PreFinalize() override {}
    void FinalizeFrameData() override;                     // uploads, commit to the draw command
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&command); }

    void SetLook(const std::string& look);                 // the same three density textures the sheets use, in one
    bool TextureReady() const;

    // Behind the near drops and splashes, like the sheets (RAIN_DESIGN.md 4 "Draw order").
    float GetDistanceToCamera() override { return 2.0f; }

private:
    static constexpr int kMaxRings = RainLayerDrawCommand::kMaxRings;
    static constexpr int kDirections = 64;                 // light and density samples around a ring, a power of two

    // Light and density around one ring, one row of the light texture.
    struct LightRow
    {
        std::array<uint16_t, kDirections * 4> texels{};    // half floats: rgb = light with the level's fog, a = density
        glm::vec3 at = glm::vec3(0.0f);                    // the camera when it was sampled
        float density = 0.0f;                              // mean of the density
        int unknown = 0;                                   // look test: directions whose column the cover does not know
        bool valid = false;
        bool dirty = false;
    };

    void Simulate(float dt);
    void BuildRing(int ring, float radius, float slabEnd, float fade);
    void SampleRow(int ring);

    RainSystem* owner = nullptr;
    float step = -1.0f;                                    // s to simulate; < 0 = no Update since the last job

    std::array<RainLayerDrawCommand::Ring, kMaxRings> rings{};   // under particlesMutex, like rows and cover
    int ringCount = 0;
    std::array<LightRow, kMaxRings> rows{};
    RainCoverImage cover;
    std::array<float, kMaxRings> ringFade{};               // a ring fades in once its cascade knows that far
    float rowCredit = 0.0f;                                // rows due to be sampled again
    int nextRow = 0;

    std::string texture;
    RainLayerDrawCommand command;
};
