#include "RainPatchEmitter.h"
#include "RainSystem.h"
#include "RainDropEmitter.h"
#include "RainSprite.h"

#include <Camera.h>
#include <MathHelper.hpp>

#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    constexpr uint32_t kPatchSalt = 0x50544348;   // "PTCH": keeps the patch hashes apart from the other bands'

    // Spots stand on a rain-space grid of this many cover cells; a spot needs the cells this far around its
    // centre to be open level ground, which covers the quad and its jitter.
    constexpr int kSpotCells = 4;
    constexpr int kOpenRadius = 2;
    constexpr float kSpacing = kSpotCells * RainCover::CELL;   // m
    constexpr float kJitter = 0.45f;              // m, a patch stands this far from its spot's centre at most
    constexpr float kRetry = 0.5f;                // s, a closed spot is checked again
    // Spots read from a cover grid that was replaced keep drawing and are read again this many a frame.
    constexpr int kRereads = 500;
    // The density sheet's features are tens of metres wide: one landing rate per 8 x 8 spots (12 m).
    constexpr int kRateShift = 3;

    constexpr float kWidth = 1.6f;                // m: the atlas splashes come out at the single splashes' size
    constexpr float kHeight = 0.6f;               // m, flatter than the cell, as impacts look at a low angle
    constexpr float kContactBelowCentre = 0.4f;   // of the height: the nearest splashes of the cell stand on the ground

    // Each spot holds two patches half a life apart, fading in and out so their strengths add to one. Each life
    // takes a new place, mirroring and start frame, so no spot repeats itself.
    constexpr int kLayers = 2;
    constexpr double kLife = 1.6;                 // s
    constexpr double kLoop = 0.32;                // s for the atlas row's 8 frames: splashes as long as the singles'

    constexpr float kMaxDistance = 90.0f;         // m
    constexpr float kEdgeFade = 12.0f;            // m, patches fade out over this much before the outer edge
    constexpr float kKnownMargin = 2.0f;          // m, inside the region the fine cover knows
    constexpr float kRadiusFall = 0.25f;          // m per frame
    // Spots this far behind a level camera are out of view and are not even looked up.
    constexpr float kBehind = 4.0f;               // m, covers the patch size and rain space's shear
    constexpr float kLevelPitch = 0.7f;           // |forward.y| under this: nothing behind the camera shows

    // Matching the single splashes' brightness per m^2: what one of their crowns covers over its life ...
    constexpr float kCrownLife = 0.225f;          // s, mean of the splash emitter's 0.15 - 0.3
    constexpr float kMeanDiameter = 2.17f;        // mm, mean of the drops' size distribution
    constexpr float kRadiusMetal = 1.25f;         // the splash emitter's gain on metal and glass

    // ... and the atlases' mean alpha per look: rain_splashes.png rows 0-2 and rain_patches.png row 0.
    float CrownAlpha(const std::string& look) { return look == "fine" ? 0.0041f : look == "spray" ? 0.00215f : 0.0064f; }
    float PatchAlpha(const std::string& look) { return look == "fine" ? 0.00143f : look == "spray" ? 0.00062f : 0.0032f; }
}

RainPatchEmitter::RainPatchEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_rain_spray";   // the water film; keeps the faint texels of a far, mipped atlas
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

float RainPatchEmitter::GetDistanceToCamera() { return 1.2f; }

void RainPatchEmitter::SetLook(const std::string& name)
{
    look = name;
    texture = "GameData/textures/particles/rain/" + name + "/rain_patches.png";
}

bool RainPatchEmitter::TextureReady() const
{
    return RainSprite::Ready(AssetRegistry::GetTextureFromFile(texture));
}

const RainPatchEmitter::Spot* RainPatchEmitter::SpotAt(int32_t gx, int32_t gz)
{
    const RainCover& cover = owner->Cover();
    Spot& spot = spots[static_cast<size_t>(gx & (kSpotWrap - 1)) * kSpotWrap + static_cast<size_t>(gz & (kSpotWrap - 1))];
    const bool stale = spot.read && spot.grid != cover.Generation() && rereads > 0;
    if (!spot.read || spot.gx != gx || spot.gz != gz || stale)
    {
        rereads -= stale ? 1 : 0;
        spot = Spot();
        spot.gx = gx;
        spot.gz = gz;
    }
    if (!spot.open && (!spot.read || cover.CoverTime() >= spot.retryAt))
    {
        spot.read = true;
        spot.grid = cover.Generation();
        const int32_t ix = gx * kSpotCells + kSpotCells / 2;
        const int32_t iz = gz * kSpotCells + kSpotCells / 2;
        const RainCoverSample* centre = nullptr;
        spot.open = cover.OpenGround(ix, iz, kOpenRadius, centre, spot.knownAt);
        if (spot.open)
        {
            // The centre cell's sample, moved along its plane to the middle of the spot.
            const glm::vec2 offset = (glm::vec2(static_cast<float>(ix), static_cast<float>(iz)) + 0.5f) * RainCover::CELL
                                     - cover.ToRainSpace(centre->point);
            const glm::vec3& n = centre->normal;
            spot.point = centre->point + glm::vec3(offset.x, -(n.x * offset.x + n.z * offset.y) / n.y, offset.y);
            spot.normal = n;
            spot.surface = centre->surface;
        }
        else
            spot.retryAt = cover.CoverTime() + kRetry;
    }
    return spot.open ? &spot : nullptr;
}

void RainPatchEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();

    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();

    rereads = kRereads;

    if (p.splashes && p.farSplashes > 0.0f && weather.IsOn() && weather.DensityFraction() > 0.0f)
    {
        const float target = std::min(kMaxDistance, cover.FineKnownRadius() - kKnownMargin);
        drawRadius = std::max(target, drawRadius - kRadiusFall);

        RainLightParams lightParams;
        lightParams.kAmbient = p.kAmbient;
        lightParams.kBack = p.kBack;
        lightParams.kForward = p.kForward;
        lightParams.glintCap = p.glintCap;
        lightParams.flipDirection = owner->debug.flipLight;

        const glm::vec3 cam = Camera::position;
        const glm::vec2 camH = cover.ToRainSpace(cam);
        const double t = weather.Time();
        const float coverTime = cover.CoverTime();
        const glm::vec3 forward = MathHelper::GetForwardVector(Camera::finalizedRotation);
        const bool level = std::abs(forward.y) < kLevelPitch;
        const glm::vec2 ahead = level ? glm::normalize(glm::vec2(forward.x, forward.z)) : glm::vec2(0.0f);

        // Coverage of one crown over its life, per impact; times the impacts per m^2 and s gives what a square
        // metre of single splashes shows, and a spot's patches take over the share the singles no longer do.
        const float crown = p.splashSize * (0.10f + 0.04f * kMeanDiameter);
        const float perImpact = crown * crown * CrownAlpha(p.LookOrDefault()) * p.splashAlpha * kCrownLife;
        const float patchCover = kWidth * kHeight * PatchAlpha(p.LookOrDefault());
        const float gain = perImpact * kSpacing * kSpacing / (patchCover * RainCover::CELL * RainCover::CELL)
                           * p.farSplashes * p.visibility;

        const int reach = static_cast<int>(drawRadius / kSpacing) + 1;
        const int32_t cgx = static_cast<int32_t>(std::floor(camH.x / kSpacing));
        const int32_t cgz = static_cast<int32_t>(std::floor(camH.y / kSpacing));

        const int blocks = ((2 * reach) >> kRateShift) + 2;
        blockRates.assign(static_cast<size_t>(blocks) * blocks, -1.0f);
        const int32_t blockX = (cgx - reach) >> kRateShift;
        const int32_t blockZ = (cgz - reach) >> kRateShift;

        for (int dx = -reach; dx <= reach; ++dx)
            for (int dz = -reach; dz <= reach; ++dz)
            {
                const int32_t gx = cgx + dx;
                const int32_t gz = cgz + dz;
                const glm::vec2 h((static_cast<float>(gx) + 0.5f) * kSpacing, (static_cast<float>(gz) + 0.5f) * kSpacing);
                const float d = glm::length(h - camH);
                if (d > drawRadius || glm::dot(h - camH, ahead) < -kBehind)
                    continue;
                const float missing = 1.0f - RainDropEmitter::SingleSplashShare(p, d);
                if (missing <= 0.0f)
                    continue;
                const Spot* spot = SpotAt(gx, gz);
                if (spot == nullptr || !Camera::frustum.IsSphereVisible(spot->point, kWidth))
                    continue;

                const float fade = missing * (1.0f - glm::smoothstep(drawRadius - kEdgeFade, drawRadius, d))
                                   * std::clamp((coverTime - spot->knownAt) / RainCover::kCellFade, 0.0f, 1.0f);
                // Impacts per cell and s follow the density sheet like the drops.
                float& rate = blockRates[static_cast<size_t>((gx >> kRateShift) - blockX) * blocks
                                         + static_cast<size_t>((gz >> kRateShift) - blockZ)];
                if (rate < 0.0f)
                    rate = RainDropEmitter::NearLandingRate(weather, p, weather.Sheet(h));
                const float strength = gain * fade * rate;
                if (strength < 0.01f)
                    continue;

                const glm::vec3 shadePos = spot->point + glm::vec3(0.0f, 0.05f, 0.0f);
                const float metal = spot->surface == RS_DRY ? 1.0f : kRadiusMetal;
                const glm::vec3 radiance = RainLighting::Shade(owner->LightCache().Interpolated(shadePos), shadePos, cam,
                                                               p.gSplash, lightParams) * metal * p.splashBright;

                const uint32_t seed = RainHash::Hash(RainHash::Cell(gx, gz), kPatchSalt);
                for (int k = 0; k < kLayers; ++k)
                {
                    const double cycle = t / kLife + RainHash::U01(RainHash::Hash(seed, 1))
                                         + static_cast<double>(k) / kLayers;
                    const double n = std::floor(cycle);
                    const float in = std::sin(3.14159265f * static_cast<float>(cycle - n));
                    const uint32_t cs = RainHash::Hash(RainHash::Hash(seed, static_cast<uint32_t>(k + 2)),
                                                       static_cast<uint32_t>(n));

                    Record r;
                    r.alpha = std::min(1.0f, strength * in * in);
                    if (r.alpha < 0.01f)
                        continue;
                    const glm::vec2 o = (glm::vec2(RainHash::U01(RainHash::Hash(cs, 1)),
                                                   RainHash::U01(RainHash::Hash(cs, 2))) * 2.0f - 1.0f) * kJitter;
                    const glm::vec3& nrm = spot->normal;
                    r.base = spot->point + glm::vec3(o.x, -(nrm.x * o.x + nrm.z * o.y) / nrm.y, o.y);
                    r.radiance = radiance;
                    const double loop = t / kLoop + RainHash::U01(RainHash::Hash(cs, 3));
                    r.frame = static_cast<uint8_t>(static_cast<int>((loop - std::floor(loop)) * 8.0) & 7);
                    r.mirrored = (RainHash::Hash(cs, 4) & 1) != 0;
                    building.push_back(r);
                }
            }
    }

    owner->stats.patches = static_cast<int>(building.size());
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }
    updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // A test, not part of the rain's cost: after the timing, on the frame the look test asks for.
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        CheckFloating(published);
}

void RainPatchEmitter::CheckFloating(const std::vector<Record>& records) const
{
    const BodyType mask = static_cast<BodyType>(static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid));
    owner->stats.patchFloatChecked = 0;
    owner->stats.patchFloatBad = 0;
    // Rain comes down at a slant, so ground just under a roof edge is wet: "open above" is along the rain.
    const glm::vec2 slope = owner->Cover().Slope();
    const glm::vec3 upRain(-slope.x, 1.0f, -slope.y);
    const glm::vec3 offsets[5] = { glm::vec3(0.0f), glm::vec3(1, 0, 0), glm::vec3(-1, 0, 0), glm::vec3(0, 0, 1),
                                   glm::vec3(0, 0, -1) };
    for (const Record& r : records)
        for (const glm::vec3& o : offsets)
        {
            // Ground within 5 cm of the patch's base under its ends, and nothing above it up to 3 m.
            const glm::vec3 at = r.base + o * (0.5f * kWidth);
            const Physics::HitResult down = Physics::LineTrace(at + glm::vec3(0.0f, 0.3f, 0.0f),
                                                               at - glm::vec3(0.0f, 0.3f, 0.0f), mask);
            const Physics::HitResult up = Physics::LineTrace(at + glm::vec3(0.0f, 0.05f, 0.0f),
                                                             at + upRain * 3.0f, mask);
            ++owner->stats.patchFloatChecked;
            if (!down.hasHit || std::abs(down.position.y - at.y) > 0.05f || up.hasHit)
                ++owner->stats.patchFloatBad;
        }
}

void RainPatchEmitter::PreFinalize()
{
    const auto t0 = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(scratch);   // hand this frame's records over without copying them
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec3 camRight = MathHelper::GetRightVector(Camera::finalizedRotation);

    instances.clear();
    instances.reserve(scratch.size());
    float alphaSum = 0.0f;

    for (const Record& r : scratch)
    {
        InstanceData inst = RainSprite::Upright(r.base + glm::vec3(0.0f, kContactBelowCentre * kHeight, 0.0f),
                                                kWidth, kHeight, cam, camRight);
        inst.Color = glm::vec4(RainLighting::ApplyFog(r.radiance, glm::length(r.base - cam)), r.alpha);
        inst.UvPositionAndScale = glm::vec4((r.frame + (r.mirrored ? 1 : 0)) / 8.0f, 0.0f,
                                            (r.mirrored ? -1.0f : 1.0f) / 8.0f, 1.0f / 4.0f);
        instances.push_back(inst);
        alphaSum += r.alpha;
    }

    owner->stats.patchAlphaSum = alphaSum;
    owner->stats.patchUpdateMs = updateMs
        + std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainPatchEmitter::FinalizeFrameData()
{
    RainSprite::Commit(patchCommand, instances, texture, PixelShader);
    patchCommand.Water = RainDrawCommand::WaterOf(owner->FrameProfile());
    SyncCommandFlags(patchCommand);
}

// Nothing to draw adds no command, so with the patches off the frame's draw list is as without them.
void RainPatchEmitter::CollectDrawCommands(std::vector<IDrawCommand*>& out)
{
    if (!patchCommand.Instances.empty())
        out.push_back(&patchCommand);
}
