#include "RainLayerEmitter.h"
#include "RainSystem.h"
#include "RainCardEmitter.h"
#include "RainLighting.h"
#include "RainDensity.h"

#include <Camera.h>
#include <Time.hpp>
#include <AssetRegistry.h>
#include <ShaderManager.h>
#include <Shader.hpp>
#include <Renderer/Renderer.h>
#include <Renderer/Abstractions/ViewIdManager.h>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <cstring>
#include <algorithm>

namespace
{
    // Rings grow by this factor from the hand-over zone out to kSlabEnd; the shader's soft depth range is the
    // same share of the distance (fs_rain_layer.sc RING_SPAN).
    constexpr float kRingRatio = 1.4f;
    constexpr float kSlabEnd = 200.0f;          // m, the rain the outermost ring stands for ends here
    constexpr float kTilesPerSegment = 0.9f;    // segment spacing, in texture variant widths
    constexpr int   kMinSegments = 36;          // enough light and density samples around a near ring
    constexpr int   kGainSamples = 4;           // distance strength averaged over a ring's slab
    constexpr uint32_t kLayerSalt = 0x4C415952; // "LAYR": keeps the segment hashes out of the other bands'

    // Cover margins, as for the sheets: a ring draws only this far inside its cascade's known radius.
    constexpr float kMarginMid = 4.0f;
    constexpr float kMarginCoarse = 16.0f;
    // Rings out to here read the mid cascade: its full known radius less two margins.
    constexpr float kMidCascadeReach = (RainCover::MID_N * 0.5f - 1.0f) * RainCover::MID_CELL - 1.5f * kMarginMid;

    // Height of a quad around the camera (m). Cover cuts the rain at each column's surface and the shader fades the
    // top out below kQuadAbove, so neither edge of the quad ever shows.
    constexpr float kQuadAbove = 25.0f;
    constexpr float kQuadBelow = 50.0f;

    constexpr float kBlocked = 1.0e9f;          // cover texel of a column no rain reaches (unknown, ceiling)
    constexpr float kOpen = -1.0e9f;            // cover texel of a column without any surface

    // fs_rain_layer.sc unpacks U as segment * kSegmentStride + variant widths across, and V as
    // ring * kRingStride + texture heights down. The strides exceed what one quad spans.
    constexpr float kSegmentStride = 8.0f;
    constexpr float kRingStride = 32.0f;

    // Program-lifetime cover textures, shared by every level's emitter; bgfx frees them at shutdown.
    bgfx::TextureHandle CoverTexture(bool coarse)
    {
        static bgfx::TextureHandle handles[2] = { BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE };
        bgfx::TextureHandle& h = handles[coarse ? 1 : 0];
        if (!bgfx::isValid(h))
            h = bgfx::createTexture2D(RainCoverImage::SIZE, RainCoverImage::SIZE * 2, false, 1, bgfx::TextureFormat::R32F,
                                      BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
        return h;
    }

    bool Uploaded(const Texture* tex)
    {
        return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Draw command and cover image
// ---------------------------------------------------------------------------------------------------------------

void RainLayerDrawCommand::DrawForward(const mat4& view, const mat4& projection)
{
    // ParticleDrawCommand::DrawForward with extra bindings: UseProgram resets every uniform and texture, so they
    // cannot be set around the engine's call.
    if (Instances.empty())
        return;

    ParticleEmitter::InitBilboardVaoIfNeeded();
    const bgfx::VertexBufferHandle vbh = ParticleEmitter::GetBillboardVbh();
    const bgfx::IndexBufferHandle ibh = ParticleEmitter::GetBillboardIbh();
    Shader* shader = ShaderManager::GetShaderProgram("vs_instanced_billboard", PixelShader);
    if (!bgfx::isValid(vbh) || !bgfx::isValid(ibh) || shader == nullptr)
        return;

    const uint16_t stride = static_cast<uint16_t>(sizeof(InstanceData));
    const uint32_t count = bgfx::getAvailInstanceDataBuffer(static_cast<uint32_t>(Instances.size()), stride);
    if (count == 0)
        return;
    bgfx::InstanceDataBuffer idb;
    bgfx::allocInstanceDataBuffer(&idb, count, stride);
    std::memcpy(idb.data, Instances.data(), static_cast<size_t>(count) * stride);

    const auto startState = BgfxStateManager::GetState();
    BgfxStateManager::SetWriteDepth(false);
    BgfxStateManager::SetCull(BgfxStateManager::Cull::None);
    BgfxStateManager::SetBlend(BlendMode);

    shader->UseProgram();
    shader->SetUniform("view", view);
    shader->SetUniform("projection", projection);
    shader->SetUniform("is_decal", false);
    shader->SetUniform("viewmodelScaleFactor", 1);
    shader->SetUniform("isViewmodel", IsViewmodel);
    Renderer::SetSurfaceShaderUniforms(shader);
    shader->SetUniform("viewProjectionInv", glm::inverse(projection * view));
    shader->SetUniform("u_rainCover", CoverParams);
    shader->SetUniform("u_rainLayer", glm::vec4(LayerAlpha, 0.0f, 0.0f, 0.0f));
    shader->SetUniform("u_rainRings", Rings.data(), Rings.size());
    shader->SetTexture("u_texture", ResolvedTexture);
    shader->SetTexture("u_textureE2", TextureE2);
    shader->SetTexture("u_textureE3", TextureE3);
    shader->SetTexture("s_coverMid", CoverMid);
    shader->SetTexture("s_coverCoarse", CoverCoarse);

    bgfx::setVertexBuffer(0, vbh);
    bgfx::setIndexBuffer(ibh);
    bgfx::setInstanceDataBuffer(&idb);
    BgfxStateManager::Apply();
    shader->Submit(ViewIdManager::GetCurrentId());
    BgfxStateManager::SetState(startState);
}

void RainCoverImage::Sync(const RainCover& cover, bool coarse)
{
    for (int z = 0; z < SIZE; ++z)
        for (int x = 0; x < SIZE; ++x)
        {
            const RainCoverSample& s = coarse ? cover.CoarseSlot(x, z) : cover.MidSlot(x, z);
            float land = kBlocked;
            if (s.flags & RC_KNOWN)
                land = (s.flags & RC_CEILING) ? kBlocked : (s.flags & RC_HIT) ? s.landY : kOpen;

            float& oldLand = texels[static_cast<size_t>(z) * SIZE + x];
            float& oldKnown = texels[static_cast<size_t>(z + SIZE) * SIZE + x];
            if (synced && oldLand == land && oldKnown == s.knownAt)
                continue;
            oldLand = land;
            oldKnown = s.knownAt;
            dirty[z].first = std::min(dirty[z].first, x);
            dirty[z].last = std::max(dirty[z].last, x);
        }
    synced = true;
}

int RainCoverImage::Upload(bgfx::TextureHandle texture)
{
    int bytes = 0;
    for (int z = 0; z < SIZE; ++z)
    {
        Span& span = dirty[z];
        if (span.last < span.first)
            continue;
        const int width = span.last - span.first + 1;
        const uint32_t size = static_cast<uint32_t>(width * sizeof(float));
        for (const int row : { z, z + SIZE })
        {
            bgfx::updateTexture2D(texture, 0, 0, static_cast<uint16_t>(span.first), static_cast<uint16_t>(row),
                                  static_cast<uint16_t>(width), 1,
                                  bgfx::copy(&texels[static_cast<size_t>(row) * SIZE + span.first], size));
            bytes += static_cast<int>(size);
        }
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
    const std::string dir = "GameData/textures/particles/rain/" + look + "/";
    textureD1 = dir + "rain_dist_d1.png";
    textureE2 = dir + "rain_dist_e2.png";
    textureE3 = dir + "rain_dist_e3.png";
}

void RainLayerEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();
    Simulate();

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }

    owner->stats.layerUpdateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainLayerEmitter::Simulate()
{
    const RainProfile& p = owner->FrameProfile();
    const RainCover& cover = owner->Cover();
    if (p.distantMode != 1 || !owner->Weather().IsOn() || p.layerAlpha <= 0.0f)
    {
        ringFade.fill(0.0f);
        owner->stats.unkDraw = 0;
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        midImage.Sync(cover, false);
        coarseImage.Sync(cover, true);
    }

    // The first ring stands in the middle of the hand-over zone: the zone's mean weight is one half, so the slab
    // from there on holds the same rain as the drops leave behind. Each ring stands for the slab from its own
    // radius to the next one's, so the shader can fade it in behind a surface in proportion to the rain in front.
    float radius = p.nearRange + 0.5f * RainDensity::kHandoverWidth;
    int unknown = 0;
    for (int ring = 0; ring < kMaxRings && radius < kSlabEnd; ++ring, radius *= kRingRatio)
    {
        const bool mid = radius <= kMidCascadeReach;
        const float known = mid ? cover.MidKnownRadius() : cover.CoarseKnownRadius();
        if (radius > known - (mid ? kMarginMid : kMarginCoarse))
        {
            ringFade[ring] = 0.0f;
            continue;
        }
        ringFade[ring] = std::min(1.0f, ringFade[ring] + Time::DeltaTimeF / RainCover::kCellFade);

        const size_t first = building.size();
        BuildRing(ring, radius, std::min(radius * kRingRatio, kSlabEnd), ringFade[ring]);

        // Look test: segments whose centre column the cascade does not know (the shader draws nothing there).
        const float cell = mid ? RainCover::MID_CELL : RainCover::COARSE_CELL;
        const glm::vec2 camH = cover.ToRainSpace(Camera::position);
        for (size_t i = first; i < building.size(); ++i)
        {
            const glm::vec2 h = camH + building[i].dir * radius;
            const int32_t ix = static_cast<int32_t>(std::floor(h.x / cell)), iz = static_cast<int32_t>(std::floor(h.y / cell));
            unknown += (mid ? cover.FindMid(ix, iz) : cover.FindCoarse(ix, iz)) == nullptr ? 1 : 0;
        }
    }
    owner->stats.unkDraw = unknown;
}

void RainLayerEmitter::BuildRing(int ring, float radius, float slabEnd, float fade)
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();

    // Streaks as fine as the sheets' at the same distance: the same texture scale, mid sheets out to their outer
    // edge and far curtains beyond.
    static const RainCardBand midSheets = RainCardBand::Mid(), farSheets = RainCardBand::Far();
    const bool farScale = radius > RainCardBand::MidOuter(p);
    const RainCardBand& sheets = farScale ? farSheets : midSheets;
    const float tileWidth = 0.5f * (sheets.widthMin + sheets.widthMax) / sheets.uRepeat;
    const float tileHeight = sheets.texWorldHeight;

    const int count = std::max(kMinSegments,
                               static_cast<int>(std::ceil(glm::two_pi<float>() * radius / (kTilesPerSegment * tileWidth))));
    const float step = glm::two_pi<float>() / static_cast<float>(count);
    const float halfWidth = radius * std::tan(step);

    // Optical depth of the slab at density sheet 1, with the distance strength averaged over it.
    float gain = 0.0f;
    for (int i = 0; i < kGainSamples; ++i)
        gain += RainDensity::DistanceGain(p, glm::mix(radius, slabEnd, (static_cast<float>(i) + 0.5f) / kGainSamples));
    const float tau = RainDensity::TauPerMetre(weather, p, 1.0f) * gain / kGainSamples;
    const float aD1 = RainDensity::TexAlpha(p.LookOrDefault(), 0);
    const float sheetExp = farScale ? RainCardBand::SheetExponent(radius) : 1.0f;
    const float g = farScale ? RainCardBand::FarG(p, radius) : p.gDrop;

    RainLightParams lightParams;
    lightParams.kAmbient = p.kAmbient;
    lightParams.kBack = p.kBack;
    lightParams.kForward = p.kForward;
    lightParams.glintCap = p.glintCap;
    lightParams.flipDirection = owner->debug.flipLight;

    const glm::vec3 cam = Camera::position;
    const glm::vec2 s = cover.Slope();
    const glm::vec2 camH = cover.ToRainSpace(cam);
    const bool coarse = radius > kMidCascadeReach;
    const float cell = coarse ? RainCover::COARSE_CELL : RainCover::MID_CELL;
    const float scroll = static_cast<float>(std::fmod(weather.Time() * RainWeather::FallSpeed(weather.MedianDiameter())
                                                      / tileHeight, 1.0));

    for (int i = 0; i < count; ++i)
    {
        // Segments keep their world direction, so turning never moves their streaks.
        const float angle = step * static_cast<float>(i);
        Segment seg;
        seg.dir = glm::vec2(std::cos(angle), std::sin(angle));
        seg.index = i;
        seg.ring = ring;
        seg.step = step;
        seg.coarse = coarse;
        seg.radius = radius;
        seg.halfWidth = halfWidth;
        seg.tileWidth = tileWidth;
        seg.tileHeight = tileHeight;

        const glm::vec2 h = camH + seg.dir * radius;
        // Coverage of the slab (Part F), as for the sheets; the density sheet where the segment stands.
        const float sheet = std::pow(weather.Sheet(h), sheetExp);
        seg.rho = RainDensity::Coverage(tau * sheet, slabEnd - radius) / aD1 * fade;

        const uint32_t seed = RainHash::Hash(RainHash::Cell(ring, i), kLayerSalt);
        seg.uPhase = RainHash::U01(RainHash::Hash(seed, 1));
        seg.vPhase = RainHash::U01(RainHash::Hash(seed, 2)) - scroll;

        // Lit where the sheets are lit: over the column's surface, mid sheets just above it, curtains halfway up.
        const int32_t ix = static_cast<int32_t>(std::floor(h.x / cell)), iz = static_cast<int32_t>(std::floor(h.y / cell));
        const RainCoverSample* smp = coarse ? cover.FindCoarse(ix, iz) : cover.FindMid(ix, iz);
        const float ground = smp != nullptr && (smp->flags & RC_HIT) && !(smp->flags & RC_CEILING)
                             ? std::clamp(smp->landY, cam.y - 20.0f, cam.y + 10.0f) : cam.y - 2.0f;
        const float lightY = farScale ? 0.5f * (ground + cam.y + kQuadAbove) : ground + 2.0f;
        const glm::vec3 at(h.x - s.x * lightY, lightY, h.y - s.y * lightY);
        seg.radiance = RainLighting::Shade(owner->LightCache().Get(at), at, cam, g, lightParams);

        building.push_back(seg);
    }
}

void RainLayerEmitter::PreFinalize()
{
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(scratch);
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec2 s = owner->Cover().Slope();
    const glm::vec2 camH = owner->Cover().ToRainSpace(cam);
    // The quad's columns run along the rain: up in world space is (-s.x, 1, -s.y) per metre of height.
    const glm::vec3 up(-s.x, 1.0f, -s.y);
    const float height = kQuadAbove + kQuadBelow;
    const float midHeight = 0.5f * (kQuadAbove - kQuadBelow);

    instances.clear();
    instances.reserve(scratch.size());
    float alphaSum = 0.0f;

    // Outer rings first: they are listed last.
    for (auto it = scratch.rbegin(); it != scratch.rend(); ++it)
    {
        const Segment& seg = *it;
        const glm::vec2 tangent(-seg.dir.y, seg.dir.x);
        const glm::vec3 side(tangent.x * 2.0f * seg.halfWidth, 0.0f, tangent.y * 2.0f * seg.halfWidth);
        const glm::vec3 centre = cam + glm::vec3(seg.dir.x * seg.radius, 0.0f, seg.dir.y * seg.radius) + up * midHeight;
        const glm::vec3 reach = glm::abs(side * 0.5f) + glm::abs(up * (height * 0.5f));
        if (!Camera::frustum.IsBoxVisible(centre - reach, centre + reach))
            continue;

        // U is the world coordinate along the segment, so a camera moving sideways shifts the streaks across the
        // quad as static rain at that distance would; V is the world height plus the fall scroll.
        const float across = (glm::dot(camH, tangent) - seg.halfWidth) / seg.tileWidth + seg.uPhase;
        const float topY = cam.y + kQuadAbove;
        const float v = seg.vPhase - topY / seg.tileHeight;

        InstanceData inst;
        inst.model[0] = glm::vec4(side, 0.0f);
        inst.model[1] = glm::vec4(up * height, 0.0f);
        inst.model[2] = glm::vec4(seg.dir.x, 0.0f, seg.dir.y, 0.0f);
        inst.model[3] = glm::vec4(centre, 1.0f);
        inst.UvPositionAndScale = glm::vec4(static_cast<float>(seg.index) * kSegmentStride + across - std::floor(across),
                                            static_cast<float>(seg.ring) * kRingStride + v - std::floor(v),
                                            2.0f * seg.halfWidth / seg.tileWidth, height / seg.tileHeight);
        ringParams[seg.ring] = glm::vec4(seg.step, seg.radius / seg.halfWidth, seg.coarse ? 1.0f : 0.0f, 0.0f);
        const float dist = glm::length(glm::vec3(seg.dir.x, 0.0f, seg.dir.y) * seg.radius);
        inst.Color = glm::vec4(RainLighting::ApplyFog(seg.radiance, dist), seg.rho);
        instances.push_back(inst);
        alphaSum += seg.rho;
    }

    owner->stats.layers = static_cast<int>(instances.size());
    owner->stats.layerAlphaSum = alphaSum;
}

void RainLayerEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    command.Instances = std::move(instances);
    int bytes = 0;
    if (!command.Instances.empty())
    {
        command.ResolvedTexture = AssetRegistry::GetTextureFromFile(textureD1);
        command.TextureE2 = AssetRegistry::GetTextureFromFile(textureE2);
        command.TextureE3 = AssetRegistry::GetTextureFromFile(textureE3);
        // Until the async upload lands the shader binds its black fallback: draw nothing.
        if (!Uploaded(command.ResolvedTexture) || !Uploaded(command.TextureE2) || !Uploaded(command.TextureE3))
            command.Instances.clear();
    }

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        if (midImage.Synced())
        {
            command.CoverMid = CoverTexture(false);
            command.CoverCoarse = CoverTexture(true);
            bytes = midImage.Upload(command.CoverMid) + coarseImage.Upload(command.CoverCoarse);
        }
    }
    owner->stats.layerUploadBytes = bytes;

    const RainCover& cover = owner->Cover();
    command.CoverParams = glm::vec4(cover.Slope(), cover.CoverTime(), RainCover::kCellFade);
    command.LayerAlpha = owner->FrameProfile().layerAlpha * RainCardBand::MeanFill();
    command.Rings = ringParams;
    command.IsDecal = false;
    command.PixelShader = PixelShader;
    command.BlendMode = BlendMode;

    SyncCommandFlags(command);
}
