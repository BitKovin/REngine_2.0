#include "RainPatchEmitter.h"
#include "RainSystem.h"
#include "RainDropEmitter.h"
#include "RainSplashEmitter.h"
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
    // The density sheet's gusts are some ten metres wide: one landing rate per 2 x 2 spots (4 m).
    constexpr int kRateShift = 1;

    constexpr float kWidth = 1.6f;                // m: the atlas splashes come out at the single splashes' size
    constexpr float kHeight = 0.6f;               // m, flatter than the cell, as impacts look at a low angle
    constexpr float kContactBelowCentre = 0.4f;   // of the height: the nearest splashes of the cell stand on the ground

    // Each spot holds two patches half a life apart, fading in and out so their strengths add to one. Each life
    // takes a new place, mirroring and start frame, so no spot repeats itself. A life is hardly longer than one splash:
    // the same splashes coming back in the same place would look painted on the ground.
    constexpr int kLayers = 2;
    constexpr double kLife = 0.4;                 // s
    constexpr double kLoop = 0.32;                // s for the atlas row's 8 frames: splashes as long as the singles'

    // Beyond the fine cover the patches stand on the coarse one: each of its cells has this many spots.
    constexpr int kCoarseSpots = 8;
    constexpr float kEnd = 190.0f;                // m, no patches from here on
    constexpr float kCoarseMargin = 16.0f;        // m, inside the region the coarse cover knows
    constexpr float kHandover = 24.0f;            // m, over which the coarse spots take over from the fine ones
    constexpr float kKnownMargin = 2.0f;          // m, inside the region the fine cover knows

    // With the distance the patches grow, get fewer and fade, so no line shows where they end.
    constexpr float kGrowFrom = 25.0f;            // m
    constexpr float kEvenFrom = 30.0f;            // m
    constexpr float kThinFrom = 40.0f;            // m
    constexpr float kFaintest = 0.003f;           // patches under this alpha are not drawn
    constexpr float kRadiusFall = 0.25f;          // m per frame
    // All patches are built anew every so often, a share of them each frame; in between they stand as they are. The
    // atlas shows 25 pictures a second. The camera may turn meanwhile, so more than the view is built.
    constexpr float kPassPeriod = 0.03f;          // s
    constexpr float kPassMargin = 0.25f;          // rad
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
    // The same for soft ground: row 3 and row 2.
    float PuffAlpha(const std::string& look) { return look == "fine" ? 0.00196f : look == "spray" ? 0.00098f : 0.00171f; }
    float SoftPatchAlpha(const std::string& look) { return look == "fine" ? 0.0009f : look == "spray" ? 0.00039f : 0.00068f; }
    constexpr uint8_t kSoftRow = 2;

    float SizeAt(float distance) { return std::pow(std::max(distance / kGrowFrom, 1.0f), 0.75f); }

    // The share of the splashes still shown. Ground bunches up towards the horizon, so equal splashes per square metre
    // get denser on the screen in proportion to the distance. The first factor undoes that; the second takes them
    // down evenly over the screen, whose height below the horizon goes with 1 / distance, to nothing at `end`.
    float AmountAt(float distance, float end)
    {
        const float even = std::min(1.0f, kEvenFrom / std::max(distance, 1e-3f));
        const float thin = (1.0f / std::max(distance, 1e-3f) - 1.0f / end) / (1.0f / kThinFrom - 1.0f / end);
        return even * std::clamp(thin, 0.0f, 1.0f);
    }

    // Most of the amount is the number of patches, the rest their strength.
    float NumberFor(float amount) { return std::pow(amount, 0.75f); }

    // How much of the patch with this rank (0..1) is there when `number` of them are: each fades, none switches.
    float RankFade(float rank, float number)
    {
        constexpr float kSoft = 0.3f;
        return std::clamp((number * (1.0f + kSoft) - rank) / kSoft, 0.0f, 1.0f);
    }
}

struct RainPatchEmitter::Frame
{
    const RainProfile& p;
    const RainWeather& weather;
    const RainCover& cover;
    RainLightParams light;
    glm::vec3 cam;
    glm::vec2 camH;            // the camera in rain space
    glm::vec2 ahead;           // its level view direction, 0 when it looks steeply up or down
    double time;               // rain time, s
    float coverTime;
    float gain;                // alpha of a 1 x patch per landing rate, for one spot per kSpacing^2 of hard ground
    float softGain;            // and of soft ground

    float Gain(uint8_t surface) const { return RainCover::IsSoft(surface) ? softGain : gain; }
    bool Behind(const glm::vec2& h, float margin) const { return glm::dot(h - camH, ahead) < -margin; }
    bool InView(const glm::vec3& point, float radius) const
    {
        return Camera::frustum.IsSphereVisible(point, radius + kPassMargin * glm::length(point - cam));
    }
    glm::vec3 Radiance(RainLightCache& cache, const glm::vec3& point, uint8_t surface) const
    {
        const glm::vec3 at = point + glm::vec3(0.0f, 0.05f, 0.0f);
        const float metal = surface == RS_DRY ? 1.0f : kRadiusMetal;
        return RainLighting::Shade(cache.Interpolated(at), at, cam, p.gSplash, light) * metal * p.splashBright;
    }
    // 0 for ground seen from underneath, such as a roof from the street: only what stands over its edge would show.
    float FromAbove(const glm::vec3& point, const glm::vec3& normal) const
    {
        return std::clamp(glm::dot(cam - point, normal) / 0.5f, 0.0f, 1.0f);
    }
    // The fine spots' share where both kinds stand.
    static float FineShare(float distance, float fineRadius)
    {
        return 1.0f - glm::smoothstep(fineRadius - kHandover, fineRadius, distance);
    }
};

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

void RainPatchEmitter::PreFinalizeEarlyJobs(std::vector<std::function<void()>>& jobs)
{
    if (step >= 0.0f)
        jobs.push_back([this, dt = step]() { Simulate(dt); });
    step = -1.0f;
}

void RainPatchEmitter::Simulate(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();

    rereads = kRereads;

    if (p.splashes && p.farSplashes > 0.0f && weather.IsOn() && weather.DensityShare() > 0.0f)
    {
        // The radii hold for a whole pass, and shrink gently when the cover knows less.
        if (pass.row == 0)
        {
            const float fall = kRadiusFall * std::max(1.0f, 60.0f * kPassPeriod);
            fineRadius = std::max(cover.FineKnownRadius() - kKnownMargin, fineRadius - fall);
            endRadius = std::max(std::min(kEnd, cover.CoarseKnownRadius() - kCoarseMargin), endRadius - fall);
            pass.camH = cover.ToRainSpace(Camera::position);
            building.clear();
        }

        RainLightParams light;
        light.kAmbient = p.kAmbient;
        light.kBack = p.kBack;
        light.kForward = p.kForward;
        light.glintCap = p.glintCap;
        light.flipDirection = owner->debug.flipLight;

        const glm::vec3 forward = MathHelper::GetForwardVector(Camera::finalizedRotation);
        const bool level = std::abs(forward.y) < kLevelPitch;

        // Coverage of one crown over its life, per impact; times the impacts per m^2 and s gives what a square
        // metre of single splashes shows, and a spot's patches take over the share the singles no longer do.
        const std::string style = p.LookOrDefault();
        const float crown = p.splashSize * (0.10f + 0.04f * kMeanDiameter);
        const float perCover = crown * crown * kSpacing * kSpacing / (kWidth * kHeight * RainCover::CELL * RainCover::CELL)
                               * p.farSplashes * p.visibility;
        const float gain = perCover * p.splashAlpha * kCrownLife * CrownAlpha(style) / PatchAlpha(style);
        const float puff = RainSplashEmitter::kPuffSize * RainSplashEmitter::kPuffSize * RainSplashEmitter::kPuffLife;
        const float softGain = perCover * p.puffAlpha * puff * PuffAlpha(style) / SoftPatchAlpha(style);

        const Frame frame{ p, weather, cover, light, Camera::position, cover.ToRainSpace(Camera::position),
                           level ? glm::normalize(glm::vec2(forward.x, forward.z)) : glm::vec2(0.0f),
                           weather.Time(), cover.CoverTime(), gain, softGain };
        const int fineReach = static_cast<int>(fineRadius / kSpacing) + 1;
        const int coarseReach = static_cast<int>(endRadius / RainCover::COARSE_CELL) + 1;
        const int fineRows = 2 * fineReach + 1, rows = fineRows + 2 * coarseReach + 1;
        pass.owed += static_cast<float>(rows) * dt / kPassPeriod;
        const bool probe = owner->debug.floatCheck && owner->debug.floatProbe;
        for (; (pass.owed >= 1.0f || probe) && pass.row < rows; ++pass.row)
        {
            pass.owed -= 1.0f;
            if (endRadius <= kThinFrom)
                continue;
            if (pass.row < fineRows)
                AddFineSpots(frame, fineReach, pass.row - fineReach);
            else
                AddCoarseSpots(frame, coarseReach, pass.row - fineRows - coarseReach);
        }
        if (pass.row >= rows)
        {
            pass.row = 0;
            pass.owed = std::clamp(pass.owed, 0.0f, 1.0f);
            drawn.swap(building);
            changed = true;
        }
    }
    else if (!drawn.empty() || pass.row > 0)
    {
        drawn.clear();
        pass.row = 0;
        changed = true;
    }

    owner->stats.patches = static_cast<int>(drawn.size());
    updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // A test, not part of the rain's cost: after the timing, on the frame the look test asks for.
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        CheckFloating(drawn);
}

void RainPatchEmitter::AddFineSpots(const Frame& f, int reach, int dx)
{
    const int32_t cgx = static_cast<int32_t>(std::floor(pass.camH.x / kSpacing));
    const int32_t cgz = static_cast<int32_t>(std::floor(pass.camH.y / kSpacing));

    // The rates of this row and the one that shares its blocks.
    const int blocks = ((2 * reach) >> kRateShift) + 2;
    const int32_t blockX = (cgx + dx) >> kRateShift;
    const int32_t blockZ = (cgz - reach) >> kRateShift;
    if (dx == -reach || blockX != ratesX)
        blockRates.assign(static_cast<size_t>(blocks), -1.0f);
    ratesX = blockX;

    {
        for (int dz = -reach; dz <= reach; ++dz)
        {
            const int32_t gx = cgx + dx;
            const int32_t gz = cgz + dz;
            const glm::vec2 h((static_cast<float>(gx) + 0.5f) * kSpacing, (static_cast<float>(gz) + 0.5f) * kSpacing);
            const float d = glm::length(h - f.camH);
            if (d > fineRadius || f.Behind(h, kBehind + kPassMargin * d))
                continue;
            const float missing = 1.0f - RainDropEmitter::SingleSplashShare(f.p, d);
            if (missing <= 0.0f)
                continue;
            const uint32_t seed = RainHash::Hash(RainHash::Cell(gx, gz), kPatchSalt);
            const float amount = AmountAt(d, endRadius), number = NumberFor(amount);
            const float shown = RankFade(RainHash::U01(RainHash::Hash(seed, 9)), number);
            if (shown <= 0.0f)
                continue;
            const float size = SizeAt(d);
            const Spot* spot = SpotAt(gx, gz);
            if (spot == nullptr || !f.InView(spot->point, kWidth * size))
                continue;

            const float above = f.FromAbove(spot->point, spot->normal);
            if (above <= 0.0f)
                continue;

            const float fade = missing * above * Frame::FineShare(d, fineRadius)
                               * std::clamp((f.coverTime - spot->knownAt) / RainCover::kCellFade, 0.0f, 1.0f);
            // Impacts per cell and s follow the density sheet like the drops.
            float& rate = blockRates[static_cast<size_t>((gz >> kRateShift) - blockZ)];
            if (rate < 0.0f)
                rate = RainDropEmitter::NearLandingRate(f.weather, f.p, f.weather.Sheet(h));
            const float strength = f.Gain(spot->surface) * fade * rate * shown * amount / (number * size * size);
            if (strength < kFaintest)
                continue;
            AddPatches(f, spot->point, spot->normal, spot->surface, f.Radiance(owner->LightCache(), spot->point, spot->surface), seed,
                       strength, size, kJitter);
        }
    }
}

void RainPatchEmitter::AddCoarseSpots(const Frame& f, int reach, int dx)
{
    constexpr float cell = RainCover::COARSE_CELL;
    const int32_t cgx = static_cast<int32_t>(std::floor(pass.camH.x / cell));
    const int32_t cgz = static_cast<int32_t>(std::floor(pass.camH.y / cell));
    const float share = cell * cell / (kSpacing * kSpacing * kCoarseSpots);   // fine spots one coarse spot stands for

    {
        for (int dz = -reach; dz <= reach; ++dz)
        {
            const int32_t ix = cgx + dx;
            const int32_t iz = cgz + dz;
            const glm::vec2 middle((static_cast<float>(ix) + 0.5f) * cell, (static_cast<float>(iz) + 0.5f) * cell);
            const float dMiddle = glm::length(middle - f.camH);
            if (dMiddle > endRadius + cell || dMiddle < fineRadius - kHandover - cell || f.Behind(middle, cell + kPassMargin * dMiddle))
                continue;
            const RainCoverSample* sample = f.cover.FindCoarse(ix, iz);
            if (sample == nullptr || !f.InView(sample->point, cell))
                continue;
            const float above = f.FromAbove(sample->point, sample->normal);
            if (above <= 0.0f)
                continue;

            const float rate = RainDropEmitter::NearLandingRate(f.weather, f.p, f.weather.Sheet(middle));
            glm::vec3 radiance(-1.0f);
            const uint32_t cellSeed = RainHash::Hash(RainHash::Cell(ix, iz), kPatchSalt + 1);
            for (int i = 0; i < kCoarseSpots; ++i)
            {
                const uint32_t seed = RainHash::Hash(cellSeed, static_cast<uint32_t>(i));
                const glm::vec2 offset = (glm::vec2(RainHash::U01(RainHash::Hash(seed, 10)),
                                                    RainHash::U01(RainHash::Hash(seed, 11))) - 0.5f) * (cell - 2.0f * kJitter);
                const float d = glm::length(middle + offset - f.camH);
                const float fine = Frame::FineShare(d, fineRadius);
                if (d >= endRadius || fine >= 1.0f)
                    continue;
                const float amount = AmountAt(d, endRadius), number = NumberFor(amount);
                const float rank = (static_cast<float>(i) + RainHash::U01(RainHash::Hash(cellSeed, 12))) / kCoarseSpots;
                const float shown = RankFade(rank, number);
                if (shown <= 0.0f)
                    continue;

                float knownAt = 0.0f;
                if (!f.cover.OpenGroundCoarse(ix, iz, offset.x < 0.0f ? -1 : 1, offset.y < 0.0f ? -1 : 1, sample, knownAt))
                    continue;
                const float size = SizeAt(d);
                const float strength = f.Gain(sample->surface) * share * rate * above * (1.0f - fine)
                                       * shown * amount / (number * size * size)
                                       * std::clamp((f.coverTime - knownAt) / RainCover::kCellFade, 0.0f, 1.0f);
                if (strength < kFaintest)
                    continue;

                // On the plane of the cell's sample.
                const glm::vec2 from = middle + offset - f.cover.ToRainSpace(sample->point);
                const glm::vec3& n = sample->normal;
                const glm::vec3 point = sample->point + glm::vec3(from.x, -(n.x * from.x + n.z * from.y) / n.y, from.y);
                if (radiance.x < 0.0f)
                    radiance = f.Radiance(owner->LightCache(), sample->point, sample->surface);
                AddPatches(f, point, n, sample->surface, radiance, seed, strength, size, kJitter);
            }
        }
    }
}

void RainPatchEmitter::AddPatches(const Frame& f, const glm::vec3& point, const glm::vec3& normal, uint8_t surface,
                                  const glm::vec3& radiance, uint32_t seed, float strength, float size, float jitter)
{
    for (int k = 0; k < kLayers; ++k)
    {
        const double cycle = f.time / kLife + RainHash::U01(RainHash::Hash(seed, 1)) + static_cast<double>(k) / kLayers;
        const double n = std::floor(cycle);
        const float in = std::sin(3.14159265f * static_cast<float>(cycle - n));
        const uint32_t cs = RainHash::Hash(RainHash::Hash(seed, static_cast<uint32_t>(k + 2)), static_cast<uint32_t>(n));

        Record r;
        r.alpha = std::min(1.0f, strength * in * in);
        if (r.alpha < kFaintest)
            continue;
        const glm::vec2 o = (glm::vec2(RainHash::U01(RainHash::Hash(cs, 1)), RainHash::U01(RainHash::Hash(cs, 2))) * 2.0f
                             - 1.0f) * jitter;
        r.base = point + glm::vec3(o.x, -(normal.x * o.x + normal.z * o.y) / normal.y, o.y);
        r.radiance = radiance;
        r.size = size;
        const double loop = f.time / kLoop + RainHash::U01(RainHash::Hash(cs, 3));
        r.frame = static_cast<uint8_t>(static_cast<int>((loop - std::floor(loop)) * 8.0) & 7);
        r.mirrored = (RainHash::Hash(cs, 4) & 1) != 0;
        r.row = RainCover::IsSoft(surface) ? kSoftRow : 0;
        building.push_back(r);
    }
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
            const glm::vec3 at = r.base + o * (0.5f * kWidth * r.size);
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
    if (!changed)
    {
        owner->stats.patchUpdateMs = updateMs;
        return;   // the command still holds them
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec3 camRight = MathHelper::GetRightVector(Camera::finalizedRotation);

    instances.clear();
    instances.reserve(drawn.size());
    float alphaSum = 0.0f;

    for (const Record& r : drawn)
    {
        InstanceData inst = RainSprite::Upright(r.base + glm::vec3(0.0f, kContactBelowCentre * kHeight * r.size, 0.0f),
                                                kWidth * r.size, kHeight * r.size, cam, camRight);
        inst.Color = glm::vec4(RainLighting::ApplyFog(r.radiance, glm::length(r.base - cam)), r.alpha);
        inst.UvPositionAndScale = RainSprite::WithGaze(glm::vec4((r.frame + (r.mirrored ? 1 : 0)) / 8.0f, r.row / 4.0f,
                                                                 (r.mirrored ? -1.0f : 1.0f) / 8.0f, 1.0f / 4.0f),
                                                       RainSprite::GazeAt(r.base));
        instances.push_back(inst);
        alphaSum += r.alpha;
    }

    owner->stats.patchAlphaSum = alphaSum;
    owner->stats.patchUpdateMs = updateMs
        + std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainPatchEmitter::FinalizeFrameData()
{
    if (changed)
        patchCommand.Instances.swap(instances);
    changed = false;
    RainSprite::Commit(patchCommand, texture, PixelShader);
    patchCommand.Water = RainDrawCommand::WaterOf(owner->FrameProfile());
    SyncCommandFlags(patchCommand);
}

// Nothing to draw adds no command, so with the patches off the frame's draw list is as without them.
void RainPatchEmitter::CollectDrawCommands(std::vector<IDrawCommand*>& out)
{
    if (!patchCommand.Instances.empty())
        out.push_back(&patchCommand);
}
