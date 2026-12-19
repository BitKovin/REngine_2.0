#include "RainCardEmitter.h"
#include "RainSystem.h"
#include "RainLighting.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <AssetRegistry.h>
#include <Physics.h>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    // Slot grid: 4 m cells in rain space, one slot per cell (RAIN_DESIGN.md 6.2 "Placement").
    constexpr float kSlotCell = 4.0f;
    // Band M horizontal range (m): slots are visited only inside this ring.
    constexpr float kBandInner = 10.0f;
    constexpr float kBandOuter = 45.0f;
    // Cells to sweep around the camera cell: the band outer edge rounded up to cells, plus one cell of margin.
    constexpr int kSlotRadius = static_cast<int>(kBandOuter / kSlotCell) + 2;

    // Life cycle: fade in 1 s, hold 4-10 s (hashed per cycle), fade out 1 s. The cycle length is fixed so a
    // slot's phase stays stateless; the hold varies inside it and the slot idles after the fade-out.
    constexpr float kCardFade = 1.0f;
    constexpr float kHoldMin = 4.0f;
    constexpr float kHoldMax = 10.0f;
    constexpr float kCycle = kCardFade + kHoldMax + kCardFade;
    constexpr uint32_t kCardSalt = 0x4D435244;   // "MCRD": keeps the card hashes out of the other bands'

    // Card size (m). The width never exceeds the 2 m mid cover cell, so a card cannot straddle a roof edge.
    constexpr float kWidthMin = 1.5f, kWidthMax = 2.0f;
    constexpr float kHeightMin = 3.0f, kHeightMax = 5.0f;

    // The card bottom sits this far below the cell's landing height; the soft depth fade hides the seam.
    constexpr float kBottomSink = 0.2f;

    // Band fades: inner cross-fade 10-14 m (the complement of the near drops' outer fade, hashed edge),
    // outer fade 40-45 m.
    constexpr float kInnerFadeWidth = 4.0f;
    constexpr float kOuterFadeStart = 40.0f;
    constexpr float kOuterFadeEnd = 45.0f;

    // Henyey-Greenstein g for cards (RAIN_DESIGN.md 9: drops 0.75).
    constexpr float kCardG = 0.75f;

    // Look test: a card whose column trace hits a surface more than this above its bottom stands under a roof.
    constexpr float kCardBadAbove = 1.0f;
    constexpr float kCardBadProbe = 2.0f;   // the trace runs this far past the card bottom

    // 3D direction of falling rain for a slope s (metres sideways per metre fallen): (s.x, -1, s.y).
    inline glm::vec3 FallDir(const glm::vec2& s) { return glm::normalize(glm::vec3(s.x, -1.0f, s.y)); }
}

RainCardEmitter::RainCardEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_rain_soft";
    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainCardEmitter::SetLook(const std::string& look)
{
    texture = "GameData/textures/particles/rain/" + look + "/rain_cards_mid.png";
}

bool RainCardEmitter::TextureReady() const
{
    // AssetRegistry's cross-thread readiness signal (AssetLoadState.h): Visual means the bgfx upload landed.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
}

void RainCardEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();
    owner->stats.cardBad = 0;

    Simulate();
    owner->stats.cards = static_cast<int>(building.size());

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }

    owner->stats.cardUpdateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // The roof probe is a test, not part of the rain's cost: it runs after the timing above, and only on the
    // frame the look test asks for (RainDebugFlags::floatProbe).
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        CheckFloating(published);
}

void RainCardEmitter::Simulate()
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();
    if (!weather.IsOn() || p.cardAlpha <= 0.0f)
        return;

    const glm::vec2 s = cover.Slope();
    const glm::vec3 axis = FallDir(s);
    const glm::vec3 cam = Camera::position;
    const glm::vec2 camH = cover.ToRainSpace(cam);
    const double t = weather.Time();
    const float v = RainWeather::FallSpeed(weather.MedianDiameter());

    RainLightParams lightParams;
    lightParams.kAmbient = p.kAmbient;
    lightParams.kBack = p.kBack;
    lightParams.kForward = p.kForward;
    lightParams.glintCap = p.glintCap;
    lightParams.flipDirection = owner->debug.flipLight;

    const int32_t cgx = static_cast<int32_t>(std::floor(camH.x / kSlotCell));
    const int32_t cgz = static_cast<int32_t>(std::floor(camH.y / kSlotCell));

    for (int dx = -kSlotRadius; dx <= kSlotRadius; ++dx)
        for (int dz = -kSlotRadius; dz <= kSlotRadius; ++dz)
        {
            const int32_t gx = cgx + dx;
            const int32_t gz = cgz + dz;

            // The slot's life cycle: hashed phase, then per cycle a hashed hold, position and variant.
            const uint32_t cellSeed = RainHash::Cell(gx, gz);
            const float phase = RainHash::U01(RainHash::Hash(cellSeed, 51));
            const double cyc = t / kCycle + phase;
            const double n = std::floor(cyc);
            const float tau = static_cast<float>(cyc - n) * kCycle;
            const uint32_t cs = RainHash::Hash(RainHash::Hash(cellSeed, kCardSalt), static_cast<uint32_t>(n));

            const float hold = kHoldMin + (kHoldMax - kHoldMin) * RainHash::U01(RainHash::Hash(cs, 52));
            const float age = tau - kCardFade;
            if (age < 0.0f || age >= hold)
                continue;   // the slot is between its cycles

            // Hashed jitter inside the cell; the slot is visited only within the band's horizontal range.
            const glm::vec2 h((static_cast<float>(gx) + 0.1f + 0.8f * RainHash::U01(RainHash::Hash(cs, 53))) * kSlotCell,
                              (static_cast<float>(gz) + 0.1f + 0.8f * RainHash::U01(RainHash::Hash(cs, 54))) * kSlotCell);
            const float dHs = glm::length(h - camH);
            if (dHs < kBandInner || dHs > kBandOuter)
                continue;

            // The slot's centre maps to a mid cell; the card is drawn only where that cell is card-open.
            const int32_t mix = static_cast<int32_t>(std::floor(h.x / RainCover::MID_CELL));
            const int32_t miz = static_cast<int32_t>(std::floor(h.y / RainCover::MID_CELL));
            if (!cover.MidCardOpen(mix, miz))
                continue;
            const RainCoverSample* smp = cover.FindMid(mix, miz);
            if (smp == nullptr)
                continue;

            const float width = kWidthMin + (kWidthMax - kWidthMin) * RainHash::U01(RainHash::Hash(cs, 55));
            const float height = kHeightMin + (kHeightMax - kHeightMin) * RainHash::U01(RainHash::Hash(cs, 56));

            // The bottom sits on the cell's landing surface, slightly below it; the card runs up along -axis.
            const glm::vec3 bottom(smp->point.x, smp->landY - kBottomSink, smp->point.z);

            CardRecord card;
            card.centre = bottom - axis * (height * 0.5f);
            card.axis = axis;
            card.width = width;
            card.height = height;
            card.variant = static_cast<uint8_t>(RainHash::Hash(cs, 57) % 4);

            // V scroll at the fall speed; the texture's V runs from the card top (0) to its bottom (1), so a
            // negative offset scrolls the streaks down along the fall direction. Wrapped to keep precision.
            float vScroll = RainHash::U01(RainHash::Hash(cs, 58)) - static_cast<float>(t) * v / height;
            vScroll -= std::floor(vScroll);
            card.vScroll = vScroll;

            // Alpha: profile x visibility x density sheet x life fade x band fades.
            const float dH = glm::length(glm::vec2(smp->point.x - cam.x, smp->point.z - cam.z));
            const float r1 = p.nearRange + (RainHash::U01(RainHash::Hash(cs, 8)) * 2.0f - 1.0f);
            const float innerFade = glm::smoothstep(r1 - kInnerFadeWidth, r1, dH);
            const float outerFade = 1.0f - glm::smoothstep(kOuterFadeStart, kOuterFadeEnd, dH);
            const float lifeFade = std::clamp(std::min(age, hold - age) / kCardFade, 0.0f, 1.0f);
            card.alpha = p.cardAlpha * p.visibility * weather.Sheet(h) * lifeFade * innerFade * outerFade;
            if (card.alpha < 0.002f)
                continue;

            // One lightvol sample per card at its centre, fog applied on the CPU like the drops (RAIN_DESIGN.md 9).
            card.radiance = RainLighting::Shade(owner->LightCache().Get(card.centre), card.centre, cam, kCardG, lightParams);

            building.push_back(card);
        }
}

void RainCardEmitter::CheckFloating(const std::vector<CardRecord>& records) const
{
    const glm::vec2 s = owner->Cover().Slope();
    const glm::vec3 dir = FallDir(s);
    const uint32_t mask = static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid);

    for (const CardRecord& c : records)
    {
        // The trace runs from the card's top along the rain direction; a hit more than kCardBadAbove above the
        // card's bottom means the card stands under a roof or inside geometry. The card's own landing surface
        // sits kBottomSink below the bottom, so it never trips the check.
        const glm::vec3 top = c.centre - c.axis * (c.height * 0.5f);
        const glm::vec3 bottom = c.centre + c.axis * (c.height * 0.5f);
        glm::vec3 start = top;
        const glm::vec3 end = bottom + c.axis * kCardBadProbe;
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            const Physics::HitResult hit = Physics::LineTrace(start, end, static_cast<BodyType>(mask));
            if (!hit.hasHit)
                break;
            if (RainCover::IsSkipSurface(hit))
            {
                start = hit.position + dir * 0.05f;
                continue;
            }
            if (hit.position.y > bottom.y + kCardBadAbove)
                ++owner->stats.cardBad;
            break;
        }
    }
}

void RainCardEmitter::PreFinalize()
{
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(scratch);   // hand this frame's cards over without copying them
    }

    const glm::vec3 cam = Camera::finalizedPosition;

    instances.clear();
    instances.reserve(scratch.size());

    for (const CardRecord& c : scratch)
    {
        const glm::vec3 toC = c.centre - cam;
        const float dist = glm::length(toC);
        if (dist < 0.05f)
            continue;
        if (!Camera::frustum.IsSphereVisible(c.centre, c.height * 0.5f + c.width))
            continue;

        const glm::vec3 vdir = toC / dist;
        const glm::vec3 rgb = RainLighting::ApplyFog(c.radiance, dist);

        // Axial card: +y = top (texture V = 0), the quad turns around the rain axis to face the camera.
        const glm::vec3 side = glm::normalize(glm::cross(c.axis, vdir));
        const glm::vec3 nrm = glm::cross(side, c.axis);

        InstanceData inst;
        inst.model[0] = glm::vec4(side * c.width, 0.0f);
        inst.model[1] = glm::vec4(-c.axis * c.height, 0.0f);
        inst.model[2] = glm::vec4(nrm, 0.0f);
        inst.model[3] = glm::vec4(c.centre, 1.0f);
        // The atlas has 4 variants side by side: U = variant/4 .. +1/4, V scrolls (the sampler wraps in V).
        inst.UvPositionAndScale = glm::vec4(static_cast<float>(c.variant) * 0.25f, c.vScroll, 0.25f, 1.0f);
        inst.Color = glm::vec4(rgb, c.alpha);
        instances.push_back(inst);
    }
}

void RainCardEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    cardCommand.Instances = std::move(instances);
    // Until the async upload lands the shader binds its black fallback (Shader.cpp: SetTexture): draw nothing.
    if (tex == nullptr || tex->loadState.currentTier.load(std::memory_order_acquire) != AssetLoadTier::Visual)
    {
        cardCommand.Instances.clear();
        tex = nullptr;
    }
    cardCommand.ResolvedTexture = tex;
    cardCommand.IsDecal = false;
    cardCommand.PixelShader = PixelShader;
    cardCommand.BlendMode = BlendMode;

    SyncCommandFlags(cardCommand);
}
