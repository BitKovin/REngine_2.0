#include "RainLayerEmitter.h"
#include "RainSystem.h"
#include "RainCardEmitter.h"
#include "RainLighting.h"
#include "RainDensity.h"
#include "RainSprite.h"
#include "RainSky.h"

#include <Camera.h>
#include <AssetRegistry.h>
#include <BgfxStateManager.h>
#include <Shader.hpp>
#include <Renderer/Renderer.h>
#include <DrawCommands/StaticMeshDrawCommand.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    // Rings grow by this factor from the hand-over zone out to kSlabEnd; the shader's soft depth range is the
    // same share of the distance (rain_layers.sh RING_SPAN).
    constexpr float kRingRatio = 1.4f;
    constexpr int   kHazeRings = 3;             // rings inside the near range: haze only, the drops are drawn singly
    constexpr float kFarGrowth = 0.7f;          // streak size grows with distance to this power
    constexpr float kSlabEnd = 200.0f;          // m, the rain the outermost ring stands for ends here
    constexpr float kTilesPerSegment = 0.9f;    // segment spacing, in texture variant widths
    constexpr int   kMinSegments = 36;          // enough for the tangents rain_layers.sh takes them for
    constexpr int   kGainSamples = 4;           // distance strength averaged over a ring's slab

    // Cover margins, as for the sheets: a ring draws only this far inside its cascade's known radius.
    constexpr float kMarginMid = 4.0f;
    constexpr float kMarginCoarse = 16.0f;
    // Rings out to here read the mid cascade: its full known radius less two margins.
    constexpr float kMidCascadeReach = (RainCover::MID_N * 0.5f - 1.0f) * RainCover::MID_CELL - 1.5f * kMarginMid;

    // The haze is as dense as the rain drawn at this visibility: how strongly the streaks show is another matter.
    constexpr float kHazeVisibility = 0.36f;
    constexpr float kHazeLight = 0.5f;          // brightness of the haze, x the light in it
    // Its density up to kHazeFrom metres and from kHazeTo on: at one density for every distance it would be seen on the
    // horizon only, or hide it.
    constexpr float kHazeClose = 8.0f;
    constexpr float kHazeFar = 0.3f;
    constexpr float kHazeFrom = 25.0f;
    constexpr float kHazeTo = 70.0f;

    // Height of the rings around the camera (m, rain_layers.sh TOP_TO, DEEPEST). Far rings are lit halfway up to the top.
    constexpr float kRainAbove = 25.0f;
    constexpr float kRainBelow = 50.0f;
    // What stands in front of the surface the depth texture knows: drawn ring by ring, each a polygon of this many sides.
    constexpr uint32_t kCloserMark = 0x55;      // stencil mark
    constexpr uint32_t kStencilKeep = BGFX_STENCIL_FUNC_REF(kCloserMark) | BGFX_STENCIL_FUNC_RMASK(0xFF) | BGFX_STENCIL_OP_FAIL_S_KEEP
                                      | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_KEEP;
    constexpr int kRingSides = 24;
    constexpr int kAreaMargin = 2;              // px around them

    // Light and density of a ring are sampled again this often (s), or once the camera moved kRowMove m at once.
    constexpr float kRowPeriod = 1.0f / 30.0f;
    constexpr float kRowMove = 1.0f;

    constexpr float kBlocked = 1.0e9f;          // cover texel of a column no rain reaches (unknown, ceiling)
    constexpr float kOpen = -1.0e9f;            // cover texel of a column without any surface

    // The haze's shafts (rain_layers.sh VEIL_WIDTH, VEIL_HEIGHT, VEIL_REPEAT). Wide rings use double the width.
    constexpr double kVeilWidth = 5.0;          // m
    constexpr double kVeilHeight = 20.0;        // m
    constexpr int    kVeilRepeat = 256;         // cells
    constexpr float  kVeilContrast = 2.5f;      // x the gustiness, at most 1
    constexpr double kVeilFall = 0.15;          // x the drops' fall: the shafts mostly drift, only the drops in them race

    // The next draw's part of the picture: x, y, width, height in px.
    void SetArea(const glm::ivec4& area)
    {
        bgfx::setScissor(static_cast<uint16_t>(area.x), static_cast<uint16_t>(area.y), static_cast<uint16_t>(area.z),
                         static_cast<uint16_t>(area.w));
    }

    // The quad that fills the view, `depth` m in front of the camera and relative to it.
    InstanceData ScreenQuad(const mat4& turn, const mat4& projection, float depth)
    {
        const mat4 viewProjection = projection * turn;
        const mat4 inverse = glm::inverse(viewProjection);
        const auto corner = [&](float x, float y)
        {
            glm::vec4 p = inverse * glm::vec4(x, y, 0.5f, 1.0f);
            p /= p.w;
            return glm::vec3(p) * (depth / (viewProjection * p).w);
        };
        const glm::vec3 left = corner(-1.0f, -1.0f), right = corner(1.0f, -1.0f), top = corner(-1.0f, 1.0f);
        InstanceData quad;
        quad.model[0] = glm::vec4(right - left, 0.0f);
        quad.model[1] = glm::vec4(top - left, 0.0f);
        quad.model[2] = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
        quad.model[3] = glm::vec4(0.5f * (right + top), 1.0f);
        quad.UvPositionAndScale = glm::vec4(0.0f);
        quad.Color = glm::vec4(1.0f);
        return quad;
    }

    // Program-lifetime textures, shared by every level's emitter; bgfx frees them at shutdown.
    bgfx::TextureHandle CoverTexture()
    {
        static const bgfx::TextureHandle handle =
            bgfx::createTexture2D(RainCoverImage::SIZE * 2, RainCoverImage::SIZE * 2, false, 1, bgfx::TextureFormat::RG32F,
                                  BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
        return handle;
    }

    bgfx::TextureHandle LightTexture(int directions)
    {
        static const bgfx::TextureHandle handle =
            bgfx::createTexture2D(static_cast<uint16_t>(directions), RainLayerDrawCommand::kMaxRings, false, 1,
                                  bgfx::TextureFormat::RGBA16F, BGFX_SAMPLER_V_CLAMP);
        return handle;
    }

    // Random values; g holds r of the next level up, which rain_layers.sh finds 37 texels across and 239 down.
    bgfx::TextureHandle NoiseTexture()
    {
        static const bgfx::TextureHandle handle = []
        {
            const auto value = [](int x, int y)
            {
                return static_cast<uint8_t>(RainHash::Hash(RainHash::Cell(x & (kVeilRepeat - 1), y & (kVeilRepeat - 1)),
                                                           0x5645494Cu) >> 24);   // "VEIL"
            };
            const bgfx::Memory* texels = bgfx::alloc(kVeilRepeat * kVeilRepeat * 2);
            for (int y = 0; y < kVeilRepeat; ++y)
                for (int x = 0; x < kVeilRepeat; ++x)
                {
                    texels->data[(y * kVeilRepeat + x) * 2] = value(x, y);
                    texels->data[(y * kVeilRepeat + x) * 2 + 1] = value(x + 37, y + 239);
                }
            return bgfx::createTexture2D(kVeilRepeat, kVeilRepeat, false, 1, bgfx::TextureFormat::RG8, BGFX_SAMPLER_NONE, texels);
        }();
        return handle;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Draw command and cover image
// ---------------------------------------------------------------------------------------------------------------

void RainLayerDrawCommand::DrawForward(const mat4& view, const mat4& projection)
{
    const auto closest = std::find_if(Rings.begin(), Rings.end(), [](const Ring& r) { return r.radius > 0.0f; });
    if (!Visible || closest == Rings.end())
        return;

    // Everything is drawn relative to the camera: in large world coordinates the rays would tremble. The quad that fills the
    // view stands just in front of the closest ring, so the depth test skips the pixels of whatever is closer: at the corners
    // of the view and along rain that leans towards the camera a ring is closest.
    const mat4 turn = mat4(mat3(view));
    const float corner = glm::length(glm::vec3((1.0f + std::abs(projection[2][0])) / projection[0][0],
                                               (1.0f + std::abs(projection[2][1])) / projection[1][1], 1.0f));
    const float from = 0.95f * closest->radius / (corner * std::sqrt(1.0f + CoverParams.x * CoverParams.x + CoverParams.y * CoverParams.y));

    const auto startState = BgfxStateManager::GetState();
    BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
    glm::ivec4 area;
    const bool closer = FindCloser(from, view, projection, area);
    if (closer)
    {
        RainSky::MoveToInfinity(view, projection, &area);
        MarkCloser(turn, projection, area);
        bgfx::setStencil(kStencilKeep | BGFX_STENCIL_TEST_NOTEQUAL);
    }
    const InstanceData quad = ScreenQuad(turn, projection, from);
    Draw(&quad, 1, PixelShader, turn, projection);
    if (closer)
        DrawRings(turn, projection, area);
    BgfxStateManager::SetState(startState);
}

// area = the part of the picture (x, y, width, height in px) with such things farther away than `from`. Closer ones, like
// the player's own weapon, fail the depth test of the quad that fills the view.
bool RainLayerDrawCommand::FindCloser(float from, const mat4& view, const mat4& projection, glm::ivec4& area) const
{
    const RenderCamera& camera = Renderer::CurrentCamera != nullptr ? *Renderer::CurrentCamera : Renderer::Instance->MainCamera;
    const mat4 viewProjection = projection * view;
    glm::vec2 low(1.0f), high(-1.0f);   // on the screen, -1..1
    for (const IDrawCommand* command : camera.DrawCommands.Depth)
    {
        if (command->OnlyShadows || command->IsViewmodel)
            continue;
        const auto* mesh = dynamic_cast<const StaticMeshDrawCommand*>(command);
        if (mesh == nullptr || mesh->DepthPrePass)
            continue;

        const BoundingBox& box = command->WorldBounds;
        glm::vec2 boxLow(1.0f), boxHigh(-1.0f);
        float farthest = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            const glm::vec4 p = viewProjection * glm::vec4(i & 1 ? box.Max.x : box.Min.x, i & 2 ? box.Max.y : box.Min.y,
                                                           i & 4 ? box.Max.z : box.Min.z, 1.0f);
            farthest = std::max(farthest, p.w);
            const bool behind = p.w < 0.1f;   // it reaches past the camera: anywhere on the screen
            boxLow = glm::min(boxLow, behind ? glm::vec2(-1.0f) : glm::vec2(p) / p.w);
            boxHigh = glm::max(boxHigh, behind ? glm::vec2(1.0f) : glm::vec2(p) / p.w);
        }
        if (farthest <= from)
            continue;
        low = glm::min(low, boxLow);
        high = glm::max(high, boxHigh);
    }

    const glm::vec2 size(static_cast<float>(camera.colorBuffer->width()), static_cast<float>(camera.colorBuffer->height()));
    const auto pixel = [&size](float x, float y)   // from the top left
    {
        return glm::clamp(glm::vec2(0.5f + 0.5f * x, 0.5f - 0.5f * y) * size, glm::vec2(0.0f), size);
    };
    const glm::ivec2 first = glm::max(glm::ivec2(glm::floor(pixel(low.x, high.y))) - kAreaMargin, glm::ivec2(0));
    const glm::ivec2 last = glm::min(glm::ivec2(glm::ceil(pixel(high.x, low.y))) + kAreaMargin, glm::ivec2(size));
    area = glm::ivec4(first, last - first);
    return low.x < high.x && low.y < high.y;
}

// Marks their pixels in the stencil (fs_rain_closer).
void RainLayerDrawCommand::MarkCloser(const mat4& turn, const mat4& projection, const glm::ivec4& area) const
{
    const auto startState = BgfxStateManager::GetState();
    BgfxStateManager::SetWriteRGB(false);
    BgfxStateManager::SetWriteAlpha(false);
    bgfx::setStencil(BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(kCloserMark) | BGFX_STENCIL_FUNC_RMASK(0xFF)
                     | BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_REPLACE | BGFX_STENCIL_OP_PASS_Z_KEEP);
    SetArea(area);
    const InstanceData quad = ScreenQuad(turn, projection, 1.0f);
    Draw(&quad, 1, "fs_rain_closer", turn, projection);
    BgfxStateManager::SetState(startState);
}

// The rings one by one on those pixels, as upright quads around the camera that lean with the rain, the farthest first.
void RainLayerDrawCommand::DrawRings(const mat4& turn, const mat4& projection, const glm::ivec4& area) const
{
    std::array<InstanceData, kMaxRings * kRingSides> quads;
    size_t count = 0;
    const glm::vec3 up(-CoverParams.x, 1.0f, -CoverParams.y);   // along the rain, per metre of height
    for (int ring = RingCount - 1; ring >= 0; --ring)
    {
        const float radius = Rings[ring].radius;
        if (radius <= 0.0f)
            continue;
        const float width = 2.0f * radius * std::tan(glm::pi<float>() / kRingSides);
        for (int i = 0; i < kRingSides; ++i)
        {
            const float angle = glm::two_pi<float>() * static_cast<float>(i) / kRingSides;
            const glm::vec3 out(std::cos(angle), 0.0f, std::sin(angle));
            InstanceData& quad = quads[count++];
            quad.model[0] = glm::vec4(-out.z * width, 0.0f, out.x * width, 0.0f);
            quad.model[1] = glm::vec4(up * (kRainAbove + kRainBelow), 0.0f);
            quad.model[2] = glm::vec4(out, 0.0f);
            quad.model[3] = glm::vec4(out * radius + up * (0.5f * (kRainAbove - kRainBelow)), 1.0f);
            quad.UvPositionAndScale = glm::vec4(static_cast<float>(ring), 0.0f, 0.0f, 0.0f);
            quad.Color = glm::vec4(1.0f);
        }
    }

    bgfx::setStencil(kStencilKeep | BGFX_STENCIL_TEST_EQUAL);
    SetArea(area);
    Draw(quads.data(), count, PixelShader + "_ring", turn, projection);
}

void RainLayerDrawCommand::Bind(Shader& shader) const
{
    static_assert(sizeof(Ring) == 2 * sizeof(glm::vec4), "u_rainRings holds two vec4 per ring");
    shader.SetUniform("u_rainCover", CoverParams);
    const RenderTexture* scene = Renderer::Instance->MainCamera.colorBuffer;
    const bool packedFloat = scene != nullptr && scene->format() == TextureFormat::RG11B10F;
    shader.SetUniform("u_rainLayer", glm::vec4(LayerAlpha, PerTexAlpha, Streaks, packedFloat ? 1.0f : 0.0f));
    shader.SetUniform("u_rainVeil", Veil);
    shader.SetUniform("u_rainPass", glm::vec4(static_cast<float>(RingCount), Fall, 0.0f, 0.0f));
    shader.SetUniform("u_rainRings", reinterpret_cast<const glm::vec4*>(Rings.data()), Rings.size() * 2);
    shader.SetTexture("s_rainCover", Cover);
    shader.SetTexture("s_rainLight", Light);
    shader.SetTexture("s_rainNoise", Noise);
}

void RainCoverImage::Sync(const RainCover& cover)
{
    const bool all = !synced || generation != cover.Generation();   // another grid slants its columns differently
    const float now = cover.CoverTime();
    if (!all && now - syncedAt < 0.5f * kPeriod && now >= syncedAt)
        return;
    syncedAt = now;
    generation = cover.Generation();
    turn = 1 - turn;
    for (const int cascade : { 0, 1 })
        if (all || (cascade == turn && (version[cascade] != cover.SmallVersion() || fading[cascade])))
        {
            version[cascade] = cover.SmallVersion();
            SyncCascade(cover, cascade == 1, all);
        }
    synced = true;
}

void RainCoverImage::SyncCascade(const RainCover& cover, bool coarse, bool all)
{
    const int left = coarse ? SIZE : 0;
    const float now = cover.CoverTime();

    // Heights over which each cell is open and under which it is closed, and then the same for it and its neighbours,
    // first across, then down.
    std::array<glm::vec2, static_cast<size_t>(SIZE * SIZE)> own, across;
    bool& fades = fading[coarse ? 1 : 0];
    fades = false;
    for (int z = 0; z < SIZE; ++z)
        for (int x = 0; x < SIZE; ++x)
        {
            const RainCoverSample& s = coarse ? cover.CoarseSlot(x, z) : cover.MidSlot(x, z);
            float land = kBlocked;
            if (s.flags & RC_KNOWN)
                land = (s.flags & RC_CEILING) ? kBlocked : (s.flags & RC_HIT) ? s.landY : kOpen;
            Write(left + x, z, glm::vec2(land, s.knownAt));

            const bool settled = now >= s.knownAt + RainCover::kCellFade;
            fades |= land < kBlocked && !settled;
            own[z * SIZE + x] = glm::vec2(settled ? land + kSoftGround : kBlocked, land);
        }

    const auto join = [](const glm::vec2& a, const glm::vec2& b) { return glm::vec2(std::max(a.x, b.x), std::min(a.y, b.y)); };
    const auto wrap = [](int i) { return i & (SIZE - 1); };
    for (int z = 0; z < SIZE; ++z)
        for (int x = 0; x < SIZE; ++x)
            across[z * SIZE + x] = join(own[z * SIZE + x], join(own[z * SIZE + wrap(x - 1)], own[z * SIZE + wrap(x + 1)]));
    for (int z = 0; z < SIZE; ++z)
        for (int x = 0; x < SIZE; ++x)
            Write(left + x, SIZE + z, join(across[z * SIZE + x], join(across[wrap(z - 1) * SIZE + x], across[wrap(z + 1) * SIZE + x])));

    if (all)   // the texture may hold another level's cover
        for (Span& span : dirty)
            span = { 0, 2 * SIZE - 1 };
}

void RainCoverImage::Write(int x, int z, const glm::vec2& value)
{
    glm::vec2& texel = texels[static_cast<size_t>(z) * 2 * SIZE + x];
    if (texel == value)
        return;
    texel = value;
    dirty[z].first = std::min(dirty[z].first, x);
    dirty[z].last = std::max(dirty[z].last, x);
}

int RainCoverImage::Upload(bgfx::TextureHandle texture)
{
    int bytes = 0;
    for (int z = 0; z < 2 * SIZE; ++z)
    {
        Span& span = dirty[z];
        if (span.last < span.first)
            continue;
        const int width = span.last - span.first + 1;
        const uint32_t size = static_cast<uint32_t>(width * sizeof(glm::vec2));
        bgfx::updateTexture2D(texture, 0, 0, static_cast<uint16_t>(span.first), static_cast<uint16_t>(z),
                              static_cast<uint16_t>(width), 1,
                              bgfx::copy(&texels[static_cast<size_t>(z) * 2 * SIZE + span.first], size));
        bytes += static_cast<int>(size);
        span = Span();
    }
    return bytes;
}

// ---------------------------------------------------------------------------------------------------------------
// RainLayerEmitter
// ---------------------------------------------------------------------------------------------------------------

RainLayerEmitter::RainLayerEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_rain_layer";
    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainLayerEmitter::SetLook(const std::string& look)
{
    texture = "GameData/textures/particles/rain/" + look + "/rain_dist.png";
}

bool RainLayerEmitter::TextureReady() const
{
    return RainSprite::Ready(AssetRegistry::GetTextureFromFile(texture));
}

void RainLayerEmitter::PreFinalizeEarlyJobs(std::vector<std::function<void()>>& jobs)
{
    if (step >= 0.0f)
        jobs.push_back([this, dt = step]()
        {
            const auto t0 = std::chrono::steady_clock::now();
            {
                std::lock_guard<std::recursive_mutex> lock(particlesMutex);
                Simulate(dt);
            }
            owner->stats.layerUpdateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
        });
    step = -1.0f;
}

void RainLayerEmitter::Simulate(float dt)
{
    const RainProfile& p = owner->FrameProfile();
    const RainCover& grid = owner->Cover();
    rings.fill({});
    ringCount = 0;
    int drawn = 0, unknown = 0;
    float density = 0.0f;
    if (p.distantMode == 1 && owner->Weather().IsOn() && p.layerAlpha > 0.0f)
    {
        cover.Sync(grid);

        // The first ring with streaks stands in the middle of the hand-over zone: the zone's mean weight is one half,
        // so the slab from there on holds the same rain as the drops leave behind. Each ring stands for the slab from
        // its own radius to the next one's, so the shader can fade it in behind a surface in proportion to the rain in
        // front. The rings before it carry the haze alone, which thus thickens evenly from close by.
        const int firstRing = p.distHaze > 0.0f ? 0 : kHazeRings;
        float radius = (p.nearRange + 0.5f * RainDensity::kHandoverWidth)
                       * std::pow(kRingRatio, static_cast<float>(firstRing - kHazeRings));
        for (int ring = firstRing; ring < kMaxRings && radius < kSlabEnd; ++ring, radius *= kRingRatio)
        {
            const bool mid = radius <= kMidCascadeReach;
            const float known = mid ? grid.MidKnownRadius() : grid.CoarseKnownRadius();
            if (radius > known - (mid ? kMarginMid : kMarginCoarse))
            {
                ringFade[ring] = 0.0f;
                continue;
            }
            ringFade[ring] = std::min(1.0f, ringFade[ring] + dt / RainCover::kCellFade);
            BuildRing(ring, radius, std::min(radius * kRingRatio, kSlabEnd), ringFade[ring]);
            ringCount = ring + 1;
        }

        // Light and gusts change slowly: a few rows a frame, in turn.
        rowCredit = std::min(rowCredit + static_cast<float>(ringCount) * dt / kRowPeriod, static_cast<float>(ringCount));
        for (int i = 0; i < ringCount; ++i)
        {
            const int ring = nextRow % ringCount;
            if (rowCredit < 1.0f)
                break;
            nextRow = ring + 1;
            rowCredit -= 1.0f;
            rows[ring].valid = false;
        }
        for (int ring = 0; ring < ringCount; ++ring)
        {
            if (rings[ring].radius <= 0.0f)
                continue;
            if (!rows[ring].valid || glm::distance(rows[ring].at, Camera::position) > kRowMove)
                SampleRow(ring);
            ++drawn;
            unknown += rows[ring].unknown;
            density += rows[ring].density * rings[ring].streaks;
        }
    }
    else
        ringFade.fill(0.0f);

    owner->stats.layers = drawn;
    owner->stats.unkDraw = unknown;
    owner->stats.layerAlphaSum = density * static_cast<float>(kDirections)
                                 / RainDensity::TexAlpha(p.LookOrDefault(), 0);
}

void RainLayerEmitter::BuildRing(int ring, float radius, float slabEnd, float fade)
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    RainLayerDrawCommand::Ring& r = rings[ring];

    // The first ring's streaks are the mid sheets'. Farther ones grow with the distance: at their true size they
    // would shrink to a pixel of noise that hardly seems to fall. They fall in proportion, as the scroll is in
    // texture heights.
    static const RainCardBand sheets = RainCardBand::Mid();
    const float grow = std::pow(kRingRatio, kFarGrowth * static_cast<float>(std::max(ring - kHazeRings, 0)));
    const float tileWidth = grow * 0.5f * (sheets.widthMin + sheets.widthMax) / sheets.uRepeat;
    const int count = std::max(kMinSegments,
                               static_cast<int>(std::ceil(glm::two_pi<float>() * radius / (kTilesPerSegment * tileWidth))));
    r.radius = radius;
    r.step = glm::two_pi<float>() / static_cast<float>(count);
    r.perTileWidth = 1.0f / tileWidth;
    r.perTileHeight = 1.0f / (grow * sheets.texStreaks * weather.StreakLength() * p.distSpeed);
    r.coarse = radius > kMidCascadeReach ? 1.0f : 0.0f;

    // Optical depth of the slab at density sheet 1, with the distance strength averaged over it. At full density: the
    // shader draws fewer streaks instead of fainter ones, and the haze has a strength of its own.
    float gain = 0.0f;
    for (int i = 0; i < kGainSamples; ++i)
        gain += RainDensity::DistanceGain(p, glm::mix(radius, slabEnd, (static_cast<float>(i) + 0.5f) / kGainSamples));
    const float full = RainDensity::FullTauPerMetre(weather, p, 1.0f) / std::max(weather.DensityShare(), 1e-3f)
                       * gain / kGainSamples * (slabEnd - radius);
    r.streaks = ring < kHazeRings ? 0.0f : full * p.visibility * fade;

    const float share = glm::mix(kHazeClose, kHazeFar, glm::smoothstep(kHazeFrom, kHazeTo, radius));
    r.haze = p.distHaze * p.layerAlpha * RainCardBand::MeanFill() / std::max(p.distGain, 0.01f) * share
             * RainDensity::Coverage(full * kHazeVisibility * weather.Presence(), 1.0f) * fade;
    // The level's fog is mixed into the light already, at full brightness.
    r.hazeLight = glm::mix(kHazeLight, 1.0f, RainLighting::FogAmount(radius));
}

void RainLayerEmitter::SampleRow(int ring)
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& grid = owner->Cover();
    LightRow& row = rows[ring];
    const float radius = rings[ring].radius;
    const bool coarse = rings[ring].coarse > 0.0f;
    const bool farScale = radius > RainCardBand::MidOuter(p);
    const float sheetExp = farScale ? RainCardBand::SheetExponent(radius) : 1.0f;
    const float g = farScale ? RainCardBand::FarG(p, radius) : p.gDrop;

    RainLightParams lightParams;
    lightParams.kAmbient = p.kAmbient;
    lightParams.kBack = p.kBack;
    lightParams.kForward = p.kForward;
    lightParams.glintCap = p.glintCap;
    lightParams.flipDirection = owner->debug.flipLight;

    const glm::vec3 cam = Camera::position;
    const glm::vec2 s = grid.Slope();
    const glm::vec2 camH = grid.ToRainSpace(cam);
    const float cell = coarse ? RainCover::COARSE_CELL : RainCover::MID_CELL;
    row.density = 0.0f;
    row.unknown = 0;
    std::array<glm::vec3, kDirections> light;
    for (int i = 0; i < kDirections; ++i)
    {
        const float angle = glm::two_pi<float>() * (static_cast<float>(i) + 0.5f) / kDirections;
        const glm::vec2 h = camH + glm::vec2(std::cos(angle), std::sin(angle)) * radius;
        const float sheet = std::pow(weather.Sheet(h), sheetExp);
        row.density += sheet / kDirections;

        // Lit where the sheets are lit: over the column's surface, mid sheets just above it, curtains halfway up.
        const int32_t ix = static_cast<int32_t>(std::floor(h.x / cell)), iz = static_cast<int32_t>(std::floor(h.y / cell));
        const RainCoverSample* smp = coarse ? grid.FindCoarse(ix, iz) : grid.FindMid(ix, iz);
        row.unknown += smp == nullptr ? 1 : 0;
        const float ground = smp != nullptr && (smp->flags & RC_HIT) && !(smp->flags & RC_CEILING)
                             ? std::clamp(smp->landY, cam.y - 20.0f, cam.y + 10.0f) : cam.y - 2.0f;
        const float lightY = farScale ? 0.5f * (ground + cam.y + kRainAbove) : ground + 2.0f;
        const glm::vec3 at(h.x - s.x * lightY, lightY, h.y - s.y * lightY);
        light[i] = RainLighting::ApplyFog(RainLighting::Shade(owner->LightCache().Get(at), at, cam, g, lightParams), radius);
        row.texels[static_cast<size_t>(i * 4 + 3)] = glm::packHalf1x16(sheet);
    }
    // The haze between two samples takes its light from both: a sample that hits the pool of a lamp by chance would stand
    // as a bright beam in it, and come and go while the camera moves. So every sample shares with its neighbours.
    const auto at = [&light](int i) { return light[static_cast<size_t>(i & (kDirections - 1))]; };
    for (int i = 0; i < kDirections; ++i)
    {
        const glm::vec3 soft = (at(i - 2) + at(i + 2) + 4.0f * (at(i - 1) + at(i + 1)) + 6.0f * at(i)) / 16.0f;
        for (int c = 0; c < 3; ++c)
            row.texels[static_cast<size_t>(i * 4 + c)] = glm::packHalf1x16(soft[c]);
    }
    row.at = cam;
    row.valid = true;
    row.dirty = true;
}

void RainLayerEmitter::FinalizeFrameData()
{
    int bytes = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        command.Visible = ringCount > 0 && cover.Synced();
        command.Rings = rings;
        command.RingCount = ringCount;
        if (command.Visible)
        {
            command.Cover = CoverTexture();
            command.Light = LightTexture(kDirections);
            command.Noise = NoiseTexture();
            bytes = cover.Upload(command.Cover);
            for (int ring = 0; ring < ringCount; ++ring)
                if (LightRow& row = rows[ring]; row.dirty)
                {
                    bgfx::updateTexture2D(command.Light, 0, 0, 0, static_cast<uint16_t>(ring), kDirections, 1,
                                          bgfx::copy(row.texels.data(), static_cast<uint32_t>(sizeof(row.texels))));
                    bytes += static_cast<int>(sizeof(row.texels));
                    row.dirty = false;
                }
        }
    }
    owner->stats.layerUploadBytes = bytes;

    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame. Until
    // the upload lands the shader would bind its black fallback: draw nothing.
    if (command.Visible)
    {
        command.ResolvedTexture = AssetRegistry::GetTextureFromFile(texture);
        command.Visible = RainSprite::Ready(command.ResolvedTexture);
    }

    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& grid = owner->Cover();
    static const float texStreaks = RainCardBand::Mid().texStreaks;
    command.CoverParams = glm::vec4(grid.Slope(), grid.CoverTime(), RainCover::kCellFade);
    command.LayerAlpha = p.layerAlpha * RainCardBand::MeanFill();
    command.PerTexAlpha = 1.0f / RainDensity::TexAlpha(p.LookOrDefault(), 0);
    command.Streaks = weather.DensityShare();
    command.Fall = 1.0f - static_cast<float>(std::fmod(weather.Fallen() / texStreaks, 1.0));
    const glm::dvec2 drift = glm::mod(weather.SheetOffset(), glm::dvec2(2.0 * kVeilWidth * kVeilRepeat));
    command.Veil = glm::vec4(drift.x, std::fmod(kVeilFall * weather.FallenMetres(), kVeilHeight * kVeilRepeat), drift.y,
                             p.hazeMotion * std::min(1.0f, kVeilContrast * p.gustiness));
    command.IsDecal = false;
    command.PixelShader = PixelShader;
    command.BlendMode = BlendMode;
    command.Water = RainDrawCommand::WaterOf(p);

    SyncCommandFlags(command);
}
