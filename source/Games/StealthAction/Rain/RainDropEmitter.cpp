#include "RainDropEmitter.h"
#include "RainSystem.h"
#include "RainLighting.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <AssetRegistry.h>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    inline int32_t PosMod(int32_t a, int32_t m) { return ((a % m) + m) % m; }

    // One band's settings (RAIN_DESIGN.md 6.1).
    struct BandSettings
    {
        int nb = 8;            // wrap size, even
        int layers = 2;        // K
        float slabAbove = 2.0f;
        float slabBelow = 2.0f;
        uint32_t salt = 0;
        float densityScale = 1.0f;
    };

    // Look-test floating check: the probe runs straight down from a drop's end point. It starts a little above
    // the end because the level's collision is one-sided: a ray that starts exactly on a surface misses it.
    constexpr float kDropFloatBias = 0.05f;
    constexpr float kDropFloatProbe = 2.0f;
    constexpr float kDropFloatTolerance = 0.15f;
    // A drop is measured while its landing age stays inside this window of rain time, so every landing is counted
    // once per window instead of on every frame it lies below its landing height.
    constexpr float kDropFloatWindow = 1.0f;

    BandSettings BandSettingsOf(uint8_t band, const RainProfile& p)
    {
        BandSettings b;
        if (band == 0)
        {
            // The drop grid IS the cover grid: wrap just past the near range.
            b.nb = std::min(90, 2 * static_cast<int>(std::ceil((p.nearRange + 1.5f) / RainCover::CELL)));
            b.slabAbove = p.slabAbove;
            b.slabBelow = p.slabBelow;
            b.layers = 8;      // enough slots for a dense downpour (density fraction 1 = 32 drops per m^2 column)
            b.salt = 0;
            b.densityScale = 1.0f;
        }
        else
        {
            b.nb = 8;
            b.slabAbove = 2.0f;
            b.slabBelow = 2.0f;
            b.salt = 0xB0CE;
            b.densityScale = p.bokehDensity;
        }
        return b;
    }

    // Mid ring (RAIN_DESIGN.md 8.2 "Mid"): a slot's splash is drawn for this long, so `slots` slots of this
    // life per `period` give the ring its rate. 0.4 s is the longest hard-ground splash life (splat 0.2 + 0.2).
    constexpr float kMidLife = 0.4f;
    constexpr uint32_t kMidSalt = 0x4D4944;   // "MID": keeps the mid slots out of the drop bands' hashes
    constexpr float kMidOuterMax = 25.0f;      // m, the mid band's outer edge before the cover window limits it

    // Where a drop of this column ends. One flat landY per 0.5 m cell sits up to half a cell above or below a
    // sloped surface, so a hit that is neither steep nor a ceiling ends the drop on the sample's plane at the
    // drop's own xz - the height the splashes are placed on (RAIN_DESIGN.md 8.2 "Exact hits only"). The xz is
    // taken at the flat height: the column's slant over the correction is a fraction of the cell.
    float EndHeight(const RainCoverSample& smp, const glm::vec2& slope, const glm::vec2& h, float yBot)
    {
        if (!(smp.flags & RC_HIT))
            return yBot;
        const float flat = std::max(smp.landY, yBot);
        if (smp.flags & (RC_STEEP | RC_CEILING))
            return flat;
        const glm::vec3& n = smp.normal;
        const glm::vec2 xz(h.x - slope.x * flat, h.y - slope.y * flat);
        return std::max(smp.point.y - (n.x * (xz.x - smp.point.x) + n.z * (xz.y - smp.point.z)) / n.y, yBot);
    }

    // Splash radius in m: the spread a splash of this drop diameter needs around its landing point.
    inline float SplashRadius(float diameterMM, const RainProfile& p)
    {
        return 0.35f * p.splashSize * (0.10f + 0.04f * diameterMM);
    }

    // The near band's expected landings per second per cell: its slot count times the acceptance probability at
    // the median diameter, over one slot cycle. The mid ring is scaled from this.
    float NearLandingRate(const RainWeather& weather, const RainProfile& p)
    {
        const BandSettings bs = BandSettingsOf(0, p);
        const float D0 = weather.MedianDiameter();
        const float cycle = (bs.slabAbove + bs.slabBelow) / RainWeather::FallSpeed(D0) + 0.25f;   // 0.25 s rest
        const float Ls = RainWeather::LambdaStorm();
        const float ratio = weather.Lambda() / Ls;
        const float accept = std::exp(-(weather.Lambda() - Ls) * (D0 - 0.5f)) * ratio * ratio * ratio;
        const float thr = std::min(1.0f, weather.DensityFraction() * accept);
        return static_cast<float>(bs.layers) * thr / cycle;
    }

    // The ring's parameters, resolved once per frame and read by every ring cell.
    struct MidRing
    {
        // `slots` firings of kMidLife seconds per `period` give the ring its rate, and the period never drops
        // below one splash life, so a slot's records are drawn out before its next cycle starts.
        MidRing(const RainProfile& prof, const RainCover& cov, const RainWeather& wea, const glm::vec3& camPos,
                float outerEdge, float splashRate, double time)
            : profile(prof), cover(cov), weather(wea), cam(camPos), outer(outerEdge), t(time)
        {
            slots = std::max(1, static_cast<int>(std::ceil(splashRate * kMidLife)));
            period = slots / splashRate;
        }

        const RainProfile& profile;
        const RainCover& cover;
        const RainWeather& weather;
        glm::vec3 cam = glm::vec3(0.0f);
        float outer = 0.0f;        // m, the ring's outer edge
        int slots = 0;             // slots per cell
        float period = 0.0f;       // s, one slot's cycle
        double t = 0.0;            // rain time
    };

    // One ring cell: every slot that fires this frame becomes a RainLanding, placed exactly like a near splash.
    void MidCellLandings(const MidRing& ring, int32_t ix, int32_t iz, std::vector<RainLanding>& out)
    {
        const RainCover& cover = ring.cover;
        const RainProfile& p = ring.profile;
        const RainCoverSample* smp = cover.Find(ix, iz);
        if (smp == nullptr || !RainCover::IsSplashCapable(*smp))
            return;

        // Ring test on the horizontal distance of the cell's landing point from the camera.
        const float d = glm::length(glm::vec2(smp->point.x - ring.cam.x, smp->point.z - ring.cam.z));
        if (d < p.nearRange || d > ring.outer)
            return;

        // An edge cell places its splashes on a hashed sub-sample, the one its near drops would end on.
        const RainEdgeSamples* edge = cover.EdgeSamples(ix, iz);
        // Salt 41 is unused by the drop bands: a stable per-cell pick of the sub-sample the splashes land on.
        const int quadrant = edge != nullptr
            ? static_cast<int>(RainHash::Hash(RainHash::Cell(ix, iz), 41) % RainEdgeSamples::COUNT) : -1;
        const RainCoverSample* at = edge != nullptr ? &edge->sub[quadrant] : smp;
        if (!RainCover::IsSplashCapable(*at))
            return;

        const float fr = quadrant >= 0 ? cover.SubFreeRadius(ix, iz, quadrant) : cover.FreeRadius(ix, iz);

        for (int slot = 0; slot < ring.slots; ++slot)
        {
            const uint32_t cell = RainHash::Cell(ix, iz);
            const uint32_t seed = RainHash::Hash(RainHash::Hash(cell, static_cast<uint32_t>(slot)), kMidSalt);
            const double cyc = ring.t / ring.period + RainHash::U01(RainHash::Hash(seed, 3));
            const double n = std::floor(cyc);
            const float tau = static_cast<float>(cyc - n) * ring.period;
            if (tau >= kMidLife)
                continue;   // the slot's splash is over until its next cycle

            const uint32_t cs = RainHash::Hash(seed, static_cast<uint32_t>(n));

            // The density sheet modulates the ring's splash rate (RAIN_DESIGN.md 5.3): each firing slot is
            // accepted with probability S at the cell. Salt 33 is unused by the drop bands.
            const float sheet = ring.weather.Sheet(glm::vec2((static_cast<float>(ix) + 0.5f) * RainCover::CELL,
                                                             (static_cast<float>(iz) + 0.5f) * RainCover::CELL));
            if (RainHash::U01(RainHash::Hash(cs, 33)) >= sheet)
                continue;

            // Drop diameter from the same gamma(3) size law the drops use.
            const float E = -std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(cs, 2)))
                          - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(cs, 14)))
                          - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(cs, 15)));
            const float D = std::clamp(0.5f + E / RainWeather::LambdaStorm(), 0.5f, 4.5f);   // mm
            const float rs = SplashRadius(D, p);
            if (fr < rs)
                continue;

            const float th = static_cast<float>(glm::two_pi<double>() * RainHash::U01(RainHash::Hash(cs, 31)));
            glm::vec2 o = glm::vec2(std::cos(th), std::sin(th)) * (RainHash::U01(RainHash::Hash(cs, 32)) * (fr - rs));
            if (quadrant >= 0)
                o = cover.ClampEdgeOffset(ix, iz, quadrant, o);

            RainLanding land;
            land.point.x = at->point.x + o.x;
            land.point.z = at->point.z + o.y;
            const glm::vec3& nrm = at->normal;
            land.point.y = at->point.y
                         - (nrm.x * (land.point.x - at->point.x) + nrm.z * (land.point.z - at->point.z)) / nrm.y;

            // Cross-fade at both ring edges; the inner one is the complement of the near splash fade.
            const float dH = glm::length(glm::vec2(land.point.x - ring.cam.x, land.point.z - ring.cam.z));
            const float r1 = p.nearRange + (RainHash::U01(RainHash::Hash(cs, 8)) * 2.0f - 1.0f);
            const float fade = glm::smoothstep(r1 - 4.0f, r1, dH)
                             * (1.0f - glm::smoothstep(ring.outer - 3.0f, ring.outer, dH));
            if (fade <= 0.01f)
                continue;

            land.normal = nrm;
            land.age = tau;
            land.diameter = D;
            land.seed = cs;
            land.surface = at->surface;
            land.fade = fade;
            land.mid = true;
            out.push_back(land);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// CameraHeightHistory
// ---------------------------------------------------------------------------------------------------------------

void CameraHeightHistory::Reset(double t, float y)
{
    head = 0;
    count = 0;
    lastPush = t - 1.0;   // let the next Push store even if t jumped
    Push(t, y);
}

void CameraHeightHistory::Push(double t, float y)
{
    if (count > 0 && t - lastPush < 0.05)
        return;
    const int write = (head + count) % CAP;
    times[write] = t;
    ys[write] = y;
    if (count < CAP)
        ++count;
    else
        head = (head + 1) % CAP;   // overwrite the oldest
    lastPush = t;
}

float CameraHeightHistory::At(double t) const
{
    if (count == 0)
        return 0.0f;
    if (t <= times[head])
        return ys[head];
    const int lastIdx = (head + count - 1) % CAP;
    if (t >= times[lastIdx])
        return ys[lastIdx];
    // Binary search over the logical (time-sorted) order.
    int lo = 0, hi = count - 1;
    while (hi - lo > 1)
    {
        const int mid = (lo + hi) / 2;
        if (times[idx(mid)] <= t)
            lo = mid;
        else
            hi = mid;
    }
    const double t0 = times[idx(lo)], t1 = times[idx(hi)];
    const float f = static_cast<float>((t - t0) / (t1 - t0));
    return ys[idx(lo)] * (1.0f - f) + ys[idx(hi)] * f;
}

// ---------------------------------------------------------------------------------------------------------------
// RainDropEmitter
// ---------------------------------------------------------------------------------------------------------------

RainDropEmitter::RainDropEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_unlit";
    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainDropEmitter::SetLook(const std::string& look)
{
    texture = "GameData/textures/particles/rain/" + look + "/rain_streaks.png";
}

bool RainDropEmitter::TextureReady() const
{
    // AssetRegistry's cross-thread readiness signal (AssetLoadState.h): Visual means the bgfx upload landed.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
}

void RainDropEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();
    landings.clear();
    freeRadius.clear();
    floatEnds.clear();
    steepGaps.clear();
    owner->stats.dropFloatChecked = 0;
    owner->stats.dropFloatBad = 0;
    owner->stats.dropFloatCeiling = 0;
    owner->stats.dropFloatSlab = 0;
    owner->stats.dropFloatSteep = 0;
    owner->stats.dropFloatSteepGapMean = 0.0f;
    owner->stats.dropFloatSteepGapP90 = 0.0f;
    owner->stats.dropFloatSteepGapMax = 0.0f;

    // Teleport detection: the history is only valid while the camera stays put.
    if (!hasLastCamPos || glm::length(Camera::position - lastCamPos) > 4.0f)
        history.Reset(owner->Weather().Time(), Camera::position.y);
    lastCamPos = Camera::position;
    hasLastCamPos = true;
    if (!owner->debug.freeze)
        history.Push(owner->Weather().Time(), Camera::position.y);

    if (owner->debug.nearBand)
        SimulateBand(0);
    if (owner->debug.bokehBand)
        SimulateBand(1);
    SimulateMidRing();

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }

    owner->stats.updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // The floating probes are a test, not part of the rain's cost: they run after the timing above, and only on
    // the frame the look test asks for (RainDebugFlags::floatProbe).
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        ProbeFloatingEnds();
}

void RainDropEmitter::SimulateBand(uint8_t band)
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();

    const BandSettings bs = BandSettingsOf(band, p);
    const float dens = weather.DensityFraction() * bs.densityScale;
    if (!weather.IsOn() || dens <= 0.0f)
    {
        if (band == 0)
            owner->stats.nearDrops = 0;
        else
            owner->stats.bokehDrops = 0;
        return;   // publish nothing for this band
    }

    const glm::vec2 s = cover.Slope();
    const glm::vec3 cam = Camera::position;
    const glm::vec2 camH = cover.ToRainSpace(cam);
    const int32_t ccx = static_cast<int32_t>(std::floor(camH.x / RainCover::CELL));
    const int32_t ccz = static_cast<int32_t>(std::floor(camH.y / RainCover::CELL));

    const double t = weather.Time();
    const float Ls = RainWeather::LambdaStorm();
    const float L = weather.Lambda();
    const double TAU = glm::two_pi<double>();

    RainLightParams lightParams;
    lightParams.kAmbient = p.kAmbient;
    lightParams.kBack = p.kBack;
    lightParams.kForward = p.kForward;
    lightParams.glintCap = p.glintCap;
    lightParams.flipDirection = owner->debug.flipLight;

    // The accept curve is monotonic in D, so the largest accept any slot can reach is at one end of [0.5, 4.5].
    const float ratio = L / Ls;   // storm distribution -> R's (ratio of the two gamma(3) densities)
    const float acceptLo = ratio * ratio * ratio;                                // D = 0.5 mm
    const float acceptHi = std::exp(-(L - Ls) * (4.5f - 0.5f)) * ratio * ratio * ratio;   // D = 4.5 mm
    // The density sheet multiplies the threshold per cell (RAIN_DESIGN.md 5.3); rankMax stays the early-out
    // bound over the sheet's whole range.
    const float rankMax = std::min(1.0f, dens * RainWeather::kSheetMax * std::max(acceptLo, acceptHi));

    const int halfNb = bs.nb / 2;
    const size_t countBefore = building.size();   // both bands share `building`

    for (int a = 0; a < bs.nb; ++a)
        for (int b = 0; b < bs.nb; ++b)
            for (int k = 0; k < bs.layers; ++k)
            {
                // Absolute cell this wrap slot holds; stable while the camera stays in the window.
                const int32_t ix = ccx - halfNb + PosMod(a - (ccx - halfNb), bs.nb);
                const int32_t iz = ccz - halfNb + PosMod(b - (ccz - halfNb), bs.nb);

                const uint32_t seed = RainHash::Hash(RainHash::Hash(RainHash::Cell(ix, iz), static_cast<uint32_t>(k)), bs.salt);
                const float rank = RainHash::U01(RainHash::Hash(seed, 1));
                if (rank >= rankMax)
                    continue;   // no drop size this slot could be accepted for

                const float sheet = weather.Sheet(glm::vec2((static_cast<float>(ix) + 0.5f) * RainCover::CELL,
                                                            (static_cast<float>(iz) + 0.5f) * RainCover::CELL));
                const float densCell = dens * sheet;

                // Drop diameter, fixed per slot so nothing jumps when R ramps. What we see of rain is weighted by drop
                // cross-section (D^2 x MP number density), so the sample is gamma(3) around the storm lambda.
                const float E = -std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(seed, 2)))
                              - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(seed, 14)))
                              - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(seed, 15)));
                const float D = std::clamp(0.5f + E / Ls, 0.5f, 4.5f);   // mm
                const float accept = std::exp(-(L - Ls) * (D - 0.5f)) * ratio * ratio * ratio;
                const float thr = std::min(1.0f, densCell * accept);
                if (rank >= thr)
                    continue;
                const float slotFade = std::clamp((thr - rank) / 0.03f, 0.0f, 1.0f);

                const float v = RainWeather::FallSpeed(D);
                const float Hs = bs.slabAbove + bs.slabBelow;
                const float P = Hs / v + 0.25f;   // cycle period: the fall through the slab plus a 0.25 s rest

                const float phi = RainHash::U01(RainHash::Hash(seed, 3));
                const double cyc = t / P + phi;
                const double n = std::floor(cyc);
                const float tau = static_cast<float>(cyc - n) * P;
                const double tStart = t - tau;

                const uint32_t cs = RainHash::Hash(seed, static_cast<uint32_t>(n));
                const glm::vec2 h = (glm::vec2(static_cast<float>(ix), static_cast<float>(iz))
                                     + glm::vec2(0.05f + 0.9f * RainHash::U01(RainHash::Hash(cs, 4)),
                                                 0.05f + 0.9f * RainHash::U01(RainHash::Hash(cs, 5)))) * RainCover::CELL;

                const RainCoverSample* smp = cover.Find(static_cast<int32_t>(std::floor(h.x / RainCover::CELL)),
                                                        static_cast<int32_t>(std::floor(h.y / RainCover::CELL)));
                if (smp == nullptr)
                    continue;   // unknown cover: no rain

                // An edge cell ends a near drop at the sub-sample of the drop's own quadrant: one sample per
                // 0.5 m cell would end drops over the lower side at the upper height (RAIN_DESIGN.md 8.2).
                const RainCoverSample* endSample = smp;
                int quadrant = -1;
                if (band == 0)
                {
                    if (const RainEdgeSamples* edge = cover.EdgeSamples(smp->ix, smp->iz))
                    {
                        quadrant = RainCover::EdgeQuadrant(smp->ix, smp->iz, h);
                        endSample = &edge->sub[quadrant];
                    }
                }

                const float baseY = history.At(tStart);
                const float y0 = baseY + bs.slabAbove;
                const float yBot = baseY - bs.slabBelow;
                const float yEnd = EndHeight(*endSample, s, h, yBot);
                const float y = y0 - v * tau;
                if (y0 <= yEnd)
                    continue;   // covered above the slab
                if (y <= yEnd)
                {
                    const float age = tau - (y0 - yEnd) / v;
                    if (band == 0 && owner->debug.floatCheck && owner->debug.floatProbe
                        && age >= 0.0f && age < kDropFloatWindow)
                        floatEnds.push_back(FloatEnd{ *endSample,
                                                      glm::vec3(h.x - s.x * yEnd, yEnd, h.y - s.y * yEnd),
                                                      yBot });

                    // Landed this cycle: record a near splash while it is within its (longest) life.
                    if (band == 0 && p.splashes && (endSample->flags & RC_HIT) && RainCover::IsSplashCapable(*endSample))
                    {
                        if (age >= 0.0f && age < 1.0f)
                        {
                            const float fr = quadrant >= 0 ? cover.SubFreeRadius(smp->ix, smp->iz, quadrant)
                                                           : FreeRadiusOf(cover, smp->ix, smp->iz);
                            const float rs = SplashRadius(D, p);
                            if (fr >= rs)
                            {
                                const glm::vec2 spH = cover.ToRainSpace(endSample->point);
                                glm::vec2 o = h - spH;
                                const float ol = glm::length(o);
                                if (ol > fr - rs)
                                    o *= (fr - rs) / ol;
                                if (quadrant >= 0)
                                    o = cover.ClampEdgeOffset(smp->ix, smp->iz, quadrant, o);

                                RainLanding land;
                                land.point.x = endSample->point.x + o.x;
                                land.point.z = endSample->point.z + o.y;
                                const glm::vec3& n = endSample->normal;
                                land.point.y = endSample->point.y
                                             - (n.x * (land.point.x - endSample->point.x) + n.z * (land.point.z - endSample->point.z)) / n.y;

                                // Same distance fade as the drop's dH smoothstep.
                                const float dH = glm::length(glm::vec2(land.point.x - cam.x, land.point.z - cam.z));
                                const float r1 = p.nearRange + (RainHash::U01(RainHash::Hash(seed, 8)) * 2.0f - 1.0f);
                                const float fade = 1.0f - glm::smoothstep(r1 - 4.0f, r1, dH);
                                if (fade > 0.01f)
                                {
                                    land.normal = n;
                                    land.age = age;
                                    land.diameter = D;
                                    land.seed = cs;
                                    land.surface = endSample->surface;
                                    landings.push_back(land);
                                }
                            }
                        }
                    }
                    continue;
                }

                const glm::vec2 Wc = weather.WindAt(tStart);
                const float th = static_cast<float>(TAU) * RainHash::U01(RainHash::Hash(seed, 7));
                const glm::vec2 tv = glm::vec2(std::cos(th), std::sin(th)) * std::tan(glm::radians(2.5f))
                                     * RainHash::U01(RainHash::Hash(seed, 6));
                const glm::vec2 si = Wc / v + tv;   // this drop's slope (wind + turbulence)

                const glm::vec3 end(h.x - s.x * yEnd, yEnd, h.y - s.y * yEnd);   // landing point on the traced column
                const glm::vec3 head(end.x - si.x * (y - yEnd), y, end.z - si.y * (y - yEnd));
                const glm::vec3 axis = glm::normalize(glm::vec3(si.x * v, -v, si.y * v));

                RainDrop drop;
                drop.head = head;
                drop.axis = axis;
                drop.band = band;

                if (band == 0)
                {
                    const float dH = glm::length(glm::vec2(head.x - cam.x, head.z - cam.z));
                    const float r1 = p.nearRange + (RainHash::U01(RainHash::Hash(seed, 8)) * 2.0f - 1.0f);
                    const float r0 = r1 - 4.0f;
                    // Band D is 0.6-14 m (RAIN_DESIGN.md section 4); closer drops are the bokeh
                    // band's job - crisp lines that close look wrong.
                    const float fade = (1.0f - glm::smoothstep(r0, r1, dH))
                                       * glm::smoothstep(0.6f, 1.2f, glm::length(head - cam))
                                       * glm::smoothstep(0.0f, 1.0f, y0 - y);
                    drop.length = std::clamp(v * p.exposure, p.lenMin, p.lenMax);
                    drop.coreWidth = D * 0.001f * p.dropWidth;
                    drop.tile = static_cast<uint8_t>(RainHash::Hash(seed, 9) % 5);
                    drop.alpha = p.dropAlpha * p.visibility * slotFade * fade;
                }
                else
                {
                    // Under cover = no bokeh drop.
                    if ((smp->flags & RC_HIT) && !(smp->landY < y))
                        continue;
                    const float d3 = glm::length(head - cam);
                    const float fade = glm::smoothstep(0.25f, 0.45f, d3) * (1.0f - glm::smoothstep(1.1f, 1.5f, d3));
                    drop.length = std::clamp(v * p.exposure * 1.6f, 0.4f, 1.2f);
                    drop.coreWidth = 0.02f + 0.02f * RainHash::U01(RainHash::Hash(seed, 10));
                    drop.tile = static_cast<uint8_t>(5 + RainHash::Hash(seed, 9) % 2);
                    drop.alpha = p.bokehAlpha * (0.4f + 0.6f * RainHash::U01(RainHash::Hash(seed, 13)))
                                 * p.visibility * slotFade * fade;
                }

                if (drop.alpha < 0.002f)
                    continue;

                const glm::vec3 shadePos = drop.head - drop.axis * (drop.length * 0.5f);
                // Direct lookup: every drop sits in its own cell, so the shared cache only adds cost here.
                drop.radiance = RainLighting::Shade(RainLighting::SampleDirect(shadePos), shadePos, cam, p.gDrop, lightParams);
                building.push_back(drop);
            }

    const int added = static_cast<int>(building.size() - countBefore);
    if (band == 0)
        owner->stats.nearDrops = added;
    else
        owner->stats.bokehDrops = added;

    if (band == 0)
    {
        // Luminance and alpha stats over the band-0 drops added this call.
        float lumSum = 0.0f, lumMax = 0.0f, alphaSum = 0.0f;
        for (size_t i = countBefore; i < building.size(); ++i)
        {
            const glm::vec3& c = building[i].radiance;
            const float lum = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
            lumSum += lum;
            lumMax = std::max(lumMax, lum);
            alphaSum += building[i].alpha;
        }
        owner->stats.radLumMean = added > 0 ? lumSum / static_cast<float>(added) : 0.0f;
        owner->stats.radLumMax = lumMax;
        owner->stats.alphaMean = added > 0 ? alphaSum / static_cast<float>(added) : 0.0f;
    }
}

void RainDropEmitter::SimulateMidRing()
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();
    if (!p.splashes || !weather.IsOn() || p.midSplashes <= 0.0f)
        return;

    // RAIN_DESIGN.md 8.2 puts the mid band at 14-25 m; the cover torus is the hard outer limit, past it there
    // is no sample to land a splash on.
    const float outer = std::min(kMidOuterMax, RainCover::N * RainCover::CELL * 0.5f - 1.0f);
    const float rate = NearLandingRate(weather, p) * p.midSplashes;
    if (outer <= p.nearRange || rate <= 0.0f)
        return;

    const MidRing ring(p, cover, weather, Camera::position, outer, rate, weather.Time());

    const glm::vec2 camH = cover.ToRainSpace(ring.cam);
    const int32_t ccx = static_cast<int32_t>(std::floor(camH.x / RainCover::CELL));
    const int32_t ccz = static_cast<int32_t>(std::floor(camH.y / RainCover::CELL));
    const int rad = static_cast<int>(std::ceil(outer / RainCover::CELL)) + 1;
    for (int dx = -rad; dx <= rad; ++dx)
        for (int dz = -rad; dz <= rad; ++dz)
            MidCellLandings(ring, ccx + dx, ccz + dz, landings);
}

void RainDropEmitter::CheckFloatingEnd(const RainCoverSample& smp, const glm::vec3& end, float yBot)
{
    // Three kinds of end are not floating drops and are never traced: the cover stopped the rain above the cell
    // (a ceiling sample), the column has no surface at all and the drop ends at the bottom of the slab, or the
    // sample is steep - a wall the probe would run parallel to and could only ever miss (RAIN_DESIGN.md 8.2
    // "Steeper hits end the drop silently"). A steep end is measured by its distance from the wall plane. A steep
    // sample below the slab bottom never reaches a wall - the drop ends at the slab bottom - so it counts as a slab.
    if (!(smp.flags & RC_HIT))
    {
        ++owner->stats.dropFloatSlab;
        return;
    }
    if (smp.flags & RC_CEILING)
    {
        ++owner->stats.dropFloatCeiling;
        return;
    }
    if (smp.flags & RC_STEEP)
    {
        if (smp.landY < yBot)
        {
            ++owner->stats.dropFloatSlab;
            return;
        }
        ++owner->stats.dropFloatSteep;
        steepGaps.push_back(std::abs(glm::dot(end - smp.point, smp.normal)));
        return;
    }

    const uint32_t mask = static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid);
    const glm::vec3 start = end + glm::vec3(0.0f, kDropFloatBias, 0.0f);
    const Physics::HitResult hit = Physics::LineTrace(start, end - glm::vec3(0.0f, kDropFloatProbe, 0.0f),
                                                      static_cast<BodyType>(mask));
    ++owner->stats.dropFloatChecked;
    if (!hit.hasHit || end.y - hit.position.y > kDropFloatTolerance)
        ++owner->stats.dropFloatBad;
}

void RainDropEmitter::ProbeFloatingEnds()
{
    for (const FloatEnd& f : floatEnds)
        CheckFloatingEnd(f.sample, f.end, f.yBot);

    // The steep ends are not traced, so their distance from the wall plane is all the report has of them.
    const size_t n = steepGaps.size();
    if (n == 0)
        return;
    std::sort(steepGaps.begin(), steepGaps.end());
    float sum = 0.0f;
    for (const float g : steepGaps)
        sum += g;
    owner->stats.dropFloatSteepGapMean = sum / static_cast<float>(n);
    owner->stats.dropFloatSteepGapP90 = steepGaps[static_cast<size_t>(0.9f * static_cast<float>(n - 1))];
    owner->stats.dropFloatSteepGapMax = steepGaps.back();
}

float RainDropEmitter::FreeRadiusOf(const RainCover& cover, int32_t ix, int32_t iz)
{
    const uint64_t key = RainCover::CellKey(ix, iz);
    auto it = freeRadius.find(key);
    if (it != freeRadius.end())
        return it->second;
    return freeRadius.emplace(key, cover.FreeRadius(ix, iz)).first->second;
}

void RainDropEmitter::PreFinalize()
{
    const auto t0 = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(scratch);   // hand this frame's drops over without copying them
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec3 rot = Camera::finalizedRotation;
    const glm::vec3 fwd = MathHelper::GetForwardVector(rot);
    const glm::vec3 right = MathHelper::GetRightVector(rot);
    const glm::vec3 up = MathHelper::GetUpVector(rot);
    const float pxK = 2.0f * std::tan(glm::radians(Camera::FOV) * 0.5f) / std::max(1, Camera::ScreenHeight);

    instances.clear();
    instances.reserve(scratch.size());

    float widthPxSum = 0.0f, lengthPxSum = 0.0f;
    int band0Visible = 0;

    for (const RainDrop& d : scratch)
    {
        const glm::vec3 centre = d.head - d.axis * (d.length * 0.5f);
        const glm::vec3 toC = centre - cam;
        const float dist = glm::length(toC);
        if (dist < 0.05f)
            continue;
        const glm::vec3 vdir = toC / dist;

        float core = d.coreWidth;
        float a = d.alpha;
        if (d.band == 0)
        {
            // Physical width is sub-pixel: widen to >= 1.2 px and divide the alpha (constant energy).
            const float px = dist * pxK;
            const float c2 = std::max(core, 1.2f * px);
            a *= core / c2;
            core = c2;
        }
        const float frac = d.band == 0 ? 0.22f : 0.6f;   // core fraction of the tile
        const float quadW = core / frac;

        if (!Camera::frustum.IsSphereVisible(centre, d.length * 0.5f + quadW))
            continue;

        if (d.band == 0)
        {
            // Screen-space size of this drop, in pixels.
            const float denom = std::max(dist * pxK, 1e-6f);
            widthPxSum += quadW / denom;
            lengthPxSum += d.length / denom;
            ++band0Visible;
        }

        const glm::vec3 rgb = RainLighting::ApplyFog(d.radiance, dist);

        InstanceData inst;
        if (std::abs(glm::dot(d.axis, vdir)) > 0.96f)
        {
            // Head-on: a small round dot.
            const glm::mat4 m = MathHelper::CreateBillboardMatrix(d.head, cam, fwd, right, up,
                                       glm::vec3(std::max(core * 2.0f, 1.5f * dist * pxK)), 0.0f);
            inst.model[0] = m[0];
            inst.model[1] = m[1];
            inst.model[2] = m[2];
            inst.model[3] = m[3];
            inst.UvPositionAndScale = glm::vec4(7.0f / 8.0f, 0.0f, 1.0f / 8.0f, 1.0f / 8.0f);
            a *= 0.35f;
        }
        else
        {
            // Axial billboard: +y = tail (texture top), the quad turns around the drop axis to face the camera.
            const glm::vec3 side = glm::normalize(glm::cross(d.axis, vdir));
            const glm::vec3 nrm = glm::cross(side, d.axis);
            inst.model[0] = glm::vec4(side * quadW, 0.0f);
            inst.model[1] = glm::vec4(-d.axis * d.length, 0.0f);
            inst.model[2] = glm::vec4(nrm, 0.0f);
            inst.model[3] = glm::vec4(centre, 1.0f);
            inst.UvPositionAndScale = glm::vec4(static_cast<float>(d.tile) / 8.0f, 0.0f, 1.0f / 8.0f, 1.0f);
        }
        // Additive comparison aid (-rain_additive): premultiply so the added energy matches the alpha blend.
        inst.Color = owner->debug.additive ? glm::vec4(rgb * a, a) : glm::vec4(rgb, a);
        instances.push_back(inst);
    }

    owner->stats.widthPxMean = band0Visible > 0 ? widthPxSum / static_cast<float>(band0Visible) : 0.0f;
    owner->stats.lengthPxMean = band0Visible > 0 ? lengthPxSum / static_cast<float>(band0Visible) : 0.0f;
    owner->stats.instances = static_cast<int>(instances.size());
    owner->stats.preFinalizeMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainDropEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    rainCommand.Instances = std::move(instances);
    // Until the async upload lands the shader binds its black fallback (Shader.cpp: SetTexture): draw nothing.
    if (tex == nullptr || tex->loadState.currentTier.load(std::memory_order_acquire) != AssetLoadTier::Visual)
    {
        rainCommand.Instances.clear();
        tex = nullptr;
    }
    rainCommand.ResolvedTexture = tex;
    rainCommand.IsDecal = false;
    rainCommand.PixelShader = PixelShader;
    rainCommand.BlendMode = owner->debug.additive ? BgfxStateManager::Blend::Additive : BlendMode;

    SyncCommandFlags(rainCommand);
}
