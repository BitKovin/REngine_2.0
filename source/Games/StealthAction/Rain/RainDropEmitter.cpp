#include "RainDropEmitter.h"
#include "RainSystem.h"
#include "RainSplashEmitter.h"
#include "RainLighting.h"
#include "RainSprite.h"
#include "RainDensity.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <AssetRegistry.h>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>
#include <limits>
#include <optional>
#include <thread>

namespace
{
    inline int32_t PosMod(int32_t a, int32_t m) { return ((a % m) + m) % m; }

    // std::floor on a double is a call without SSE4.1, and the train loops take millions a second.
    inline int64_t FloorToInt(double x)
    {
        const int64_t i = static_cast<int64_t>(x);
        return i - (static_cast<double>(i) > x ? 1 : 0);
    }

    // How long the splashes of a surface are drawn (RainSplashEmitter's longest life for it), s.
    inline float SplashLife(uint8_t surface)
    {
        return surface == RS_WATER ? 1.0f : RainCover::IsSoft(surface) ? RainSplashEmitter::kPuffLife : 0.4f;
    }

    // One band's settings (RAIN_DESIGN.md 6.1).
    struct BandSettings
    {
        int nb = 8;            // wrap size, even
        int layers = 2;        // K
        float slabAbove = 2.0f;
        float slabBelow = 2.0f;
        uint32_t salt = 0;
        float densityScale = 1.0f;
        glm::vec2 reach = glm::vec2(0.0f);   // m, the slots thin out by rank over these distances; 0 = the band has no end of its own
    };

    // Look-test floating check: the probe runs straight down from a drop's end point. It starts a little above
    // the end because the level's collision is one-sided: a ray that starts exactly on a surface misses it.
    constexpr float kDropFloatBias = 0.05f;
    constexpr float kDropFloatProbe = 2.0f;
    constexpr float kDropFloatTolerance = 0.15f;
    // A drop is measured while its landing age stays inside this window of rain time, so every landing is counted
    // once per window instead of on every frame it lies below its landing height.
    constexpr float kDropFloatWindow = 1.0f;

    // Drops are drawn from camera y - max(slabBelow, slope * d) to camera y + max(slabAbove, slope * d), d the
    // horizontal distance, so no hard top or bottom edge of the rain shows however far it reaches.
    constexpr float kWindowSlope = 0.7f;
    constexpr float kWindowFade = 0.2f;          // share of the window over which drops fade out at each end
    // A drop's own lean off the cover's slant moves it sideways over at most this much height above its landing:
    // it stays near the column whose cover was traced, however high the window reaches.
    constexpr float kLeanHeight = 14.0f;         // m
    constexpr float kCellReach = 0.7f;           // m, a drop ends within this of its cell's sample, sideways
    constexpr float kNoLanding = -1.0e9f;        // landing height of a column that hits nothing
    constexpr int kSheetShift = 2;               // the density sheet is read once per 4 x 4 columns
    constexpr int kSheetBlock = 1 << kSheetShift;
    constexpr double kWindStep = 0.1;            // s between the gust wind table's samples
    // Far thinning: beyond kThinStart only a (start / d)^2 share of the slots draws, and its drops are that much
    // wider, so the optical depth stays and a frame pays for fewer drops. Such drops are far below the minimum
    // on-screen width, so ShapeQuad turns the extra width into alpha, well under a near drop's.
    constexpr float kThinStart = 12.0f;          // m
    constexpr float kThinSoft = 0.1f;            // share of the thinning ranks over which a slot fades, never pops
    // Part H far-drop shaping: past this distance the world width (and a little length) grows with
    // sqrt(distance / start), and the minimum on-screen width rises above the old 1.2 px.
    constexpr float kFarStartDist = 20.0f;
    constexpr float kFarMinPx = 1.5f;
    constexpr float kCloseMinPx = 2.6f;          // up to 5 m, so close drops are no hairlines; kFarMinPx from 20 m
    constexpr float kCoreFraction = 0.22f;       // the streak core's share of its tile's width
    constexpr float kTileShown = 0.64f;          // ... and the middle of the tile that is drawn: beside it there is nothing
    constexpr float kBokehCoreFraction = 0.6f;
    constexpr float kBokehLenMax = 1.2f;         // m
    constexpr float kSlotRest = 0.25f;           // s of fall added to the slab height between two drops of a train

    // The rain is simulated in square blocks of columns, each every so often; in between its drops only fall on. So the
    // rain costs the same per second at any frame rate. Close blocks take their turn more often: their splashes are
    // large enough to see every picture, and the camera passes their drops.
    constexpr int kBlockShift = 3;               // 8 x 8 columns: 4 m
    constexpr int kBlockCells = 1 << kBlockShift;
    constexpr int kQuarterCells = kBlockCells / 2;
    constexpr float kBlockSize = kBlockCells * RainCover::CELL;   // m
    constexpr float kBlockPeriodNear = 0.012f, kBlockPeriodFar = 0.045f;   // s between two turns
    constexpr float kBokehPeriod = 0.008f;       // s, the blurred drops right in front of the camera
    constexpr float kBlockBudget = 1.5f;         // ms a frame for blocks that just came into view
    constexpr float kUrgent = 1.0e5f;            // the urgency of those
    constexpr float kViewMargin = 0.12f;         // rad by which blocks are built wider than the view ...
    constexpr float kViewTurn = 0.09f;           // ... and how far the camera turns before the ones at its edge are due
    constexpr float kWalkMargin = 0.4f;          // m the camera moves between two turns of a block, at a run

    float BlockPeriod(float distance)
    {
        return glm::mix(kBlockPeriodNear, kBlockPeriodFar, glm::smoothstep(4.0f, 20.0f, distance));
    }

    // More drops around the camera: few of the near band's stand in the short stretch of air in front of a wall.
    constexpr float kCloseFull = 5.0f;           // m, they thin out from here
    constexpr float kCloseEnd = 11.0f;           // m, to none here
    constexpr int kCloseLayers = 16;

    // band = one of RainDropEmitter's slot tables.
    BandSettings BandSettingsOf(int band, const RainProfile& p)
    {
        BandSettings b;
        if (band == 2)
        {
            b.reach = glm::vec2(kCloseFull, kCloseEnd) * std::min(1.0f, p.nearRange / kCloseEnd);
            b.nb = 2 * static_cast<int>(std::ceil((kCloseEnd + 1.5f) / RainCover::CELL));
            b.slabAbove = p.slabAbove;
            b.slabBelow = p.slabBelow;
            b.layers = kCloseLayers;
            b.salt = 0xC105E;
            // closeDensity 1 = as many again as the near band has.
            b.densityScale = p.closeDensity * 8.0f / kCloseLayers;
        }
        else if (band == 0)
        {
            // The drop grid IS the cover grid: wrap just past the near range. The fine cascade grew with it
            // (Part H), so the old 90-slot cap is gone.
            b.nb = 2 * static_cast<int>(std::ceil((p.nearRange + 1.5f) / RainCover::CELL));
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

    // Turns a simulated drop into the quad drawn this frame. drop holds head, axis, length, core width and alpha.
    // Far-drop shaping (Part H): past the start distance the world width grows with sqrt(distance / start) and the
    // length a little too, so far streaks stay streaks; widening to the minimum on-screen width divides the alpha
    // by the same factor (constant energy).
    void ShapeQuad(RainDrop& drop, float dist, float pxK)
    {
        if (drop.band == 0)
        {
            const float grow = dist > kFarStartDist ? std::sqrt(dist / kFarStartDist) : 1.0f;
            drop.alpha /= grow;
            drop.coreWidth *= grow;
            drop.length *= std::sqrt(grow);
            const float minPx = glm::mix(kCloseMinPx, kFarMinPx, glm::smoothstep(5.0f, 20.0f, dist));
            const float core = std::max(drop.coreWidth, minPx * (dist * pxK));
            drop.alpha *= drop.coreWidth / core;
            drop.coreWidth = core;
        }
        const float coreFraction = drop.band == 0 ? kCoreFraction : kBokehCoreFraction;
        drop.quadWidth = drop.coreWidth / coreFraction;
    }

    // The view's side and near planes, normalised so a dot product is a distance. The far plane is left out: no
    // drop or near splash reaches it.
    struct ViewPlanes
    {
        explicit ViewPlanes(const glm::mat4& viewProjection)
        {
            const glm::mat4 rows = glm::transpose(viewProjection);
            const glm::vec4 raw[5] = { rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1],
                                       rows[3] + rows[2] };
            for (int i = 0; i < 5; ++i)
                plane[i] = raw[i] / glm::length(glm::vec3(raw[i]));
        }

        // How far the segment a-b lies outside the view (m): 0 or less = no plane has both ends behind it.
        float Outside(const glm::vec3& a, const glm::vec3& b) const
        {
            float outside = 0.0f;
            for (const glm::vec4& p : plane)
                outside = std::max(outside, -std::max(glm::dot(p, glm::vec4(a, 1.0f)), glm::dot(p, glm::vec4(b, 1.0f))));
            return outside;
        }

        // The view opened by `angle` (radians) to every side, for things built now and drawn a little later, when the
        // camera may have turned. The near plane goes: next to the camera nothing is left out.
        void Widen(float angle, const glm::vec3& cam, const glm::vec3& forward)
        {
            for (int i = 0; i < 4; ++i)
            {
                const glm::vec3 n = glm::normalize(glm::vec3(plane[i]) * std::cos(angle) + forward * std::sin(angle));
                plane[i] = glm::vec4(n, -glm::dot(n, cam));
            }
            plane[4] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0e6f);
        }

        bool Sees(const glm::vec3& centre, float radius) const
        {
            for (const glm::vec4& p : plane)
                if (glm::dot(p, glm::vec4(centre, 1.0f)) < -radius)
                    return false;
            return true;
        }

        glm::vec4 plane[5];
    };

    // A column's drops fall within this of its slanted line, lean aside (the half cell diagonal). Its splashes
    // lie within the longest streak's reach too: spread, size and the splash light cache's cell are all smaller.
    constexpr float kColumnMargin = 0.4f;
    // A landing whose surface sample is farther than this outside the view draws no splash in it, and shares no
    // splash light cache cell with one that does.
    constexpr float kLandingReach = 2.0f;   // m
    constexpr float kTurbulenceReach = 1.0f;     // m, the most a drop's own lean and a gust take it aside of its column
    constexpr float kTurbulenceDegrees = 2.5f;   // per-drop random lean around the wind (RAIN_DESIGN.md 6.1)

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

    // The ring's parameters, resolved once per frame and read by every ring cell.
    struct MidRing
    {
        // `slots` firings of kMidLife seconds per `period` give the ring its rate, and the period never drops
        // below one splash life, so a slot's records are drawn out before its next cycle starts.
        MidRing(const RainProfile& prof, const RainCover& cov, const RainWeather& wea, const glm::vec3& camPos,
                float outerEdge, float splashRate)
            : profile(prof), cover(cov), weather(wea), cam(camPos), outer(outerEdge)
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
        double cycles = 0.0;       // slot cycles since the start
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
            const double cyc = ring.cycles + RainHash::U01(RainHash::Hash(seed, 3));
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
            // Cell fade (Part D): the cell's splash fades in over 0.6 s from when the cell became known.
            land.cellFade = std::clamp((cover.CoverTime() - smp->knownAt) / RainCover::kCellFade, 0.0f, 1.0f);
            land.mid = true;
            out.push_back(land);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// RainDropEmitter
// ---------------------------------------------------------------------------------------------------------------

// The band's slot count times the acceptance probability at the median diameter, over the time between two drops
// of a train. The mid ring and the far splash patches are scaled from this.
float RainDropEmitter::NearLandingRate(const RainWeather& weather, const RainProfile& p, float sheet)
{
    const BandSettings bs = BandSettingsOf(0, p);
    const float D0 = weather.MedianDiameter();
    const float cycle = (bs.slabAbove + bs.slabBelow) / RainWeather::FallSpeed(D0) + kSlotRest;
    const float Ls = RainWeather::LambdaStorm();
    const float ratio = weather.Lambda() / Ls;
    const float accept = std::exp(-(weather.Lambda() - Ls) * (D0 - 0.5f)) * ratio * ratio * ratio;
    const float thr = std::min(1.0f, weather.DensityFraction() * sheet * accept) * weather.DensityShare();
    return static_cast<float>(bs.layers) * thr / cycle;
}

float RainDropEmitter::SingleSplashShare(const RainProfile& p, float distance)
{
    // The far thinning keeps (start / d)^2 of the columns' slots, and a slot splashes while any of its fade is left.
    const float nearness = std::min(1.0f, kThinStart / std::max(distance, 1e-3f));
    const float thinned = std::min(1.0f, nearness * nearness / (1.0f - kThinSoft));
    float share = thinned * (1.0f - glm::smoothstep(p.nearRange, p.nearRange + RainDensity::kHandoverWidth, distance));
    // The mid ring only exists when the near range ends inside it.
    if (p.nearRange < kMidOuterMax)
        share += p.midSplashes * glm::smoothstep(p.nearRange - 4.0f, p.nearRange, distance)
                 * (1.0f - glm::smoothstep(kMidOuterMax - 3.0f, kMidOuterMax, distance));
    return std::min(share, 1.0f);
}

// What every column and slot of one band reads this frame. The jobs that simulate blocks have one each.
struct RainDropEmitter::BandFrame
{
    BandFrame(const RainProfile& profile, const RainWeather& weather, const RainCover& cover, const BandSettings& settings,
              int table, bool flipLight, bool floatProbe)
        : p(profile), weather(weather), cover(cover), bs(settings), table(table), band(table == 1 ? 1 : 0),
          dens(weather.DensityFraction() * settings.densityScale), densityShare(weather.DensityShare()),
          widthGain(weather.WidthGain()),
          s(cover.Slope()), cam(Camera::position), camH(cover.ToRainSpace(cam)), coverTime(cover.CoverTime()),
          // The view the drops are drawn with: the frustum and the finalized camera only change after the game update.
          viewCam(Camera::finalizedPosition),
          forward(MathHelper::GetForwardVector(Camera::finalizedRotation)),
          right(MathHelper::GetRightVector(Camera::finalizedRotation)), up(MathHelper::GetUpVector(Camera::finalizedRotation)),
          pxK(2.0f * std::tan(glm::radians(Camera::FOV) * 0.5f) / std::max(1, Camera::ScreenHeight)),
          t(weather.Time()), L(weather.Lambda()), Ls(RainWeather::LambdaStorm()),
          // storm distribution -> R's (ratio of the two gamma(3) densities)
          ratio(L / Ls),
          // The column cull needs the view planes; the floating check counts every drop, so it runs without the cull.
          probing(band == 0 && floatProbe), cull(!floatProbe),
          view(Camera::finalizedProjection * Camera::finalizedView),
          splashes(band == 0 && profile.splashes),
          quadPerMetre(kCloseMinPx * pxK / kCoreFraction),   // the minimum on-screen width grows with distance
          // Head to the far side of the quad's bounding sphere, lengthened far streaks and wide tiles included.
          longestStreak(1.5f * std::max(profile.lenMax, kBokehLenMax) + 0.5f),
          baseWind(weather.BaseWind()),
          // The furthest the gusty wind gets from the base wind (WindAt: speed x (1 +- 0.6 g), direction +- 15 g deg).
          gustBound(glm::length(baseWind) * (0.6f * profile.gustiness
              + (1.0f + 0.6f * profile.gustiness) * 2.0f * std::sin(glm::radians(15.0f * profile.gustiness) * 0.5f)))
    {
        // The accept curve is monotonic in D, so the largest accept any slot can reach is at one end of [0.5, 4.5].
        const float acceptLo = ratio * ratio * ratio;                                // D = 0.5 mm
        const float acceptHi = std::exp(-(L - Ls) * (4.5f - 0.5f)) * ratio * ratio * ratio;   // D = 4.5 mm
        // The density sheet multiplies the threshold per cell (RAIN_DESIGN.md 5.3); rankMax stays the early-out
        // bound over the sheet's whole range.
        rankMax = std::min(1.0f, dens * RainWeather::kSheetMax * std::max(acceptLo, acceptHi)) * densityShare;
        view.Widen(kViewMargin, viewCam, forward);

        lightParams.kAmbient = profile.kAmbient;
        lightParams.kBack = profile.kBack;
        lightParams.kForward = profile.kForward;
        lightParams.glintCap = profile.glintCap;
        lightParams.flipDirection = flipLight;
    }

    const RainProfile& p;
    const RainWeather& weather;
    const RainCover& cover;
    const BandSettings bs;
    const int table;
    const uint8_t band;      // as RainDrop::band: 1 = blurred drops right in front of the camera
    const float dens;
    const float densityShare;
    const float widthGain;   // light rain is drawn wider than it is (RainWeather)
    const glm::vec2 s;
    const glm::vec3 cam;
    const glm::vec2 camH;
    const float coverTime;
    const glm::vec3 viewCam;
    const glm::vec3 forward, right, up;
    const float pxK;
    const double t;
    const float L, Ls, ratio;
    const bool probing, cull;
    ViewPlanes view;
    const bool splashes;
    const float quadPerMetre;
    const float longestStreak;
    const glm::vec2 baseWind;
    const float gustBound;
    float rankMax = 0.0f;
    RainLightParams lightParams;

    // What is being simulated.
    Quarter* quarter = nullptr;
    float halfStep = 0.0f;        // s of rain time to the middle of the time its drops are drawn as they are built now
    float sheets[(kBlockCells >> kSheetShift) * (kBlockCells >> kSheetShift)] = {};   // density sheet, < 0 = not read yet
};

// One wrap column of the window this frame.
struct RainDropEmitter::Column
{
    int32_t ix = 0, iz = 0;
    SlotColumn* state = nullptr;
    DropSlot* slots = nullptr;

    float yTop = 0.0f, yLo = 0.0f;   // the drawn height window
    float keep = 0.0f;               // share of the slots the far thinning keeps at this distance
    float thinGain = 0.0f;           // undoes the thinning on average
    float minLean = 0.0f;            // a slot can be in view only with at least this lean
    bool drawable = true;
    bool splashColumn = false;
    const RainCoverSample* smp = nullptr;

    // The column's cover values, looked up once and only when a slot needs them (densCell < 0: not yet).
    float densCell = -1.0f, cellFade = 0.0f;
    const RainEdgeSamples* edge = nullptr;
    float endLow = 0.0f, endHigh = 0.0f, life = 0.0f;   // where its drops can land, how long they splash
    bool open = false;                                  // some of them hit nothing and fall out of the window
};

// Where one drop of a column ends.
struct RainDropEmitter::DropEnd
{
    int quadrant;                    // edge cells: the sub-sample of the drop's own quadrant, else -1
    const RainCoverSample* sample;
    float y;
};

RainDropEmitter::RainDropEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_rain_drop";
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

    clock += dt;
    turns.clear();
    turnsGiven = 0;
    nextQuarter = quartersOver = 0;
    bokehShown = false;
    ringLandings.clear();
    floatEnds.clear();
    steepGaps.clear();

    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const bool probe = owner->debug.floatCheck && owner->debug.floatProbe;
    drawTime = weather.Time();
    if (weather.IsOn() && weather.DensityFraction() * weather.DensityShare() > 0.0f)
    {
        if (owner->debug.nearBand)
            PickTurns(dt, probe);
        if (owner->debug.bokehBand && p.bokehDensity > 0.0f)
            SimulateBokeh();
    }
    SimulateMidRing();
    ringSplashes.clear();
    for (const RainLanding& l : ringLandings)
        owner->Splashes()->Build(l, ringSplashes);

    owner->stats.updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // The floating probes are a test, not part of the rain's cost: they run after the timing above, and only on
    // the frame the look test asks for (RainDebugFlags::floatProbe). They need every block's drops at once.
    if (probe)
    {
        jobsStart = std::chrono::steady_clock::now();
        if (SimulateTurns())
            EndTurns();
        ProbeFloatingEnds();
    }
}

// Picks the blocks in view and those whose turn it is to be simulated anew. The turns are spread over the frames.
void RainDropEmitter::PickTurns(float dt, bool probe)
{
    const RainProfile& p = owner->FrameProfile();
    BandFrame nearFrame(p, owner->Weather(), owner->Cover(), BandSettingsOf(0, p), 0, owner->debug.flipLight, probe);
    BandFrame closeFrame(p, owner->Weather(), owner->Cover(), BandSettingsOf(2, p), 2, owner->debug.flipLight, probe);
    PrepareSlots(nearFrame);
    PrepareSlots(closeFrame);
    PrepareWind(nearFrame);

    const float half = 0.5f * nearFrame.bs.nb * RainCover::CELL;
    const int reach = static_cast<int>(half / kBlockSize) + 1;
    const int32_t cbx = static_cast<int32_t>(std::floor(nearFrame.camH.x / kBlockSize));
    const int32_t cbz = static_cast<int32_t>(std::floor(nearFrame.camH.y / kBlockSize));
    float due = 0.0f;   // turns this frame has to give for every block to keep its period
    for (int dx = -reach; dx <= reach; ++dx)
        for (int dz = -reach; dz <= reach; ++dz)
        {
            const int32_t bx = cbx + dx, bz = cbz + dz;
            const glm::vec2 mid = (glm::vec2(static_cast<float>(bx), static_cast<float>(bz)) + 0.5f) * kBlockSize;
            const glm::vec2 toMid = glm::abs(mid - nearFrame.camH);
            const float distance = glm::length(mid - nearFrame.camH);
            // The drops thin out over the hand-over zone; past it, or past the slot window, there are none.
            if (std::max(toMid.x, toMid.y) - 0.5f * kBlockSize >= half
                || distance - 0.71f * kBlockSize >= p.nearRange + 1.0f + RainDensity::kHandoverWidth)
                continue;
            if (!probe && !BlockInView(nearFrame, mid, distance))
                continue;

            Block& block = blocks[static_cast<size_t>(bx & (kBlockWrap - 1)) * kBlockWrap + static_cast<size_t>(bz & (kBlockWrap - 1))];
            const float period = BlockPeriod(distance);
            const float age = static_cast<float>(clock - block.builtAt);
            due += dt / period;
            // New in view, unused for a while, or at the edge of a view that has turned: at once, the nearest first.
            const bool fresh = block.valid && block.x == bx && block.z == bz && age <= 2.0f * kBlockPeriodFar + 2.0f * dt;
            const bool turned = block.Partial() && glm::dot(block.forward, nearFrame.forward) < std::cos(kViewTurn);
            turns.push_back(Turn{ &block, bx, bz, period, !fresh || turned || probe ? kUrgent + 1.0e3f - distance : age / period,
                                 fresh });
        }

    turnCredit = std::min(turnCredit + due, static_cast<float>(turns.size()) + 1.0f);
    std::sort(turns.begin(), turns.end(), [](const Turn& a, const Turn& b) { return a.urgency > b.urgency; });
    while (turnsGiven < turns.size() && (turns[turnsGiven].urgency >= kUrgent || turnCredit >= 1.0f))
    {
        turnCredit = std::max(0.0f, turnCredit - 1.0f);
        ++turnsGiven;
    }
}

bool RainDropEmitter::SimulateTurns()
{
    const RainProfile& p = owner->FrameProfile();
    const bool probe = owner->debug.floatCheck && owner->debug.floatProbe;
    std::optional<BandFrame> nearFrame, closeFrame;
    bool last = false;
    for (size_t i; (i = nextQuarter.fetch_add(1)) < turnsGiven * kQuarters;)
    {
        const Turn& turn = turns[i / kQuarters];
        const int index = static_cast<int>(i % kQuarters);
        // Too many blocks came into view at once: the farthest ones wait for the next frame.
        const bool late = !probe && turn.urgency >= kUrgent
            && std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - jobsStart).count() > kBlockBudget;
        turn.block->quarters[index].late = late;
        if (!late)
        {
            if (!nearFrame)
            {
                nearFrame.emplace(p, owner->Weather(), owner->Cover(), BandSettingsOf(0, p), 0, owner->debug.flipLight, probe);
                closeFrame.emplace(p, owner->Weather(), owner->Cover(), BandSettingsOf(2, p), 2, owner->debug.flipLight, probe);
            }
            SimulateQuarter(*nearFrame, *closeFrame, turn, index);
        }
        last = quartersOver.fetch_add(1) + 1 == turnsGiven * kQuarters;
    }
    return last;
}

void RainDropEmitter::EndTurns()
{
    const glm::vec3 forward = MathHelper::GetForwardVector(Camera::finalizedRotation);
    for (size_t i = 0; i < turnsGiven; ++i)
    {
        Turn& turn = turns[i];
        Block& block = *turn.block;
        // A block some quarters of which were late has its turn again. If it had drops, those keep their old ones until then.
        if (std::any_of(block.quarters.begin(), block.quarters.end(), [](const Quarter& quarter) { return quarter.late; }))
        {
            block.valid = turn.fresh;
            continue;
        }
        turn.fresh = block.valid = true;
        block.x = turn.x;
        block.z = turn.z;
        block.builtAt = clock;
        block.forward = forward;
    }
}

// Drops fall along their column's slanted line, a little aside of it.
bool RainDropEmitter::BlockInView(const BandFrame& frame, const glm::vec2& mid, float distance)
{
    const float slope = kWindowSlope * distance;
    const float yTop = frame.cam.y + std::max(frame.bs.slabAbove, slope) + frame.longestStreak;
    const float yLo = frame.cam.y - std::max(frame.bs.slabBelow, slope) - frame.longestStreak;
    const float aside = 0.71f * kBlockSize + kTurbulenceReach;
    return frame.view.Outside(glm::vec3(mid.x - frame.s.x * yLo, yLo, mid.y - frame.s.y * yLo),
                              glm::vec3(mid.x - frame.s.x * yTop, yTop, mid.y - frame.s.y * yTop)) <= aside;
}

void RainDropEmitter::SimulateQuarter(BandFrame& nearFrame, BandFrame& closeFrame, const Turn& turn, int index)
{
    Quarter& quarter = turn.block->quarters[index];
    quarter.partial = false;
    quarter.time = nearFrame.t;
    quarter.lumMax = 0.0f;
    quarter.drops.clear();
    quarter.landings.clear();
    quarter.splashes.clear();

    for (BandFrame* frame : { &nearFrame, &closeFrame })
    {
        if (frame->dens <= 0.0f)
            continue;
        frame->quarter = &quarter;
        frame->halfStep = 0.5f * turn.period * nearFrame.p.speed;
        std::fill(std::begin(frame->sheets), std::end(frame->sheets), -1.0f);
        SimulateColumns(*frame, (turn.x << kBlockShift) + (index & 1) * kQuarterCells,
                        (turn.z << kBlockShift) + (index >> 1) * kQuarterCells, kQuarterCells);
    }
    for (const RainLanding& l : quarter.landings)
        owner->Splashes()->Build(l, quarter.splashes);
}

void RainDropEmitter::SimulateBokeh()
{
    if (bokehBuiltAt < 0.0 || clock - bokehBuiltAt >= kBokehPeriod)
    {
        const RainProfile& p = owner->FrameProfile();
        BandFrame frame(p, owner->Weather(), owner->Cover(), BandSettingsOf(1, p), 1, owner->debug.flipLight, false);
        PrepareSlots(frame);
        PrepareWind(frame);
        bokehBuiltAt = clock;
        bokeh.time = frame.t;
        bokeh.drops.clear();
        frame.quarter = &bokeh;
        std::fill(std::begin(frame.sheets), std::end(frame.sheets), -1.0f);
        frame.halfStep = 0.5f * kBokehPeriod * p.speed;
        const int half = frame.bs.nb / 2;
        SimulateColumns(frame, static_cast<int32_t>(std::floor(frame.camH.x / RainCover::CELL)) - half,
                        static_cast<int32_t>(std::floor(frame.camH.y / RainCover::CELL)) - half, frame.bs.nb);
        owner->stats.bokehDrops = static_cast<int>(bokeh.drops.size());
    }
    bokehShown = true;
}

// Simulates the band's columns of a square of cells. Jobs do that at once for different quarters: a column's slot in the
// table, like its free radius in the cover, belongs to one cell of the window, so to one quarter.
void RainDropEmitter::SimulateColumns(BandFrame& frame, int32_t firstX, int32_t firstZ, int cells)
{
    BandSlots& table = bandSlots[frame.table];
    const int nb = frame.bs.nb, half = nb / 2;
    const int32_t ccx = static_cast<int32_t>(std::floor(frame.camH.x / RainCover::CELL));
    const int32_t ccz = static_cast<int32_t>(std::floor(frame.camH.y / RainCover::CELL));
    for (int32_t ix = std::max(firstX, ccx - half); ix < std::min(firstX + cells, ccx + half); ++ix)
        for (int32_t iz = std::max(firstZ, ccz - half); iz < std::min(firstZ + cells, ccz + half); ++iz)
        {
            Column column;
            column.ix = ix;
            column.iz = iz;
            const size_t c = static_cast<size_t>(PosMod(ix, nb)) * nb + static_cast<size_t>(PosMod(iz, nb));
            column.state = &table.columns[c];
            column.slots = &table.slots[c * frame.bs.layers];
            const bool newCell = column.state->generation == 0 || column.state->ix != ix || column.state->iz != iz;
            if (newCell || column.state->generation != table.generation)
            {
                *column.state = SlotColumn{ ix, iz, table.generation };
                FillColumn(*column.state, column.slots, frame, newCell);
            }
            if (column.state->leanGeneration != table.leanGeneration)
            {
                column.state->leanGeneration = table.leanGeneration;
                FillLeans(*column.state, column.slots, frame);
            }

            if (!CullColumn(frame, column))
                continue;
            RefreshAccept(frame, column);
            for (int k = 0; k < frame.bs.layers; ++k)
                SimulateSlot(frame, column, column.slots[k]);
        }
}

RainDropEmitter::BandSlots& RainDropEmitter::PrepareSlots(const BandFrame& frame)
{
    const BandSettings& bs = frame.bs;
    const RainProfile& p = frame.p;
    BandSlots& table = bandSlots[frame.table];
    const std::array<float, 2> slabs = { bs.slabAbove, bs.slabBelow };
    const std::array<float, 5> leanInputs = { p.windDir, p.windSpeed, p.gustiness, frame.s.x, frame.s.y };
    const size_t columnCount = static_cast<size_t>(bs.nb) * bs.nb;
    if (table.columns.size() != columnCount)
    {
        table.columns.assign(columnCount, SlotColumn{});
        table.slots.assign(columnCount * bs.layers, DropSlot{});
    }
    if (table.generation == 0 || table.slabs != slabs)
    {
        table.slabs = slabs;
        ++table.generation;
    }
    if (table.leanGeneration == 0 || table.leanInputs != leanInputs)
    {
        table.leanInputs = leanInputs;
        ++table.leanGeneration;
    }
    return table;
}

bool RainDropEmitter::CullColumn(const BandFrame& frame, Column& column) const
{
    // The column's drawn height window.
    const glm::vec2 mid((static_cast<float>(column.ix) + 0.5f) * RainCover::CELL,
                        (static_cast<float>(column.iz) + 0.5f) * RainCover::CELL);
    const float distH = glm::length(mid - frame.camH);
    const float slope = frame.band == 0 ? kWindowSlope * distH : 0.0f;
    column.yTop = frame.cam.y + std::max(frame.bs.slabAbove, slope);
    column.yLo = frame.cam.y - std::max(frame.bs.slabBelow, slope);
    const float nearness = std::min(1.0f, kThinStart / std::max(distH, 1e-3f));
    column.keep = nearness * nearness;
    const bool ends = frame.bs.reach.y > 0.0f;
    if (ends)
        column.keep = 1.0f - glm::smoothstep(frame.bs.reach.x, frame.bs.reach.y, distH);
    if (column.state->thinPick * (1.0f - kThinSoft) >= column.keep)
        return false;   // every slot is thinned out
    // Undoes the thinning on average: the mean share of the slots' fades at this distance.
    column.thinGain = ends ? 1.0f : 1.0f / std::min(1.0f, (column.keep - 0.5f * kThinSoft) / (1.0f - kThinSoft));

    // A drop stays within lean x kLeanHeight of its column's line, so a slot can be in view only when
    // its lean covers the distance by which that line misses it.
    if (frame.cull)
    {
        const glm::vec2& s = frame.s;
        const float miss = frame.view.Outside(
                               glm::vec3(mid.x - s.x * column.yLo, column.yLo, mid.y - s.y * column.yLo),
                               glm::vec3(mid.x - s.x * column.yTop, column.yTop, mid.y - s.y * column.yTop))
                           - (kColumnMargin + frame.longestStreak
                              + frame.quadPerMetre * (distH + column.yTop - column.yLo));
        if (miss > 0.0f)
        {
            column.minLean = miss / kLeanHeight;
            column.drawable = column.state->lean >= column.minLean;
            frame.quarter->partial = true;
        }
        if (!column.drawable && !frame.splashes)
            return false;
    }

    column.smp = frame.cover.Find(column.ix, column.iz);
    if (column.smp == nullptr)
        return false;   // unknown cover: no rain

    // Splashes are timed by the real landing, also below the drawn window (seen from a roof).
    const bool hit = (column.smp->flags & RC_HIT) != 0;
    column.splashColumn = hit && (frame.probing
                                  || (frame.splashes && (!frame.cull || frame.view.Sees(column.smp->point, kLandingReach))));
    return column.drawable || column.splashColumn;
}

void RainDropEmitter::RefreshAccept(const BandFrame& frame, Column& column) const
{
    if (column.state->lambda == frame.L)
        return;
    column.state->lambda = frame.L;
    for (int k = 0; k < frame.bs.layers; ++k)
        column.slots[k].accept = std::exp(-(frame.L - frame.Ls) * (column.slots[k].diameter - 0.5f))
                                 * frame.ratio * frame.ratio * frame.ratio;
}

void RainDropEmitter::ResolveColumn(BandFrame& frame, Column& column)
{
    const int32_t ix = column.ix, iz = column.iz;
    constexpr int across = kBlockCells >> kSheetShift;
    float& sheet = frame.sheets[((ix >> kSheetShift) & (across - 1)) * across + ((iz >> kSheetShift) & (across - 1))];
    if (sheet < 0.0f)
        sheet = frame.weather.Sheet((glm::vec2(static_cast<float>((ix >> kSheetShift) * kSheetBlock),
                                               static_cast<float>((iz >> kSheetShift) * kSheetBlock))
                                     + 0.5f * kSheetBlock) * RainCover::CELL);
    column.densCell = frame.dens * sheet;
    column.edge = frame.band == 0 ? frame.cover.EdgeSamples(ix, iz) : nullptr;
    // Cell fade (Part D): a cell traced late or re-traced never switches its rain on in one frame.
    column.cellFade = std::clamp((frame.coverTime - column.smp->knownAt) / RainCover::kCellFade, 0.0f, 1.0f);
    LandingRange(*column.smp, column.edge, column.endLow, column.endHigh, column.open);
    column.life = SplashLife(column.edge != nullptr ? static_cast<uint8_t>(RS_WATER) : column.smp->surface);   // edge: any
}

void RainDropEmitter::SimulateSlot(BandFrame& frame, Column& column, const DropSlot& slot)
{
    const bool draw = column.drawable && slot.lean >= column.minLean;
    if (!draw && !column.splashColumn)
        return;
    const float thinShare = std::clamp((column.keep - slot.thinPick * (1.0f - kThinSoft)) / kThinSoft, 0.0f, 1.0f);
    if (thinShare <= 0.0f)
        return;   // thinned out at this distance
    if (slot.rank >= frame.rankMax)
        return;   // no drop size this slot could be accepted for
    if (column.densCell < 0.0f)
        ResolveColumn(frame, column);
    const float thr = std::min(1.0f, column.densCell * slot.accept) * frame.densityShare;
    if (slot.rank >= thr)
        return;

    if (column.splashColumn)
        LandSplashes(frame, column, slot);
    if (draw)
        DrawTrain(frame, column, slot, std::clamp((thr - slot.rank) / 0.03f, 0.0f, 1.0f), thinShare);
}

// An edge cell ends a near drop at the sub-sample of the drop's own quadrant: one sample per 0.5 m cell would
// end drops over the lower side at the upper height (RAIN_DESIGN.md 8.2).
RainDropEmitter::DropEnd RainDropEmitter::EndOf(const BandFrame& frame, const Column& column, const glm::vec2& h)
{
    const int quadrant = column.edge != nullptr ? RainCover::EdgeQuadrant(column.ix, column.iz, h) : -1;
    const RainCoverSample* sample = column.edge != nullptr ? &column.edge->sub[quadrant] : column.smp;
    return DropEnd{ quadrant, sample, EndHeight(*sample, frame.s, h, kNoLanding) };
}

void RainDropEmitter::LandSplashes(const BandFrame& frame, const Column& column, const DropSlot& slot)
{
    const RainProfile& p = frame.p;
    const RainCover& cover = frame.cover;
    const glm::vec2& s = frame.s;
    const float D = slot.diameter;
    const float v = slot.fallSpeed;
    // Member n stands at offset + n * spacing - v t: the index of the member at height y, fractional.
    const double fallen = v * frame.t - slot.offset;
    const auto indexAt = [&](float y) { return (y + fallen) * slot.perMetre; };

    // Only members just below a landing height can be within a splash's life.
    const int64_t lastLanded = FloorToInt(indexAt(column.endHigh));
    for (int64_t n = -FloorToInt(-indexAt(column.endLow - v * column.life)); n <= lastLanded; ++n)
    {
        const TrainMember m = MemberOf(slot, *column.state, n, frame.t);
        const DropEnd end = EndOf(frame, column, m.h);
        const float age = (end.y - m.y) / v;
        if (!(age >= 0.0f && age < SplashLife(end.sample->surface)) || !(end.sample->flags & RC_HIT))
            continue;
        if (frame.probing)
            floatEnds.push_back(FloatEnd{ *end.sample, glm::vec3(m.h.x - s.x * end.y, end.y, m.h.y - s.y * end.y),
                                          column.yLo });

        if (!frame.splashes || !RainCover::IsSplashCapable(*end.sample)
            || (frame.cull && !frame.view.Sees(end.sample->point, kLandingReach)))
            continue;
        const float fr = end.quadrant >= 0 ? cover.SubFreeRadius(column.ix, column.iz, end.quadrant)
                                           : cover.FreeRadius(column.ix, column.iz);
        const float rs = SplashRadius(D, p);
        if (fr < rs)
            continue;
        const glm::vec2 spH = cover.ToRainSpace(end.sample->point);
        glm::vec2 o = m.h - spH;
        const float ol = glm::length(o);
        if (ol > fr - rs)
            o *= (fr - rs) / ol;
        if (end.quadrant >= 0)
            o = cover.ClampEdgeOffset(column.ix, column.iz, end.quadrant, o);

        RainLanding land;
        land.point.x = end.sample->point.x + o.x;
        land.point.z = end.sample->point.z + o.y;
        const glm::vec3& nrm = end.sample->normal;
        land.point.y = end.sample->point.y
                     - (nrm.x * (land.point.x - end.sample->point.x) + nrm.z * (land.point.z - end.sample->point.z)) / nrm.y;

        // Same hand-over thinning as the drop it fell from (Part F).
        const float dH = glm::length(glm::vec2(land.point.x - frame.cam.x, land.point.z - frame.cam.z));
        const float r1 = p.nearRange + slot.handOver;
        const float wHand = 1.0f - glm::smoothstep(r1, r1 + RainDensity::kHandoverWidth, dH);
        if (slot.handPick >= wHand)
            continue;
        land.normal = nrm;
        land.age = age;
        land.diameter = D;
        land.seed = m.seed;
        land.surface = end.sample->surface;
        land.cellFade = column.cellFade;
        land.freeRadius = fr;
        frame.quarter->landings.push_back(land);
    }
}

void RainDropEmitter::DrawTrain(BandFrame& frame, const Column& column, const DropSlot& slot, float slotFade,
                                float thinShare)
{
    const glm::vec2& s = frame.s;
    const float v = slot.fallSpeed;
    const double fallen = v * frame.t - slot.offset;
    const auto indexAt = [&](float y) { return (y + fallen) * slot.perMetre; };

    // The members inside the window and above the landing height.
    const int64_t last = FloorToInt(indexAt(column.yTop));
    const float lowest = column.open ? column.yLo : std::max(column.yLo, column.endLow);
    for (int64_t n = -FloorToInt(-indexAt(lowest)); n <= last; ++n)
    {
        const TrainMember m = MemberOf(slot, *column.state, n, frame.t);
        const float yEnd = EndOf(frame, column, m.h).y;
        const float y = m.y;
        if (y <= yEnd)
            continue;   // landed, or under cover

        RainDrop drop;
        const glm::vec2 off = (m.slant - s) * std::min(y - yEnd, kLeanHeight);
        drop.head = glm::vec3(m.h.x - s.x * y - off.x, y, m.h.y - s.y * y - off.y);
        drop.axis = glm::normalize(glm::vec3(m.slant.x * v, -v, m.slant.y * v));
        drop.band = frame.band;

        // How it falls on until the block's next turn: aside too, while it is close above its landing. It is gone when
        // its head lands.
        const glm::vec2& aside = y - yEnd < kLeanHeight ? m.slant : s;
        drop.velocity = glm::vec3(aside.x * v, -v, aside.y * v);
        drop.end = std::min((y - yEnd) / v, 1.0e6f);

        float gain = 1.0f;   // distance strength
        if (frame.band == 0)
            gain = ShapeNearDrop(frame, column, slot, slotFade, drop);
        else
        {
            // Under cover = no bokeh drop.
            if ((column.smp->flags & RC_HIT) && !(column.smp->landY < y))
                continue;
            if (column.smp->flags & RC_HIT)
                drop.end = std::min(drop.end, (y - column.smp->landY) / v);
            ShapeBokehDrop(frame, slot, slotFade, drop);
        }
        FinishDrop(frame, column, m.seed, thinShare, gain, drop);
    }
}

// Length, width and alpha of a near drop; returns its distance strength.
float RainDropEmitter::ShapeNearDrop(const BandFrame& frame, const Column& column, const DropSlot& slot, float slotFade,
                                     RainDrop& drop)
{
    const RainProfile& p = frame.p;
    const float dH = glm::length(glm::vec2(drop.head.x - frame.cam.x, drop.head.z - frame.cam.z));
    const float r1 = p.nearRange + slot.handOver;
    // Hand-over (Part F): beyond the near range the drops thin by rank over the hand-over zone,
    // keeping each drop's alpha, so their density falls and the distant sheets - which thicken
    // by 1 - w over the same hashed-edge curve - take the rain over.
    const float wHand = 1.0f - glm::smoothstep(r1, r1 + RainDensity::kHandoverWidth, dH);
    const float thin = slot.handPick < wHand ? 1.0f : 0.0f;
    // Closer drops are the bokeh band's job - crisp lines that close look wrong.
    const float d3 = glm::length(drop.head - frame.cam);
    const float fade = thin * glm::smoothstep(0.6f, 1.2f, d3);
    drop.length = std::clamp(slot.fallSpeed * p.exposure, p.lenMin, p.lenMax);
    // Right in front of the camera a drop is wide enough to be seen as it is: most of the close look starts farther out.
    const float away = glm::smoothstep(1.0f, 4.0f, d3);
    drop.coreWidth = slot.diameter * 0.001f * p.dropWidth * frame.widthGain
                     * glm::mix(1.0f, glm::mix(std::sqrt(p.closeWidth), p.closeWidth, away), RainDensity::CloseShare(dH));
    drop.alpha = p.dropAlpha * p.visibility * slotFade * fade * column.cellFade;
    return glm::mix(1.0f, RainDensity::DistanceGain(p, dH), away);
}

void RainDropEmitter::ShapeBokehDrop(const BandFrame& frame, const DropSlot& slot, float slotFade, RainDrop& drop)
{
    const RainProfile& p = frame.p;
    const float d3 = glm::length(drop.head - frame.cam);
    const float fade = glm::smoothstep(0.25f, 0.45f, d3) * (1.0f - glm::smoothstep(1.1f, 1.5f, d3));
    drop.length = std::clamp(slot.fallSpeed * p.exposure * 1.6f, 0.4f, kBokehLenMax);
    drop.coreWidth = 0.02f + 0.02f * RainHash::U01(RainHash::Hash(slot.seed, 10));
    drop.alpha = p.bokehAlpha * (0.4f + 0.6f * RainHash::U01(RainHash::Hash(slot.seed, 13)))
                 * p.visibility * slotFade * fade;
}

// Window fades, far shaping, view test, lighting; adds the drop when anything of it shows.
void RainDropEmitter::FinishDrop(BandFrame& frame, const Column& column, uint32_t seed, float thinShare, float gain,
                                 RainDrop& drop)
{
    const RainProfile& p = frame.p;
    // Drops fade out towards both ends of the window: as strongly as in the middle of the time they are drawn so.
    const float fadeLength = kWindowFade * (column.yTop - column.yLo);
    const float yFade = drop.head.y + drop.velocity.y * frame.halfStep;
    drop.alpha *= glm::smoothstep(0.0f, fadeLength, column.yTop - yFade) * glm::smoothstep(0.0f, fadeLength, yFade - column.yLo);

    if (drop.alpha < 0.002f)
        return;

    // Lit where the simulated streak's middle is, before the far drops are lengthened.
    const glm::vec3 shadePos = drop.head - drop.axis * (drop.length * 0.5f);

    drop.centre = shadePos;   // the quad stays centred there when far-drop shaping stretches it
    const float dist = glm::length(shadePos - frame.viewCam);
    if (frame.band == 0)
    {
        drop.coreWidth *= column.thinGain;
        gain *= thinShare;
    }
    ShapeQuad(drop, dist, frame.pxK);
    // Distance strength and the thinning's fade. A distant drop never gets more opaque than a drop
    // next to the camera.
    if (gain != 1.0f)
        drop.alpha = std::min(drop.alpha * gain, std::min(1.0f, p.dropAlpha * p.visibility * std::max(1.0f, p.nearGain)));
    if (dist < 0.05f)
        return;
    // Out of view until its block's next turn, however the camera walks or turns before that: neither lit nor drawn.
    if (frame.cull && !frame.view.Sees(drop.centre, 0.5f * drop.length + drop.quadWidth + kWalkMargin
                                                        + 2.0f * frame.halfStep * glm::length(drop.velocity)))
    {
        frame.quarter->partial = true;
        return;
    }

    drop.radiance = RainLighting::Shade(owner->LightCache().Interpolated(shadePos), shadePos, frame.cam, p.gDrop,
                                        frame.lightParams);
    frame.quarter->drops.push_back(ToQuad(frame, drop, dist, seed));

    frame.quarter->lumMax = std::max(frame.quarter->lumMax, 0.2126f * drop.radiance.r + 0.7152f * drop.radiance.g
                                                        + 0.0722f * drop.radiance.b);
}

// The quad of a shaped and lit drop, seen from the camera of the block's turn.
RainDropEmitter::FallingQuad RainDropEmitter::ToQuad(const BandFrame& frame, const RainDrop& drop, float dist, uint32_t seed)
{
    const uint32_t gaze = RainHash::Hash(seed, 13);
    FallingQuad quad;
    quad.velocity = drop.velocity;
    quad.end = drop.end;
    InstanceData& inst = quad.quad;
    inst.Color = glm::vec4(RainLighting::ApplyFog(drop.radiance, dist), drop.alpha);
    const glm::vec3 vdir = (drop.centre - frame.viewCam) / dist;
    if (std::abs(glm::dot(drop.axis, vdir)) > 0.96f)
    {
        // Head-on: a small round dot.
        const glm::mat4 m = MathHelper::CreateBillboardMatrix(drop.head, frame.viewCam, frame.forward, frame.right, frame.up,
                                   glm::vec3(std::max(drop.coreWidth * 2.0f, 1.5f * dist * frame.pxK)), 0.0f);
        for (int i = 0; i < 4; ++i)
            inst.model[i] = m[i];
        inst.UvPositionAndScale = RainSprite::WithGaze(glm::vec4(7.0f / 8.0f, 0.0f, 1.0f / 8.0f, 1.0f / 8.0f), gaze);
        inst.Color.a *= 0.35f;
    }
    else
    {
        // Axial billboard: +y = tail (texture top), the quad turns around the drop axis to face the camera.
        const uint32_t tile = drop.band == 0 ? RainHash::Hash(seed, 9) % 5 : 5 + RainHash::Hash(seed, 9) % 2;
        const glm::vec3 side = glm::normalize(glm::cross(drop.axis, vdir));
        const float shown = drop.band == 0 ? kTileShown : 1.0f;
        inst.model[0] = glm::vec4(side * (drop.quadWidth * shown), 0.0f);
        inst.model[1] = glm::vec4(-drop.axis * drop.length, 0.0f);
        inst.model[2] = glm::vec4(glm::cross(side, drop.axis), 0.0f);
        inst.model[3] = glm::vec4(drop.centre, 1.0f);
        inst.UvPositionAndScale = RainSprite::WithGaze(glm::vec4((static_cast<float>(tile) + 0.5f * (1.0f - shown)) / 8.0f, 0.0f,
                                                                 shown / 8.0f, 1.0f), gaze);
    }
    return quad;
}

void RainDropEmitter::LandingRange(const RainCoverSample& smp, const RainEdgeSamples* edge, float& low, float& high,
                                   bool& open)
{
    low = std::numeric_limits<float>::max();
    high = kNoLanding;
    open = false;
    const auto take = [&](const RainCoverSample& s)
    {
        if (!(s.flags & RC_HIT))
        {
            open = true;
            return;
        }
        // A flat sample ends every drop at its height, a sloped one on its plane within the cell.
        float slack = 0.02f;
        if (!(s.flags & (RC_STEEP | RC_CEILING)))
            slack += kCellReach * std::sqrt(s.normal.x * s.normal.x + s.normal.z * s.normal.z) / std::max(s.normal.y, 0.1f);
        low = std::min(low, s.landY - slack);
        high = std::max(high, s.landY + slack);
    };
    if (edge == nullptr)
        take(smp);
    else
        for (const RainCoverSample& s : edge->sub)
            take(s);
    low = std::min(low, high);   // nothing hit at all: an empty range
}

void RainDropEmitter::FillColumn(SlotColumn& column, DropSlot* slots, const BandFrame& frame, bool newCell) const
{
    const BandSettings& bs = frame.bs;

    column.thinPick = 1.0f;
    for (int k = 0; k < bs.layers; ++k)
    {
        DropSlot& slot = slots[k];
        if (newCell)
        {
            slot.seed = RainHash::Hash(RainHash::Hash(RainHash::Cell(column.ix, column.iz), static_cast<uint32_t>(k)),
                                       bs.salt);
            slot.rank = RainHash::U01(RainHash::Hash(slot.seed, 1));
            slot.handOver = RainHash::U01(RainHash::Hash(slot.seed, 8)) * 2.0f - 1.0f;   // the hashed edge, +-1 m
            slot.handPick = RainHash::U01(RainHash::Hash(slot.seed, 16));
            slot.thinPick = RainHash::U01(RainHash::Hash(slot.seed, 18));

            // Drop diameter, fixed per slot so nothing jumps when R ramps. What we see of rain is weighted by drop
            // cross-section (D^2 x MP number density), so the sample is gamma(3) around the storm lambda.
            const float E = -std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(slot.seed, 2)))
                          - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(slot.seed, 14)))
                          - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(slot.seed, 15)));
            slot.diameter = std::clamp(0.5f + E / RainWeather::LambdaStorm(), 0.5f, 4.5f);   // mm
            slot.fallSpeed = RainWeather::FallSpeed(slot.diameter);

            const float th = static_cast<float>(glm::two_pi<double>()) * RainHash::U01(RainHash::Hash(slot.seed, 7));
            slot.turbulence = glm::vec2(std::cos(th), std::sin(th)) * std::tan(glm::radians(kTurbulenceDegrees))
                              * RainHash::U01(RainHash::Hash(slot.seed, 6));
        }
        // One drop per slab height plus the rest: the density per volume the slab model gives, at every height.
        slot.spacing = bs.slabAbove + bs.slabBelow + kSlotRest * slot.fallSpeed;
        slot.perMetre = 1.0 / slot.spacing;
        slot.offset = RainHash::U01(RainHash::Hash(slot.seed, 3)) * slot.spacing;
        column.thinPick = std::min(column.thinPick, slot.thinPick);
    }
}

void RainDropEmitter::FillLeans(SlotColumn& column, DropSlot* slots, const BandFrame& frame)
{
    column.lean = 0.0f;
    for (int k = 0; k < frame.bs.layers; ++k)
    {
        DropSlot& slot = slots[k];
        slot.lean = glm::length(frame.baseWind / slot.fallSpeed + slot.turbulence - frame.s) + frame.gustBound / slot.fallSpeed;
        column.lean = std::max(column.lean, slot.lean);
    }
}

glm::vec2 RainDropEmitter::GustWind(double t) const
{
    // The nearest sample is enough: a member keeps its wind, so nothing steps while it falls.
    const int64_t step = FloorToInt(t / kWindStep + 0.5);
    const WindSample& sample = windTable[static_cast<size_t>(step) % windTable.size()];
    if (sample.generation == windGeneration && sample.step == step)
        return sample.wind;
    return owner->Weather().WindAt(static_cast<double>(step) * kWindStep);
}

void RainDropEmitter::PrepareWind(const BandFrame& frame)
{
    const std::array<float, 3> inputs = { frame.p.windDir, frame.p.windSpeed, frame.p.gustiness };
    if (windInputs != inputs)
    {
        windInputs = inputs;
        ++windGeneration;
    }
    // A drop at height y passed or passes height 0 at t + y / v, the slowest ones the farthest from now.
    const double slowest = kWindStep * RainWeather::FallSpeed(0.5f);
    const float reach = std::max(frame.bs.slabAbove + frame.bs.slabBelow, kWindowSlope * 0.5f * frame.bs.nb * RainCover::CELL);
    const int64_t from = FloorToInt(frame.t / kWindStep + std::min(0.0f, frame.cam.y - reach) / slowest);
    const int64_t to = FloorToInt(frame.t / kWindStep + std::max(0.0f, frame.cam.y + reach) / slowest) + 1;
    for (int64_t step = from; step <= std::min(to, from + static_cast<int64_t>(windTable.size()) - 1); ++step)
    {
        WindSample& sample = windTable[static_cast<size_t>(step) % windTable.size()];
        if (sample.generation != windGeneration || sample.step != step)
            sample = WindSample{ step, windGeneration, frame.weather.WindAt(static_cast<double>(step) * kWindStep) };
    }
}

RainDropEmitter::TrainMember RainDropEmitter::MemberOf(const DropSlot& slot, const SlotColumn& column, int64_t n,
                                                       double t)
{
    TrainMember m;
    m.seed = RainHash::Hash(slot.seed, static_cast<uint32_t>(n));
    const double atZero = slot.offset + static_cast<double>(n) * slot.spacing;   // the member's height at t = 0
    m.y = static_cast<float>(atZero - slot.fallSpeed * t);
    const uint32_t at = RainHash::Hash(m.seed, 4);   // 16 bits of it each way
    m.h = (glm::vec2(static_cast<float>(column.ix), static_cast<float>(column.iz))
           + 0.05f + glm::vec2(static_cast<float>(at & 0xFFFF), static_cast<float>(at >> 16)) * (0.9f / 65536.0f))
          * RainCover::CELL;
    // The member keeps the wind of the moment it passes height 0: a straight path, the same from anywhere.
    m.slant = GustWind(atZero / slot.fallSpeed) / slot.fallSpeed + slot.turbulence;
    return m;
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
    const float rate = NearLandingRate(weather, p, 1.0f) * p.midSplashes;
    if (outer <= p.nearRange || rate <= 0.0f)
        return;

    MidRing ring(p, cover, weather, Camera::position, outer, rate);
    ring.cycles = midCycles = weather.Advance(midCycles, 1.0, ring.period);

    const glm::vec2 camH = cover.ToRainSpace(ring.cam);
    const int32_t ccx = static_cast<int32_t>(std::floor(camH.x / RainCover::CELL));
    const int32_t ccz = static_cast<int32_t>(std::floor(camH.y / RainCover::CELL));
    const int rad = static_cast<int>(std::ceil(outer / RainCover::CELL)) + 1;
    for (int dx = -rad; dx <= rad; ++dx)
        for (int dz = -rad; dz <= rad; ++dz)
            MidCellLandings(ring, ccx + dx, ccz + dz, ringLandings);
}

void RainDropEmitter::CheckFloatingEnd(const RainCoverSample& smp, const glm::vec3& end, float yBot)
{
    // Three kinds of end are not floating drops and are never traced: the cover stopped the rain above the cell
    // (a ceiling sample), the column has no surface at all and the drop leaves the bottom of the window, or the
    // sample is steep - a wall the probe would run parallel to and could only ever miss (RAIN_DESIGN.md 8.2
    // "Steeper hits end the drop silently"). A steep end is measured by its distance from the wall plane. A steep
    // sample below the window bottom never reaches a wall - the drop leaves the window first - so it counts as a slab.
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

void RainDropEmitter::CollectLandings(std::vector<RainLanding>& out) const
{
    out.insert(out.end(), ringLandings.begin(), ringLandings.end());
    for (const Turn& turn : turns)
    {
        if (!turn.fresh)
            continue;
        for (const Quarter& quarter : turn.block->quarters)
            for (RainLanding l : quarter.landings)
            {
                l.age += static_cast<float>(drawTime - quarter.time);
                out.push_back(l);
            }
    }
}

// Simulates the blocks whose turn it is, then moves every quad to where it has fallen since its block's turn.
void RainDropEmitter::PreFinalizeEarlyJobs(std::vector<std::function<void()>>& jobs)
{
    jobsStart = std::chrono::steady_clock::now();
    nextShare = 0;
    jobMs.fill(0.0f);
    // A paused game has no Update: the turns are all over then, and the quads only need their place in the next buffer.
    laidOut = false;
    const size_t open = turnsGiven * kQuarters - quartersOver.load();
    if (open == 0)
        LayOutQuads();
    const size_t wanted = std::max((open + kQuartersPerJob - 1) / kQuartersPerJob, shares.size());
    const int count = static_cast<int>(std::min<size_t>(wanted, kMaxJobs));
    for (int job = 0; job < count; ++job)
        jobs.push_back([this, job]() { EarlyJob(job); });
}

void RainDropEmitter::EarlyJob(int job)
{
    const auto t0 = std::chrono::steady_clock::now();
    if (SimulateTurns())
    {
        EndTurns();
        LayOutQuads();
    }
    while (!laidOut.load(std::memory_order_acquire))
        std::this_thread::yield();
    for (size_t i; (i = nextShare.fetch_add(1)) < shares.size();)
        MoveQuads(shares[i]);
    jobMs[job] = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainDropEmitter::LayOutQuads()
{
    visible.clear();
    float lumMax = 0.0f;
    size_t drops = 0;
    for (const Turn& turn : turns)
    {
        if (!turn.fresh)
            continue;
        for (const Quarter& quarter : turn.block->quarters)
        {
            visible.push_back(&quarter);
            drops += quarter.drops.size();
            lumMax = std::max(lumMax, quarter.lumMax);
        }
    }
    if (bokehShown)
        visible.push_back(&bokeh);
    owner->stats.nearDrops = static_cast<int>(drops);
    owner->stats.radLumMax = lumMax;

    shares.clear();
    size_t count = 0, from = 0;
    for (size_t i = 0; i < visible.size(); ++i)
    {
        if (shares.empty() || count - shares.back().at >= kQuadsPerJob)
        {
            if (!shares.empty())
                shares.back().last = i;
            shares.push_back(Share{ i, visible.size(), count });
        }
        count += visible[i]->drops.size();
    }
    // Only ever grows: writing zeros over what the jobs overwrite anyway would cost as much as they do.
    if (instances.size() < count)
        instances.resize(count + count / 4);
    instanceCount = count;
    laidOut.store(true, std::memory_order_release);
}

void RainDropEmitter::MoveQuads(Share& share)
{
    InstanceData* out = instances.data() + share.at;
    float alphaSum = 0.0f;
    for (size_t i = share.first; i < share.last; ++i)
    {
        const Quarter& quarter = *visible[i];
        const float age = static_cast<float>(drawTime - quarter.time);
        for (const FallingQuad& q : quarter.drops)
        {
            *out = q.quad;
            out->model[3] += glm::vec4(q.velocity * age, 0.0f);
            if (age >= q.end)
                out->model[0] = out->model[1] = glm::vec4(0.0f);   // landed: nothing to draw until the block's next turn
            else
                alphaSum += q.quad.Color.a;
            ++out;
        }
    }
    share.alphaSum = alphaSum;
}

void RainDropEmitter::PreFinalize()
{
    float alphaSum = 0.0f, longest = 0.0f;
    for (const Share& share : shares)
        alphaSum += share.alphaSum;
    for (const float ms : jobMs)
        longest = std::max(longest, ms);
    owner->stats.dropAlphaSum = alphaSum;
    owner->stats.instances = static_cast<int>(instanceCount);
    owner->stats.preFinalizeMs = longest;

    owner->UpdateCoverIfDue();   // all drops are built now
}

void RainDropEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    rainCommand.Instances.swap(instances);
    rainCommand.Count = instanceCount;
    // Until the async upload lands the shader binds its black fallback (Shader.cpp: SetTexture): draw nothing.
    if (tex == nullptr || tex->loadState.currentTier.load(std::memory_order_acquire) != AssetLoadTier::Visual)
    {
        rainCommand.Count = 0;
        tex = nullptr;
    }
    rainCommand.ResolvedTexture = tex;
    rainCommand.IsDecal = false;
    rainCommand.PixelShader = PixelShader;
    rainCommand.BlendMode = BlendMode;
    rainCommand.Water = RainDrawCommand::WaterOf(owner->FrameProfile());

    SyncCommandFlags(rainCommand);
}
