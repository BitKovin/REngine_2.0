#include "RainCardEmitter.h"
#include "RainSystem.h"
#include "RainLighting.h"
#include "RainDensity.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <AssetRegistry.h>
#include <Physics.h>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>
#include <limits>

namespace
{
    // Life cycle: fade in 1 s, hold 4-10 s (hashed per cycle), fade out 1 s. The cycle length is fixed so a
    // slot's phase stays stateless; the hold varies inside it and the slot idles after the fade-out.
    constexpr float kCardFade = 1.0f;
    constexpr float kHoldMin = 4.0f;
    constexpr float kHoldMax = 10.0f;
    constexpr float kCycle = kCardFade + kHoldMax + kCardFade;
    constexpr uint32_t kCardSalt = 0x4D435244;   // "MCRD": keeps the card hashes out of the other bands'
    constexpr float kSlowest = 0.5f, kFastest = 1.7f;   // fall speeds, as rain_layers.sh SLOWEST and FASTEST
    constexpr float kSideFade = 0.40f;           // fs_rain_soft.sc SIDE_FADE

    // Look test: a card whose column trace hits a surface more than this above its bottom stands under a roof.
    constexpr float kCardBadAbove = 1.0f;
    constexpr float kCardBadProbe = 2.0f;   // the trace runs this far past the card bottom
    // Far curtains: the centre column is traced from this far above the bottom; any hit is a curtain under a roof.
    constexpr float kFarBadAbove = 2.0f;

    // Band ranges anchor on the profile's near range: the distant bands start beyond it and the near drops hand
    // over to them over the hand-over zone (Part F). The mid band spans [nearRange, nearRange + kMidBandWidth].
    constexpr float kMidBandWidth = 31.0f;
    constexpr float kMidOuterFade = 5.0f;     // mid sheets fade out over the last 5 m of the band
    constexpr float kFarInnerFade = 7.0f;     // far curtains fade in over 7 m at the mid band's outer edge
    constexpr float kFarOuter = 220.0f;       // the far band's outer edge (m)
    constexpr float kFarOuterFade = 40.0f;    // far curtains fade out over the last 40 m
    constexpr float kHandoverWidth = 4.0f;    // the near-drop / distant hand-over zone (m)
    constexpr float kHandoverJitter = 1.0f;   // the hashed edge of the hand-over zone (m, both sides)
    constexpr float kFarGlide = 40.0f;        // over this far distance the far band's g glides down from gDrop
    constexpr float kSheetGlideStart = 20.0f; // the far band's sheet exponent glides 1 -> 2 over 20..80 m
    constexpr float kSheetGlideEnd = 80.0f;
    // Cover margins (Part D): a band draws only this far inside its cascade's known radius, so new cells become
    // known beyond the drawn range.
    constexpr float kMarginMid = 4.0f;        // two mid cells
    constexpr float kMarginCoarse = 16.0f;    // two coarse cells
    // Part D: the drawn edge rises instantly but falls no faster than this per frame. The nearest-unknown radius
    // drops by up to a cell when the camera crosses a cell boundary (the known disk goes off-centre); without this
    // a whole ring of still-known distant sheets would be culled for a frame or two (a pop in the alpha sum).
    constexpr float kDrawEdgeFall = 0.25f;     // m per frame

    // 3D direction of falling rain for a slope s (metres sideways per metre fallen): (s.x, -1, s.y).
    inline glm::vec3 FallDir(const glm::vec2& s) { return glm::normalize(glm::vec3(s.x, -1.0f, s.y)); }
}

RainCardBand RainCardBand::Mid()
{
    RainCardBand b;
    b.innerFadeWidth = kHandoverWidth;
    b.outerFadeStart = 0.0f;      // set per frame from the band's outer edge
    b.outerFadeEnd = 0.0f;
    b.slotCell = 2.5f;
    b.slotOccupancy = 1.0f;
    b.widthMin = 3.0f;            // wider than one mid cover cell: the whole base line must be open (Part A)
    b.widthMax = 4.0f;
    b.heightMin = 3.0f;
    b.heightMax = 5.0f;
    b.bottomSink = 0.2f;
    b.texStreaks = 11.0f;         // streaks as long as the drops' at the hand-over
    b.uRepeat = 0.6f;             // and as wide (about 2 px); fs_rain_soft.sc holds the same value
    b.coverStep = RainCover::kMidCardStep;
    b.sortDistance = 1.5f;
    b.g = 0.75f;
    b.alphaSource = &RainProfile::cardAlpha;
    return b;
}

RainCardBand RainCardBand::Far()
{
    RainCardBand b;
    b.innerFadeWidth = kFarInnerFade;
    b.outerFadeStart = kFarOuter - kFarOuterFade;
    b.outerFadeEnd = kFarOuter;
    b.slotCell = 10.0f;
    b.slotOccupancy = 1.0f;
    b.widthMin = 12.0f;           // wider than one coarse cover cell: the whole base line must be open (Part A)
    b.widthMax = 20.0f;
    b.heightMin = 12.0f;          // the floor when the top reaches above the camera
    b.heightMax = 12.0f;          // unused: topAboveCamera decides the height
    b.topAboveCamera = 25.0f;
    b.bottomSink = 0.5f;
    b.texStreaks = 14.0f;         // at 60 m no longer than the mid sheets' streaks, finer from there on
    b.uRepeat = 1.9f;             // fs_rain_soft.sc holds the same value
    b.coverStep = RainCover::kCoarseCurtainStep;
    b.useCoarse = true;
    b.isFar = true;
    b.sortDistance = 2.0f;
    b.g = 0.6f;
    b.alphaSource = &RainProfile::farAlpha;
    return b;
}

float RainCardBand::MeanFill()
{
    // Each smoothstep side fade removes half its width; of a cycle, a sheet shows its hold less one fade (two half
    // ramps).
    const float width = 1.0f - kSideFade;
    const float life = (0.5f * (kHoldMin + kHoldMax) - kCardFade) / kCycle;
    return width * life;
}

float RainCardBand::MidOuter(const RainProfile& p) { return p.nearRange + kMidBandWidth; }

float RainCardBand::SheetExponent(float distance)
{
    return 1.0f + glm::smoothstep(kSheetGlideStart, kSheetGlideEnd, distance);
}

float RainCardBand::FarG(const RainProfile& p, float distance)
{
    const float inner = MidOuter(p) - kFarInnerFade;
    return glm::mix(p.gDrop, Far().g, glm::smoothstep(inner, inner + kFarGlide, distance));
}

RainCardEmitter::RainCardEmitter(RainSystem* owner, RainCardBand band)
    : owner(owner), band(band)
{
    PixelShader = "fs_rain_soft";
    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainCardEmitter::SetLook(const std::string& look)
{
    // The nested density family (Part G): d1 the sparse base, e2/e3 the extra streaks that take the density to
    // x2 / x4. Same 4-variant atlas layout, so the shader's side fade and the UV mapping are unchanged.
    const std::string dir = "GameData/textures/particles/rain/" + look + "/";
    textureD1 = dir + "rain_dist_d1.png";
    textureE2 = dir + "rain_dist_e2.png";
    textureE3 = dir + "rain_dist_e3.png";
}

bool RainCardEmitter::TextureReady() const
{
    // AssetRegistry's cross-thread readiness signal (AssetLoadState.h): Visual means the bgfx upload landed.
    auto ready = [](const std::string& path)
    {
        Texture* tex = AssetRegistry::GetTextureFromFile(path);
        return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
    };
    return ready(textureD1) && ready(textureE2) && ready(textureE3);
}

void RainCardEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();
    if (band.isFar)
        owner->stats.farBad = 0;
    else
        owner->stats.cardBad = 0;

    Simulate();
    if (band.isFar)
        owner->stats.far = static_cast<int>(building.size());
    else
        owner->stats.cards = static_cast<int>(building.size());

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }

    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (band.isFar)
        owner->stats.farUpdateMs = ms;
    else
        owner->stats.cardUpdateMs = ms;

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
    const float bandAlpha = p.*(band.alphaSource);
    if (p.distantMode != 0 || !weather.IsOn() || bandAlpha <= 0.0f)
        return;

    const glm::vec2 s = cover.Slope();
    const glm::vec3 axis = FallDir(s);
    const glm::vec3 cam = Camera::position;
    const glm::vec2 camH = cover.ToRainSpace(cam);
    const double t = weather.Time();
    const float texHeight = band.texStreaks * weather.StreakLength() * p.distSpeed;
    const float scroll = static_cast<float>(std::fmod(weather.Fallen() / band.texStreaks, 1.0));
    const float coverTime = cover.CoverTime();

    // The band's range anchors on the near range: the distant bands start beyond it (Part F hand-over).
    const float nr = p.nearRange;
    const float inner = band.isFar ? nr + kMidBandWidth - kFarInnerFade : nr;
    const float outer = band.isFar ? kFarOuter : nr + kMidBandWidth;
    // Cover margin (Part D): draw only inside the region the band's cascade already knows.
    const float knownR = band.useCoarse ? cover.CoarseKnownRadius() : cover.MidKnownRadius();
    const float targetOuter = std::min(outer, knownR - (band.useCoarse ? kMarginCoarse : kMarginMid));
    if (knownR <= 0.0f)
        drawRSmooth = 0.0f;   // the cascade was just reset (level load): no hysteresis
    else
        drawRSmooth = targetOuter > drawRSmooth
            ? targetOuter
            : std::max(targetOuter, drawRSmooth - kDrawEdgeFall);
    const float drawOuter = drawRSmooth;
    if (drawOuter <= inner)
        return;

    // One density model for every band (Part F): the optical depth per metre at density sheet S = 1.
    const float tauBase = RainDensity::TauPerMetre(weather, p, 1.0f);
    const float aD1 = RainDensity::TexAlpha(p.LookOrDefault(), 0);

    RainLightParams lightParams;
    lightParams.kAmbient = p.kAmbient;
    lightParams.kBack = p.kBack;
    lightParams.kForward = p.kForward;
    lightParams.glintCap = p.glintCap;
    lightParams.flipDirection = owner->debug.flipLight;

    // Cells to sweep around the camera cell: the drawn outer edge rounded up to cells, plus one cell of margin.
    const int slotRadius = static_cast<int>(drawOuter / band.slotCell) + 2;
    const int32_t cgx = static_cast<int32_t>(std::floor(camH.x / band.slotCell));
    const int32_t cgz = static_cast<int32_t>(std::floor(camH.y / band.slotCell));

    const float cellSize = band.useCoarse ? RainCover::COARSE_CELL : RainCover::MID_CELL;

    for (int dx = -slotRadius; dx <= slotRadius; ++dx)
        for (int dz = -slotRadius; dz <= slotRadius; ++dz)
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

            // Only a fraction of the slots is occupied in a cycle (both sheet bands occupy all of them).
            if (RainHash::U01(RainHash::Hash(cs, 59)) >= band.slotOccupancy)
                continue;

            const float hold = kHoldMin + (kHoldMax - kHoldMin) * RainHash::U01(RainHash::Hash(cs, 52));
            const float age = tau - kCardFade;
            if (age < 0.0f || age >= hold)
                continue;   // the slot is between its cycles

            // Hashed offset of up to half the grid in both axes, so no rows of slots are visible (Part A).
            const glm::vec2 h((static_cast<float>(gx) + 0.5f + (RainHash::U01(RainHash::Hash(cs, 53)) - 0.5f)) * band.slotCell,
                              (static_cast<float>(gz) + 0.5f + (RainHash::U01(RainHash::Hash(cs, 54)) - 0.5f)) * band.slotCell);
            const float dHs = glm::length(h - camH);
            if (dHs < inner || dHs > drawOuter)
                continue;

            const float width = band.widthMin + (band.widthMax - band.widthMin) * RainHash::U01(RainHash::Hash(cs, 55));

            // The sheet may stand only where EVERY cover cell under its width passes the band's open test and
            // their landY span stays below the band's step; the bottom sits at the lowest of those landY (Part A).
            // The base line runs across the view direction, sampled at cover-cell spacing.
            glm::vec2 toCam = camH - h;
            const float toCamLen = glm::length(toCam);
            if (toCamLen < 1e-4f)
                continue;
            toCam /= toCamLen;
            const glm::vec2 sideDir(-toCam.y, toCam.x);
            const int nSamples = std::max(2, static_cast<int>(std::ceil(width / cellSize)) + 1);

            float landMin = std::numeric_limits<float>::max();
            float landMax = -std::numeric_limits<float>::max();
            float newestKnown = 0.0f;
            bool allOpen = true;
            for (int i = 0; i < nSamples; ++i)
            {
                const float f = static_cast<float>(i) / static_cast<float>(nSamples - 1) - 0.5f;
                const glm::vec2 q = h + sideDir * (f * width);
                const int32_t cix = static_cast<int32_t>(std::floor(q.x / cellSize));
                const int32_t ciz = static_cast<int32_t>(std::floor(q.y / cellSize));
                const bool open = band.useCoarse ? cover.CoarseCurtainOpen(cix, ciz) : cover.MidCardOpen(cix, ciz);
                const RainCoverSample* smp = band.useCoarse ? cover.FindCoarse(cix, ciz) : cover.FindMid(cix, ciz);
                if (!open || smp == nullptr)
                {
                    allOpen = false;
                    break;
                }
                landMin = std::min(landMin, smp->landY);
                landMax = std::max(landMax, smp->landY);
                newestKnown = std::max(newestKnown, smp->knownAt);
            }
            if (!allOpen || landMax - landMin >= band.coverStep)
                continue;

            const float bottomY = landMin - band.bottomSink;
            // Far curtains run from the bottom up past the camera; mid sheets keep their hashed height range.
            const float height = band.topAboveCamera > 0.0f
                ? std::max(band.heightMin, cam.y + band.topAboveCamera - bottomY)
                : band.heightMin + (band.heightMax - band.heightMin) * RainHash::U01(RainHash::Hash(cs, 56));

            // The bottom sits on the lowest landing surface under the sheet, slightly below it; the card runs up
            // along -axis. The base is centred on the slot's rain-space position.
            const glm::vec3 bottom(h.x - s.x * bottomY, bottomY, h.y - s.y * bottomY);

            CardRecord card;
            card.centre = bottom - axis * (height * 0.5f);
            card.axis = axis;
            card.width = width;
            card.height = height;
            card.variant = static_cast<uint8_t>(RainHash::Hash(cs, 57) % 4);

            // World-anchored V (Part D): V comes from the world height, never from the quad's own height, so a
            // world point keeps its V when the quad grows, shrinks or moves vertically. V = 0 at the top and
            // grows downward; the fall scroll moves the streaks down at the fall speed.
            const float topY = bottomY - axis.y * height;
            // Sheets fall at different speeds, the fast ones with longer streaks.
            const float sheetTexHeight = texHeight * glm::mix(kSlowest, kFastest, RainHash::U01(RainHash::Hash(cs, 58)));
            card.vScale = height / sheetTexHeight;
            card.vOffset = phase - scroll - topY / sheetTexHeight;
            card.vOffset -= std::floor(card.vOffset);

            // Alpha (Part F): the sheet stands for rain in a slab of slot area / sheet width; its target
            // coverage is 1 - exp(-tau x depth), divided by the d1 texture's mean alpha, then x the user's
            // cardAlpha / farAlpha. The hand-over weight (1 - w) scales the optical depth, so the drops thin by
            // rank while the sheets thicken and the total rain density stays the same through the zone.
            const float depth = band.slotCell * band.slotCell / width;
            const float r1 = (band.isFar ? nr + kMidBandWidth : nr)
                             + (RainHash::U01(RainHash::Hash(cs, 8)) * 2.0f - 1.0f) * kHandoverJitter;
            const float innerFade = glm::smoothstep(r1, r1 + band.innerFadeWidth, dHs);
            const float outerFade = band.isFar
                ? 1.0f - glm::smoothstep(band.outerFadeStart, band.outerFadeEnd, dHs)
                : 1.0f - glm::smoothstep(outer - kMidOuterFade, outer, dHs);
            const float lifeFade = std::clamp(std::min(age, hold - age) / kCardFade, 0.0f, 1.0f);
            // Cell fade (Part D): a cell traced late or re-traced never switches its rain on in one frame.
            const float cellFade = std::clamp((coverTime - newestKnown) / RainCover::kCellFade, 0.0f, 1.0f);
            // The density sheet uses the same S as the drops; the far band's exponent glides 1 -> 2 with
            // distance, and its g glides down from the drops' g over the first kFarGlide metres of the band.
            const float sheetExp = band.isFar ? RainCardBand::SheetExponent(dHs) : 1.0f;
            const float sheet = std::pow(weather.Sheet(h), sheetExp);
            // The distance strength raises the optical depth, so coverage saturates and streaks come before opacity.
            const float tauEff = tauBase * sheet * innerFade * RainDensity::DistanceGain(p, dHs);
            const float cov = RainDensity::Coverage(tauEff, depth);
            // Density levels (Part G): rho is the coverage relative to d1 alone at alpha 1; e2/e3 hold only the
            // extra streaks, so fading them in adds streaks and never dims the ones already shown. Above rho 4
            // the alpha itself grows.
            const float rho = cov / aD1;
            const float w2 = std::clamp(rho - 1.0f, 0.0f, 1.0f);
            const float w3 = std::clamp((rho - 2.0f) * 0.5f, 0.0f, 1.0f);
            float a1 = std::min(1.0f, rho);
            if (rho > 4.0f)
                a1 *= rho * 0.25f;
            const float fade = lifeFade * outerFade * cellFade;
            card.alpha[0] = std::clamp(a1 * bandAlpha * fade, 0.0f, 1.0f);
            card.alpha[1] = std::clamp(w2 * bandAlpha * fade, 0.0f, 1.0f);
            card.alpha[2] = std::clamp(w3 * bandAlpha * fade, 0.0f, 1.0f);
            if (card.alpha[0] < 0.002f && card.alpha[1] < 0.002f && card.alpha[2] < 0.002f)
                continue;

            // One lightvol sample per card at its centre, fog applied on the CPU like the drops (RAIN_DESIGN.md 9).
            const float g = band.isFar ? RainCardBand::FarG(p, dHs) : p.gDrop;
            card.radiance = RainLighting::Shade(owner->LightCache().Get(card.centre), card.centre, cam, g, lightParams);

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
        const glm::vec3 top = c.centre - c.axis * (c.height * 0.5f);
        const glm::vec3 bottom = c.centre + c.axis * (c.height * 0.5f);

        // Mid: the trace runs from the card's top along the rain direction; a hit more than kCardBadAbove above
        // the card's bottom means the card stands under a roof or inside geometry. The card's own landing
        // surface sits kBottomSink below the bottom, so it never trips the check.
        // Far: the centre column from 2 m above the bottom up to the card's top; any hit is a curtain standing
        // under or through a roof.
        glm::vec3 start = band.isFar ? bottom - c.axis * kFarBadAbove : top;
        const glm::vec3 end = band.isFar ? top : bottom + c.axis * kCardBadProbe;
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
            if (band.isFar || hit.position.y > bottom.y + kCardBadAbove)
            {
                if (band.isFar)
                    ++owner->stats.farBad;
                else
                    ++owner->stats.cardBad;
            }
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
    instancesE2.clear();
    instancesE3.clear();
    alphaSum = 0.0f;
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

        // U is not a texture coordinate here: fs_rain_soft reads the band and the atlas variant (4 side by side)
        // from U / 2 and the position across the sheet, times the band's repeat (under 2), from the rest. V is
        // world-anchored and wrapped (Part D).
        const float code = static_cast<float>((band.isFar ? 4 : 0) + c.variant) * 2.0f;
        const glm::vec4 uv(code, c.vOffset, band.uRepeat, c.vScale);
        const glm::vec4 model0(side * c.width, 0.0f);
        const glm::vec4 model1(-c.axis * c.height, 0.0f);
        const glm::vec4 model2(nrm, 0.0f);
        const glm::vec4 model3(c.centre, 1.0f);

        // One instance per density level on the same quad; the e2/e3 levels only where their weight is non-zero.
        auto push = [&](std::vector<InstanceData>& out, float alpha)
        {
            InstanceData inst;
            inst.model[0] = model0;
            inst.model[1] = model1;
            inst.model[2] = model2;
            inst.model[3] = model3;
            inst.UvPositionAndScale = uv;
            inst.Color = glm::vec4(rgb, alpha);
            out.push_back(inst);
            alphaSum += alpha;
        };
        push(instances, c.alpha[0]);
        if (c.alpha[1] >= 0.002f)
            push(instancesE2, c.alpha[1]);
        if (c.alpha[2] >= 0.002f)
            push(instancesE3, c.alpha[2]);
    }

    if (band.isFar)
        owner->stats.farAlphaSum = alphaSum;
    else
        owner->stats.cardAlphaSum = alphaSum;

}

void RainCardEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    Texture* texD1 = AssetRegistry::GetTextureFromFile(textureD1);
    Texture* texE2 = AssetRegistry::GetTextureFromFile(textureE2);
    Texture* texE3 = AssetRegistry::GetTextureFromFile(textureE3);
    cardCommand.Instances = std::move(instances);
    cardCommandE2.Instances = std::move(instancesE2);
    cardCommandE3.Instances = std::move(instancesE3);
    // Until the async upload lands the shader binds its black fallback (Shader.cpp: SetTexture): draw nothing.
    auto ready = [](Texture* tex)
    {
        return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
    };
    if (!ready(texD1))
    {
        cardCommand.Instances.clear();
        texD1 = nullptr;
    }
    if (!ready(texE2))
    {
        cardCommandE2.Instances.clear();
        texE2 = nullptr;
    }
    if (!ready(texE3))
    {
        cardCommandE3.Instances.clear();
        texE3 = nullptr;
    }
    cardCommand.ResolvedTexture = texD1;
    cardCommandE2.ResolvedTexture = texE2;
    cardCommandE3.ResolvedTexture = texE3;
    cardCommand.IsDecal = false;
    cardCommandE2.IsDecal = false;
    cardCommandE3.IsDecal = false;
    cardCommand.PixelShader = PixelShader;
    cardCommandE2.PixelShader = PixelShader;
    cardCommandE3.PixelShader = PixelShader;
    cardCommand.BlendMode = BlendMode;
    cardCommand.PastSky = true;   // drawn first of the three
    cardCommandE2.BlendMode = BlendMode;
    cardCommandE3.BlendMode = BlendMode;
    cardCommand.Water = cardCommandE2.Water = cardCommandE3.Water = RainDrawCommand::WaterOf(owner->FrameProfile());

    SyncCommandFlags(cardCommand);
    SyncCommandFlags(cardCommandE2);
    SyncCommandFlags(cardCommandE3);
}
