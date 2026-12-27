#include "RainCover.h"

#include <Level.hpp>
#include <Time.hpp>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <algorithm>
#include <limits>

namespace
{
    inline int32_t PosMod(int32_t a, int32_t m) { return ((a % m) + m) % m; }

    // 3D direction of falling rain for a slope s (metres sideways per metre fallen): (s.x, -1, s.y).
    inline glm::vec3 FallDir(const glm::vec2& s) { return glm::normalize(glm::vec3(s.x, -1.0f, s.y)); }

    // True when the slot already held this cell and its landing data did not change, so the cell keeps its
    // knownAt and the rain on it does not fade again (Part D cell fade).
    bool CellSettled(const RainCoverSample& prev, const RainCoverSample& cur, int32_t ix, int32_t iz)
    {
        return (prev.flags & RC_KNOWN) && prev.ix == ix && prev.iz == iz
            && prev.landY == cur.landY && prev.flags == cur.flags && prev.surface == cur.surface;
    }

    // True when the slot does not hold a known cell of this cascade: the cell is unknown to it.
    bool SlotUnknown(const RainCoverSample& s, int32_t ix, int32_t iz)
    {
        return !(s.flags & RC_KNOWN) || s.ix != ix || s.iz != iz;
    }

    // Torus slot of a fine cell (N is a power of two).
    inline size_t SlotOf(int32_t ix, int32_t iz)
    {
        return static_cast<size_t>(ix & (RainCover::N - 1)) * RainCover::N + static_cast<size_t>(iz & (RainCover::N - 1));
    }

    // Every (dx, dz) inside the torus radius, sorted by distance: the fill order of one cascade.
    std::vector<glm::ivec2> BuildOffsets(int n)
    {
        const float r = n * 0.5f - 1.0f;
        std::vector<std::pair<float, glm::ivec2>> dist;
        for (int dx = -n / 2 + 1; dx < n / 2; ++dx)
            for (int dz = -n / 2 + 1; dz < n / 2; ++dz)
            {
                const float d = static_cast<float>(dx * dx + dz * dz);
                if (d <= r * r)
                    dist.push_back({ d, glm::ivec2(dx, dz) });
            }
        std::sort(dist.begin(), dist.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<glm::ivec2> out;
        for (const auto& e : dist)
            out.push_back(e.second);
        return out;
    }

    // The fill orders, the same for every grid.
    const std::vector<glm::ivec2>& FineOffsets() { static const auto o = BuildOffsets(RainCover::N); return o; }
    const std::vector<glm::ivec2>& MidOffsets() { static const auto o = BuildOffsets(RainCover::MID_N); return o; }
    const std::vector<glm::ivec2>& CoarseOffsets() { static const auto o = BuildOffsets(RainCover::COARSE_N); return o; }

    std::chrono::steady_clock::time_point After(float ms)
    {
        return std::chrono::steady_clock::now()
               + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float, std::milli>(ms));
    }

    // True when the cell and its 4 neighbours are all known hits whose landing heights span less than step (m):
    // one card fits without straddling a roof edge (RAIN_DESIGN.md 6.2). find looks one cascade up.
    template <typename Find>
    bool PatchOpen(const RainCoverSample* own, float step, Find find)
    {
        static constexpr int32_t kNeighbours[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
        float lo = own->landY, hi = own->landY;
        for (const auto& n : kNeighbours)
        {
            const RainCoverSample* q = find(own->ix + n[0], own->iz + n[1]);
            if (q == nullptr || !(q->flags & RC_HIT))
                return false;
            lo = std::min(lo, q->landY);
            hi = std::max(hi, q->landY);
        }
        return hi - lo < step;
    }
}

uint64_t RainCover::CellKey(int32_t ix, int32_t iz)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(ix)) << 32) | static_cast<uint32_t>(iz);
}

void RainCover::Aim(glm::vec2 slant, float traceTop, float traceBottom)
{
    slope = slant;
    curTraceTop = traceTop;
    curTraceBottom = traceBottom;
    aimed = true;
}

bool RainCover::Fits(glm::vec2 slant, float traceTop, float traceBottom) const
{
    return traceTop == curTraceTop && traceBottom == curTraceBottom
           && glm::dot(FallDir(slope), FallDir(slant)) >= std::cos(glm::radians(4.0f));
}

void RainCover::Succeed(const RainCover& drawn)
{
    generation = drawn.generation + 1;
    coverTime = drawn.coverTime;   // one clock, so knownAt means the same in both
    outdoor = drawn.outdoor;
    lastNow = drawn.lastNow;
    hasLastNow = drawn.hasLastNow;
    knownBack = kCellFade;
    staticCache.reserve(N * N);    // no rehash of a full cache within one frame
}

bool RainCover::Covers(const RainCover& drawn) const
{
    return fineSwept == FineOffsets().size() && edgeQueue.empty() && fineKnownR >= drawn.fineKnownR && midKnownR >= drawn.midKnownR
           && coarseKnownR >= drawn.coarseKnownR;
}

bool RainCover::Release()
{
    int left = 4000;   // entries a frame
    for (auto* cache : { &staticCache, &midStaticCache, &coarseStaticCache })
        while (left > 0 && !cache->empty())
        {
            cache->erase(cache->begin());
            --left;
        }
    return left > 0;
}

void RainCover::Build(const glm::vec3& camPos, double now)
{
    const Clock::time_point deadline = After(std::clamp(kBuildShare * Time::DeltaTimeF * 1000.0f, kBuildMsMin, kBuildMsMax));
    tracesLastFrame = 0;
    coverTime += static_cast<double>(Time::DeltaTimeF);

    // The small cascades first, they are done in a fraction of the fine one's time.
    const glm::vec2 camH = ToRainSpace(camPos);
    const int32_t cx = static_cast<int32_t>(std::floor(camH.x / CELL));
    const int32_t cz = static_cast<int32_t>(std::floor(camH.y / CELL));
    FillMidPass(camH, now, std::numeric_limits<int>::max(), deadline);
    FillCoarsePass(camH, now, std::numeric_limits<int>::max(), deadline);
    // Going through the whole order costs more than a frame's share, so it is resumed, not restarted. Edges compare
    // neighbouring cells, so they wait for all of them.
    if (fineSwept < FineOffsets().size())
        SweepFine(cx, cz, now, deadline);
    else
    {
        FillEdges(cx, cz, now, deadline);
        ScanWindow(cx, cz, nullptr, now, deadline);   // what walking has uncovered meanwhile, and the known radius
    }
}

void RainCover::SweepFine(int32_t cx, int32_t cz, double now, Clock::time_point deadline)
{
    const std::vector<glm::ivec2>& offsets = FineOffsets();
    for (; fineSwept < offsets.size(); ++fineSwept)
    {
        if (tracesLastFrame >= maxTracesPerFrame || (fineSwept % 32 == 0 && Clock::now() >= deadline))
            return;
        const int32_t ix = cx + offsets[fineSwept].x;
        const int32_t iz = cz + offsets[fineSwept].y;
        if (NeedsTrace(slots[0][SlotOf(ix, iz)], ix, iz, now))
            FillCell(ix, iz, curTraceTop, curTraceBottom, now, tracesLastFrame);
    }
}

// Goes through the window nearest first, filling what it does not know, and stops at the end until the camera enters
// another cell. A frame does its share and the next one resumes, so standing still costs nothing. While the cells
// around the camera are still unknown (viewForward given) the view cone goes first.
void RainCover::ScanWindow(int32_t cx, int32_t cz, const glm::vec2* viewForward, double now, Clock::time_point deadline)
{
    const std::vector<glm::ivec2>& offsets = FineOffsets();
    constexpr float fullRadius = (N * 0.5f - 1.0f) * CELL;
    if (!scanStarted || cx != scanX || cz != scanZ)
    {
        const float moved = scanStarted ? CELL * std::sqrt(static_cast<float>((cx - scanX) * (cx - scanX) + (cz - scanZ) * (cz - scanZ)))
                                        : fullRadius;
        fineKnownR = std::max(0.0f, fineKnownR - moved);   // until the scan has been past that distance again
        scanStarted = true;
        scanX = cx;
        scanZ = cz;
        scanned = 0;
        coneScanned = viewForward != nullptr ? 0 : offsets.size();
    }

    // The cone is 60 degrees to each side of the view, and everything within 3 m.
    const float coneCos = std::cos(glm::radians(60.0f));
    for (int checks = 1; coneScanned < offsets.size(); ++coneScanned, ++checks)
    {
        if (tracesLastFrame >= maxTracesPerFrame || (checks % 32 == 0 && Clock::now() >= deadline))
            return;
        const glm::ivec2 off = offsets[coneScanned];
        const float len = std::sqrt(static_cast<float>(off.x * off.x + off.y * off.y));
        if (viewForward != nullptr && len * CELL >= 3.0f && glm::dot(glm::vec2(off), *viewForward) <= coneCos * len)
            continue;
        const int32_t ix = cx + off.x, iz = cz + off.y;
        if (SlotUnknown(slots[0][SlotOf(ix, iz)], ix, iz))
            FillCell(ix, iz, curTraceTop, curTraceBottom, now, tracesLastFrame);
    }

    int work = 0;
    for (; scanned < offsets.size(); ++scanned)
    {
        const glm::ivec2 off = offsets[scanned];
        // Everything nearer than this cell is known.
        if (tracesLastFrame >= maxTracesPerFrame || (work >= 512 && Clock::now() >= deadline))
        {
            fineKnownR = std::max(fineKnownR, std::sqrt(static_cast<float>(off.x * off.x + off.y * off.y)) * CELL);
            return;
        }
        work = work >= 512 ? 0 : work + 1;
        const int32_t ix = cx + off.x, iz = cz + off.y;
        if (SlotUnknown(slots[0][SlotOf(ix, iz)], ix, iz))
        {
            FillCell(ix, iz, curTraceTop, curTraceBottom, now, tracesLastFrame);
            work += 16;   // a trace takes as long as many checks
        }
    }
    fineKnownR = fullRadius;
}

// Cells and edges over things that can move are traced again every half second. A few are looked at per frame, in turn.
void RainCover::RetraceMovable(int32_t cx, int32_t cz, double now, Clock::time_point deadline)
{
    const int32_t half = N / 2;
    for (int i = 0; i < kRetraceChecks && !movable.empty(); ++i)
    {
        if (movableAt >= movable.size())
        {
            movableAt = 0;
            break;   // all of them looked at
        }
        const glm::ivec2 cell = movable[movableAt];
        const RainCoverSample& slot = slots[0][SlotOf(cell.x, cell.y)];
        const bool gone = SlotUnknown(slot, cell.x, cell.y) || (slot.flags & RC_STATIC) || std::abs(cell.x - cx) > half
                          || std::abs(cell.y - cz) > half;
        if (gone)
        {
            movable[movableAt] = movable.back();
            movable.pop_back();
            continue;
        }
        if (now >= static_cast<double>(slot.retraceAt))
        {
            if (tracesLastFrame >= maxTracesPerFrame || Clock::now() >= deadline)
                return;
            FillCell(cell.x, cell.y, curTraceTop, curTraceBottom, now, tracesLastFrame);
        }
        ++movableAt;
    }
    for (int i = 0; i < kRetraceChecks && !movableEdges.empty(); ++i)
    {
        if (movableEdgeAt >= movableEdges.size())
        {
            movableEdgeAt = 0;
            break;
        }
        const glm::ivec2 cell = movableEdges[movableEdgeAt];
        const auto have = edgeSamples.find(CellKey(cell.x, cell.y));
        if (have == edgeSamples.end() || have->second.isStatic || !IsEdgeCell(cell.x, cell.y))
        {
            movableEdges[movableEdgeAt] = movableEdges.back();
            movableEdges.pop_back();
            continue;
        }
        if (now >= static_cast<double>(have->second.retraceAt))
        {
            if (tracesLastFrame >= maxTracesPerFrame || Clock::now() >= deadline)
                return;
            FillEdgeSamples(cell.x, cell.y, curTraceTop, curTraceBottom, now, tracesLastFrame);
        }
        ++movableEdgeAt;
    }
}

void RainCover::Update(const glm::vec3& camPos, const glm::vec3& camForward, double now)
{
    tracesLastFrame = 0;
    coverTime += static_cast<double>(Time::DeltaTimeF);

    const glm::vec2 camH = ToRainSpace(camPos);
    const int32_t cx = static_cast<int32_t>(std::floor(camH.x / CELL));
    const int32_t cz = static_cast<int32_t>(std::floor(camH.y / CELL));

    // The share of a second the cover may take: large while the ground around the camera is unknown, then small, as the
    // cells that walking uncovers lie far outside the drawn range.
    const bool settled = fineKnownR >= kSettledRadius;
    const float ms = Time::DeltaTimeF * 1000.0f;
    const Clock::time_point deadline = After(settled ? std::clamp(kSettledShare * ms, kSettledMsMin, maxTraceMs)
                                                     : std::clamp(kFillShare * ms, kFillMsMin, maxTraceMs));
    const glm::vec2 fwd = glm::normalize(glm::vec2(camForward.x, camForward.z) + glm::vec2(1e-6f, 0.0f));
    ScanWindow(cx, cz, settled ? nullptr : &fwd, now, deadline);
    FillEdges(cx, cz, now, deadline);
    RetraceMovable(cx, cz, now, deadline);
    if (std::max(std::abs(cx - pruneX), std::abs(cz - pruneZ)) >= kPruneCells)
    {
        PruneEdgeSamples(cx, cz);
        pruneX = cx;
        pruneZ = cz;
    }

    // The small cascades: only when the camera enters another cell of theirs, while they still miss some, and now and
    // then for things that move.
    sinceSmall += Time::DeltaTimeF;
    const glm::ivec2 mid(static_cast<int>(std::floor(camH.x / MID_CELL)), static_cast<int>(std::floor(camH.y / MID_CELL)));
    const bool recheck = sinceSmall >= kRecheck;
    if (recheck)
        sinceSmall = 0.0f;
    midTracesLastFrame = coarseTracesLastFrame = 0;
    if (recheck || mid != midCell || midKnownR < (MID_N * 0.5f - 1.0f) * MID_CELL)
    {
        const int before = tracesLastFrame;
        FillMidPass(camH, now, kMidTracesPerFrame, deadline);
        midTracesLastFrame = tracesLastFrame - before;
        midCell = mid;
    }
    if (recheck || coarseKnownR < (COARSE_N * 0.5f - 1.0f) * COARSE_CELL)
    {
        const int before = tracesLastFrame;
        FillCoarsePass(camH, now, kCoarseTracesPerFrame, deadline);
        coarseTracesLastFrame = tracesLastFrame - before;
    }

    // Outdoor factor: open-sky fraction over cells within 3 m of the camera cell, smoothed.
    if (recheck || !hasLastNow)
    {
        int known = 0, open = 0;
        const int rad = static_cast<int>(std::ceil(3.0f / CELL));
        for (int dx = -rad; dx <= rad; ++dx)
            for (int dz = -rad; dz <= rad; ++dz)
            {
                const RainCoverSample* s = Find(cx + dx, cz + dz);
                if (s == nullptr)
                    continue;
                ++known;
                if (!(s->flags & RC_HIT) || s->landY < camPos.y)
                    ++open;
            }
        outdoorTarget = known > 0 ? static_cast<float>(open) / static_cast<float>(known) : 0.0f;
    }
    const float dt = hasLastNow ? static_cast<float>(std::max(0.0, now - lastNow)) : 0.0f;
    outdoor += (outdoorTarget - outdoor) * std::min(1.0f, dt / 0.5f);
    lastNow = now;
    hasLastNow = true;
}

glm::vec2 RainCover::Slope() const { return slope; }

glm::vec2 RainCover::ToRainSpace(const glm::vec3& p) const
{
    return glm::vec2(p.x + slope.x * p.y, p.z + slope.y * p.y);
}

const RainCoverSample* RainCover::Find(int32_t ix, int32_t iz) const
{
    const RainCoverSample& s = slots[0][SlotOf(ix, iz)];
    if (!(s.flags & RC_KNOWN) || s.ix != ix || s.iz != iz)
        return nullptr;   // slot holds another cell: unknown
    return &s;
}

const RainCoverSample* RainCover::FindMid(int32_t ix, int32_t iz) const
{
    const RainCoverSample& s = midSlots[PosMod(ix, RainCover::MID_N)][PosMod(iz, RainCover::MID_N)];
    if (!(s.flags & RC_KNOWN) || s.ix != ix || s.iz != iz)
        return nullptr;   // slot holds another cell: unknown
    return &s;
}

bool RainCover::MidCardOpen(int32_t ix, int32_t iz) const
{
    const RainCoverSample* own = FindMid(ix, iz);
    if (own == nullptr || !(own->flags & RC_HIT) || (own->flags & (RC_STEEP | RC_CEILING)))
        return false;
    return PatchOpen(own, kMidCardStep, [this](int32_t x, int32_t z) { return FindMid(x, z); });
}

const RainCoverSample* RainCover::FindCoarse(int32_t ix, int32_t iz) const
{
    const RainCoverSample& s = coarseSlots[PosMod(ix, RainCover::COARSE_N)][PosMod(iz, RainCover::COARSE_N)];
    if (!(s.flags & RC_KNOWN) || s.ix != ix || s.iz != iz)
        return nullptr;   // slot holds another cell: unknown
    return &s;
}

bool RainCover::CoarseCurtainOpen(int32_t ix, int32_t iz) const
{
    const RainCoverSample* own = FindCoarse(ix, iz);
    if (own == nullptr || !(own->flags & RC_HIT) || (own->flags & (RC_STEEP | RC_CEILING)))
        return false;
    return PatchOpen(own, kCoarseCurtainStep, [this](int32_t x, int32_t z) { return FindCoarse(x, z); });
}

int RainCover::MidKnownCount() const
{
    int count = 0;
    for (const auto& row : midSlots)
        for (const auto& s : row)
            if (s.flags & RC_KNOWN)
                ++count;
    return count;
}

int RainCover::CoarseKnownCount() const
{
    int count = 0;
    for (const auto& row : coarseSlots)
        for (const auto& s : row)
            if (s.flags & RC_KNOWN)
                ++count;
    return count;
}

bool RainCover::IsSheltered(const glm::vec3& p) const
{
    const glm::vec2 h = ToRainSpace(p);
    const RainCoverSample* s = Find(static_cast<int32_t>(std::floor(h.x / CELL)), static_cast<int32_t>(std::floor(h.y / CELL)));
    if (s == nullptr)
        return true;   // unknown: assume sheltered, never rain indoors by mistake
    return (s->flags & RC_HIT) && s->landY > p.y + 0.05f;
}

float RainCover::OutdoorFactor() const { return outdoor; }

float RainCover::FreeRadius(int32_t ix, int32_t iz) const
{
    const RainCoverSample* own = Find(ix, iz);
    if (own == nullptr || !(own->flags & RC_HIT) || (own->flags & (RC_STEEP | RC_CEILING)))
        return 0.0f;
    float& kept = freeRadii[SlotOf(ix, iz)];
    if (kept < 0.0f)
        kept = MeasureFreeRadius(ix, iz, *own);
    return kept;
}

float RainCover::MeasureFreeRadius(int32_t ix, int32_t iz, const RainCoverSample& own) const
{
    // A neighbour is "planar" with the cell: known, hit, not steep/ceiling, same-ish normal, on the cell's plane.
    auto planar = [&](int32_t x, int32_t z) -> bool
    {
        const RainCoverSample* q = Find(x, z);
        return q != nullptr && PlanarWith(own, *q);
    };

    bool all5 = true;
    for (int dz = -2; dz <= 2 && all5; ++dz)
        for (int dx = -2; dx <= 2; ++dx)
            if ((dx != 0 || dz != 0) && !planar(ix + dx, iz + dz)) { all5 = false; break; }
    if (all5)
        return 0.5f;

    bool all3 = true;
    for (int dz = -1; dz <= 1 && all3; ++dz)
        for (int dx = -1; dx <= 1; ++dx)
            if ((dx != 0 || dz != 0) && !planar(ix + dx, iz + dz)) { all3 = false; break; }
    if (all3)
        return 0.25f;

    if (planar(ix + 1, iz) && planar(ix - 1, iz) && planar(ix, iz + 1) && planar(ix, iz - 1))
        return 0.1f;
    return 0.0f;
}

bool RainCover::OpenGround(int32_t ix, int32_t iz, int radius, const RainCoverSample*& centre, float& newestKnown) const
{
    centre = Find(ix, iz);
    if (centre == nullptr || !IsSplashCapable(*centre) || !IsGround(centre->surface) || centre->normal.y < 0.97f)
        return false;
    newestKnown = centre->knownAt;
    for (int dx = -radius; dx <= radius; ++dx)
        for (int dz = -radius; dz <= radius; ++dz)
        {
            const RainCoverSample* q = Find(ix + dx, iz + dz);
            if (q == nullptr || !IsSplashCapable(*q) || !IsGround(q->surface) || !PlanarWith(*centre, *q)
                || EdgeSamples(ix + dx, iz + dz) != nullptr)
                return false;
            newestKnown = std::max(newestKnown, q->knownAt);
        }
    return true;
}

bool RainCover::OpenGroundCoarse(int32_t ix, int32_t iz, int sideX, int sideZ, const RainCoverSample*& centre,
                                 float& newestKnown) const
{
    centre = FindCoarse(ix, iz);
    if (centre == nullptr || !IsSplashCapable(*centre) || !IsGround(centre->surface) || centre->normal.y < 0.97f)
        return false;
    newestKnown = centre->knownAt;
    for (const glm::ivec2 side : { glm::ivec2(sideX, 0), glm::ivec2(0, sideZ), glm::ivec2(sideX, sideZ) })
    {
        const RainCoverSample* q = FindCoarse(ix + side.x, iz + side.y);
        if (q == nullptr || !IsSplashCapable(*q) || !IsGround(q->surface) || !PlanarWith(*centre, *q))
            return false;
        newestKnown = std::max(newestKnown, q->knownAt);
    }
    return true;
}

const RainEdgeSamples* RainCover::EdgeSamples(int32_t ix, int32_t iz) const
{
    if (!hasEdge[SlotOf(ix, iz)])
        return nullptr;
    const auto it = edgeSamples.find(CellKey(ix, iz));
    return it == edgeSamples.end() ? nullptr : &it->second;
}

int RainCover::EdgeQuadrant(int32_t ix, int32_t iz, const glm::vec2& h)
{
    const glm::vec2 centre((static_cast<float>(ix) + 0.5f) * RainCover::CELL,
                           (static_cast<float>(iz) + 0.5f) * RainCover::CELL);
    return (h.x >= centre.x ? 1 : 0) | (h.y >= centre.y ? 2 : 0);
}

float RainCover::SubFreeRadius(int32_t ix, int32_t iz, int quadrant) const
{
    const RainEdgeSamples* edge = EdgeSamples(ix, iz);
    if (edge == nullptr)
        return 0.0f;

    const RainCoverSample& own = edge->sub[quadrant];
    if (!(own.flags & RC_HIT) || (own.flags & (RC_STEEP | RC_CEILING)))
        return 0.0f;

    // The two sub-samples sharing a side with this quadrant: both planar gives the full 0.12 m, one half of it.
    int planar = 0;
    if (PlanarWith(own, edge->sub[quadrant ^ 1]))
        ++planar;
    if (PlanarWith(own, edge->sub[quadrant ^ 2]))
        ++planar;
    return planar == 2 ? 0.12f : (planar == 1 ? 0.06f : 0.0f);
}

glm::vec2 RainCover::ClampEdgeOffset(int32_t ix, int32_t iz, int quadrant, const glm::vec2& o) const
{
    const RainEdgeSamples* edge = EdgeSamples(ix, iz);
    if (edge == nullptr)
        return o;

    // A quadrant's two outer sides face the cell boundary (bit 0 = +x half, bit 1 = +z half).
    const float sx = (quadrant & 1) ? 1.0f : -1.0f;
    const float sz = (quadrant & 2) ? 1.0f : -1.0f;
    glm::vec2 r = o;
    if (r.x * sx > 0.0f && !NeighbourPlanar(ix + static_cast<int>(sx), iz, edge->sub[quadrant]))
        r.x = 0.0f;
    if (r.y * sz > 0.0f && !NeighbourPlanar(ix, iz + static_cast<int>(sz), edge->sub[quadrant]))
        r.y = 0.0f;
    return r;
}

bool RainCover::NeighbourPlanar(int32_t ix, int32_t iz, const RainCoverSample& p) const
{
    const RainCoverSample* q = Find(ix, iz);
    return q != nullptr && PlanarWith(p, *q);
}

bool RainCover::PlanarWith(const RainCoverSample& p, const RainCoverSample& q)
{
    if (!(q.flags & RC_HIT) || (q.flags & (RC_STEEP | RC_CEILING)))
        return false;
    if (glm::dot(q.normal, p.normal) <= 0.95f)
        return false;
    const float planeY = p.point.y - (p.normal.x * (q.point.x - p.point.x) + p.normal.z * (q.point.z - p.point.z)) / p.normal.y;
    return std::abs(q.point.y - planeY) < 0.03f;
}

bool RainCover::IsEdgeCell(int32_t ix, int32_t iz) const
{
    const RainCoverSample* own = Find(ix, iz);
    if (own == nullptr || !(own->flags & RC_HIT))
        return false;

    // A wall the rain lands on: its sub-samples say where the face ends and what is open below it.
    if (own->flags & RC_STEEP)
        return true;

    // The eight neighbours: one that is open, or lands somewhere else, means this cell stands over an edge - a
    // surface narrower than a cell, a step, or the side of a wall (RAIN_DESIGN.md 8.2 "Edge refinement").
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dz == 0)
                continue;
            const RainCoverSample* q = Find(ix + dx, iz + dz);
            if (q == nullptr)
                continue;   // unknown: nothing to compare against yet
            if (!(q->flags & RC_HIT) || std::abs(q->landY - own->landY) > kEdgeStep)
                return true;
        }
    return false;
}

// A cell that became known or changed: its neighbours' edges and free radii depend on it.
void RainCover::Changed(int32_t ix, int32_t iz)
{
    for (int dx = -2; dx <= 2; ++dx)
        for (int dz = -2; dz <= 2; ++dz)
        {
            const size_t slot = SlotOf(ix + dx, iz + dz);
            freeRadii[slot] = -1.0f;
            if (std::abs(dx) <= 1 && std::abs(dz) <= 1 && !edgeQueued[slot])
            {
                edgeQueued[slot] = true;
                edgeQueue.push_back(glm::ivec2(ix + dx, iz + dz));
            }
        }
}

// The sub-samples of the edge cells among those that changed.
void RainCover::FillEdges(int32_t cx, int32_t cz, double now, Clock::time_point deadline)
{
    const int32_t half = N / 2;
    for (int i = 0; !edgeQueue.empty(); ++i)
    {
        if (tracesLastFrame >= maxTracesPerFrame || (i % 32 == 31 && Clock::now() >= deadline))
            return;
        const glm::ivec2 cell = edgeQueue.front();
        edgeQueue.pop_front();
        edgeQueued[SlotOf(cell.x, cell.y)] = false;
        if (std::abs(cell.x - cx) > half || std::abs(cell.y - cz) > half || !IsEdgeCell(cell.x, cell.y))
            continue;
        const auto have = edgeSamples.find(CellKey(cell.x, cell.y));
        if (have != edgeSamples.end() && have->second.isStatic)
            continue;
        FillEdgeSamples(cell.x, cell.y, curTraceTop, curTraceBottom, now, tracesLastFrame);
        if (!edgeSamples[CellKey(cell.x, cell.y)].isStatic)
            movableEdges.push_back(cell);
    }
}

void RainCover::FillEdgeSamples(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces)
{
    RainEdgeSamples edge;
    edge.isStatic = true;

    // Quadrant centres: the cell centre +- a quarter cell in x and z.
    const glm::vec2 centre((static_cast<float>(ix) + 0.5f) * RainCover::CELL,
                           (static_cast<float>(iz) + 0.5f) * RainCover::CELL);
    const float q = RainCover::CELL * 0.25f;
    for (int k = 0; k < RainEdgeSamples::COUNT; ++k)
    {
        TraceSample(ix, iz, centre + glm::vec2((k & 1) ? q : -q, (k & 2) ? q : -q), traceTop, traceBottom, now,
                    edge.sub[k], traces);
        edge.isStatic = edge.isStatic && (edge.sub[k].flags & RC_STATIC) != 0;
    }

    edge.retraceAt = static_cast<float>(now) + 0.5f;
    edgeSamples[CellKey(ix, iz)] = edge;
    hasEdge[SlotOf(ix, iz)] = true;
}

void RainCover::PruneEdgeSamples(int32_t cx, int32_t cz)
{
    const int32_t half = RainCover::N / 2;
    for (auto it = edgeSamples.begin(); it != edgeSamples.end();)
    {
        // The key packs the absolute cell: high 32 bits ix, low 32 bits iz.
        const int32_t ix = static_cast<int32_t>(it->first >> 32);
        const int32_t iz = static_cast<int32_t>(it->first & 0xffffffffu);
        if (std::abs(ix - cx) > half || std::abs(iz - cz) > half)
            it = edgeSamples.erase(it);
        else
            ++it;
    }
}

bool RainCover::IsSplashCapable(const RainCoverSample& s)
{
    return (s.flags & RC_KNOWN) && (s.flags & RC_HIT) && (s.flags & RC_STATIC)
        && !(s.flags & RC_STEEP) && !(s.flags & RC_CEILING) && s.surface != RS_NONE;
}

int RainCover::KnownCount() const
{
    int count = 0;
    for (const auto& row : slots)
        for (const auto& s : row)
            if (s.flags & RC_KNOWN)
                ++count;
    return count;
}

int RainCover::TracesLastFrame() const { return tracesLastFrame; }

int RainCover::MidTracesLastFrame() const { return midTracesLastFrame; }

int RainCover::CoarseTracesLastFrame() const { return coarseTracesLastFrame; }

bool RainCover::NeedsTrace(const RainCoverSample& slot, int32_t ix, int32_t iz, double now) const
{
    // A torus slot still holding a cell from an earlier camera position is as good as empty.
    if (!(slot.flags & RC_KNOWN) || slot.ix != ix || slot.iz != iz)
        return true;
    return !(slot.flags & RC_STATIC) && now >= static_cast<double>(slot.retraceAt);
}

void RainCover::FillCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces)
{
    const size_t at = SlotOf(ix, iz);
    RainCoverSample& slot = slots[0][at];
    const uint64_t key = CellKey(ix, iz);
    if (SlotUnknown(slot, ix, iz))
        hasEdge[at] = edgeSamples.find(key) != edgeSamples.end();

    // Static samples are cached for the level's lifetime: filling a slot looks there first.
    auto cached = staticCache.find(key);
    if (cached != staticCache.end())
    {
        slot = cached->second;
        slot.knownAt = KnownStamp();   // known in this slot now: the emitters fade it in
        Changed(ix, iz);
        return;
    }

    // One jittered sample per cell, stable across frames.
    const uint32_t cell = RainHash::Cell(ix, iz);
    const glm::vec2 j(0.1f + 0.8f * RainHash::U01(RainHash::Hash(cell, 11)),
                      0.1f + 0.8f * RainHash::U01(RainHash::Hash(cell, 12)));
    const glm::vec2 h = (glm::vec2(static_cast<float>(ix), static_cast<float>(iz)) + j) * CELL;

    const RainCoverSample prev = slot;
    TraceSample(ix, iz, h, traceTop, traceBottom, now, slot, traces);
    const bool settled = CellSettled(prev, slot, ix, iz);
    slot.knownAt = settled ? prev.knownAt : KnownStamp();
    if (!settled)
        Changed(ix, iz);
    if (slot.flags & RC_STATIC)
        staticCache[key] = slot;
    else if (SlotUnknown(prev, ix, iz) || (prev.flags & RC_STATIC))
        movable.push_back(glm::ivec2(ix, iz));
}

// The mid cascade: nearest first within the 64 x 64 torus, at most maxCells traces.
void RainCover::FillMidPass(const glm::vec2& camH, double now, int maxCells, Clock::time_point deadline)
{
    const int32_t cx = static_cast<int32_t>(std::floor(camH.x / MID_CELL));
    const int32_t cz = static_cast<int32_t>(std::floor(camH.y / MID_CELL));
    int fills = 0;
    bool unkSeen = false;
    float unkDist = 0.0f;
    for (const glm::ivec2& off : MidOffsets())
    {
        // Past the deadline only after some cells, so a spent budget never reads as "all known".
        if (fills >= maxCells || (fills > 0 && fills % 8 == 0 && Clock::now() >= deadline))
            break;   // budget ran out: the first unknown seen before filling bounds the region (conservative)
        const int32_t ix = cx + off.x;
        const int32_t iz = cz + off.y;
        RainCoverSample& slot = midSlots[PosMod(ix, RainCover::MID_N)][PosMod(iz, RainCover::MID_N)];
        if (!unkSeen && SlotUnknown(slot, ix, iz))
        {
            unkSeen = true;
            unkDist = std::sqrt(static_cast<float>(off.x * off.x + off.y * off.y)) * RainCover::MID_CELL;
        }
        if (!NeedsTrace(slot, ix, iz, now))
            continue;
        FillMidCell(ix, iz, curTraceTop, curTraceBottom, now, tracesLastFrame);
        ++fills;
    }
    midKnownR = unkSeen ? unkDist : (RainCover::MID_N * 0.5f - 1.0f) * RainCover::MID_CELL;
}

void RainCover::FillMidCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces)
{
    RainCoverSample& slot = midSlots[PosMod(ix, RainCover::MID_N)][PosMod(iz, RainCover::MID_N)];
    const uint64_t key = CellKey(ix, iz);

    // Static samples are cached for the level's lifetime, like the fine cascade.
    auto cached = midStaticCache.find(key);
    if (cached != midStaticCache.end())
    {
        slot = cached->second;
        slot.knownAt = KnownStamp();
        ++smallVersion;
        return;
    }

    // One jittered sample per cell, stable across frames; salts 21/22 keep it apart from the fine cascade's.
    const uint32_t cell = RainHash::Cell(ix, iz);
    const glm::vec2 j(0.1f + 0.8f * RainHash::U01(RainHash::Hash(cell, 21)),
                      0.1f + 0.8f * RainHash::U01(RainHash::Hash(cell, 22)));
    const glm::vec2 h = (glm::vec2(static_cast<float>(ix), static_cast<float>(iz)) + j) * MID_CELL;

    const RainCoverSample prev = slot;
    TraceSample(ix, iz, h, traceTop, traceBottom, now, slot, traces);
    slot.knownAt = CellSettled(prev, slot, ix, iz) ? prev.knownAt : KnownStamp();
    ++smallVersion;
    if (slot.flags & RC_STATIC)
        midStaticCache[key] = slot;
}

// The coarse cascade: nearest first within the 64 x 64 torus, at most kCoarseTracesPerFrame cells per frame.
void RainCover::FillCoarsePass(const glm::vec2& camH, double now, int maxCells, Clock::time_point deadline)
{
    const int32_t cx = static_cast<int32_t>(std::floor(camH.x / COARSE_CELL));
    const int32_t cz = static_cast<int32_t>(std::floor(camH.y / COARSE_CELL));
    int fills = 0;
    bool unkSeen = false;
    float unkDist = 0.0f;
    for (const glm::ivec2& off : CoarseOffsets())
    {
        // Past the deadline only after some cells, so a spent budget never reads as "all known".
        if (fills >= maxCells || (fills > 0 && fills % 8 == 0 && Clock::now() >= deadline))
            break;   // budget ran out: the first unknown seen before filling bounds the region (conservative)
        const int32_t ix = cx + off.x;
        const int32_t iz = cz + off.y;
        RainCoverSample& slot = coarseSlots[PosMod(ix, RainCover::COARSE_N)][PosMod(iz, RainCover::COARSE_N)];
        if (!unkSeen && SlotUnknown(slot, ix, iz))
        {
            unkSeen = true;
            unkDist = std::sqrt(static_cast<float>(off.x * off.x + off.y * off.y)) * RainCover::COARSE_CELL;
        }
        if (!NeedsTrace(slot, ix, iz, now))
            continue;
        FillCoarseCell(ix, iz, curTraceTop, curTraceBottom, now, tracesLastFrame);
        ++fills;
    }
    coarseKnownR = unkSeen ? unkDist : (RainCover::COARSE_N * 0.5f - 1.0f) * RainCover::COARSE_CELL;
}

void RainCover::FillCoarseCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces)
{
    RainCoverSample& slot = coarseSlots[PosMod(ix, RainCover::COARSE_N)][PosMod(iz, RainCover::COARSE_N)];
    const uint64_t key = CellKey(ix, iz);

    // Static samples are cached for the level's lifetime, like the other cascades.
    auto cached = coarseStaticCache.find(key);
    if (cached != coarseStaticCache.end())
    {
        slot = cached->second;
        slot.knownAt = KnownStamp();
        ++smallVersion;
        return;
    }

    const RainCoverSample prev = slot;
    TraceCoarseSample(ix, iz, traceTop, traceBottom, now, slot, traces);
    slot.knownAt = CellSettled(prev, slot, ix, iz) ? prev.knownAt : KnownStamp();
    ++smallVersion;
    if (slot.flags & RC_STATIC)
        coarseStaticCache[key] = slot;
}

// One coarse cell, sampled conservatively: a sphere sweep along the rain direction through the cell centre, so
// the highest obstacle inside the cell stops it, then the same upward ceiling check TraceSample runs for the
// fine cells (the level collision is one-sided, a ray going up sees the ceiling's downward-facing side).
void RainCover::TraceCoarseSample(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now,
                                  RainCoverSample& s, int& traces) const
{
    const glm::vec2 h((static_cast<float>(ix) + 0.5f) * COARSE_CELL, (static_cast<float>(iz) + 0.5f) * COARSE_CELL);
    const glm::vec3 start(h.x - slope.x * traceTop, traceTop, h.y - slope.y * traceTop);
    const glm::vec3 end(h.x - slope.x * traceBottom, traceBottom, h.y - slope.y * traceBottom);
    const glm::vec3 dir = glm::normalize(end - start);

    s = RainCoverSample();
    s.ix = ix;
    s.iz = iz;
    s.flags = RC_KNOWN;
    s.landY = traceBottom;

    const uint32_t mask = static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid);
    glm::vec3 traceStart = start;
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const Physics::HitResult hit = Physics::SphereTrace(traceStart, end, kCoarseRadius, static_cast<BodyType>(mask));
        ++traces;
        if (!hit.hasHit)
            break;
        if (IsSkipSurface(hit))
        {
            // Step the sweep start past the sphere, so the skipped surface cannot be re-hit.
            traceStart = hit.position + dir * (2.0f * kCoarseRadius + 0.1f);
            if (glm::dot(traceStart - end, dir) > 0.0f)
                break;   // the sweep start passed the end: nothing left to trace
            continue;
        }
        s.flags |= RC_HIT;
        s.landY = hit.position.y;
        s.point = hit.position;
        s.normal = hit.normal;
        s.surface = SurfaceOf(hit);
        if (hit.hitbody && hit.hitbody->IsStatic())
            s.flags |= RC_STATIC;
        if (s.surface == RS_WATER)
            s.flags |= RC_WATER;
        if (hit.normal.y < 0.7f)
            s.flags |= RC_STEEP;
        break;
    }

    // Upward ceiling check, exactly the one TraceSample runs.
    if (s.flags & RC_HIT)
    {
        glm::vec3 upStart = s.point - dir * 0.05f;   // 5 cm back up the rain path
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            const Physics::HitResult hit = Physics::LineTrace(upStart, start, static_cast<BodyType>(mask));
            ++traces;
            if (!hit.hasHit)
                break;
            if (IsSkipSurface(hit))
            {
                upStart = hit.position - dir * 0.05f;
                continue;
            }
            // Cover hit from below: a ceiling. No curtain here.
            const bool downStatic = (s.flags & RC_STATIC) != 0;
            s.landY = hit.position.y;
            s.point = hit.position;
            s.normal = hit.normal;
            s.surface = SurfaceOf(hit);
            s.flags = RC_KNOWN | RC_HIT | RC_CEILING;
            if (downStatic && hit.hitbody && hit.hitbody->IsStatic())
                s.flags |= RC_STATIC;
            break;
        }
    }

    // Open sky: nothing to re-trace - only hits on bodies that can move need the short timer.
    if (!(s.flags & RC_HIT))
        s.flags |= RC_STATIC;
    if (!(s.flags & RC_STATIC))
        s.retraceAt = static_cast<float>(now) + 0.5f;
}

// One rain-space column: the downward trace, then the upward ceiling check. Used for the main sample of a cell
// and for the four sub-samples of an edge cell, so both see exactly the same surfaces.
void RainCover::TraceSample(int32_t ix, int32_t iz, const glm::vec2& h, float traceTop, float traceBottom, double now,
                            RainCoverSample& s, int& traces) const
{
    const glm::vec3 start(h.x - slope.x * traceTop, traceTop, h.y - slope.y * traceTop);
    const glm::vec3 end(h.x - slope.x * traceBottom, traceBottom, h.y - slope.y * traceBottom);
    const glm::vec3 dir = glm::normalize(end - start);

    s = RainCoverSample();
    s.ix = ix;
    s.iz = iz;
    s.flags = RC_KNOWN;
    s.landY = traceBottom;

    const uint32_t mask = static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid);
    glm::vec3 traceStart = start;
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const Physics::HitResult hit = Physics::LineTrace(traceStart, end, static_cast<BodyType>(mask));
        if (!hit.hasHit)
            break;
        if (IsSkipSurface(hit))
        {
            traceStart = hit.position + dir * 0.05f;
            continue;
        }
        s.flags |= RC_HIT;
        s.landY = hit.position.y;
        s.point = hit.position;
        s.normal = hit.normal;
        s.surface = SurfaceOf(hit);
        if (hit.hitbody && hit.hitbody->IsStatic())
            s.flags |= RC_STATIC;
        if (s.surface == RS_WATER)
            s.flags |= RC_WATER;
        if (hit.normal.y < 0.7f)
            s.flags |= RC_STEEP;
        break;
    }

    // Upward check: the level collision is built from drawn surfaces, which are one-sided, and rays
    // ignore back faces. A ceiling of an enclosed room has no upward-facing side, so the downward
    // trace passes through it; a ray going UP from the landing point hits that ceiling's
    // downward-facing side.
    if (s.flags & RC_HIT)
    {
        glm::vec3 upStart = s.point - dir * 0.05f;   // 5 cm back up the rain path
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            const Physics::HitResult hit = Physics::LineTrace(upStart, start, static_cast<BodyType>(mask));
            ++traces;
            if (!hit.hasHit)
                break;
            if (IsSkipSurface(hit))
            {
                upStart = hit.position - dir * 0.05f;
                continue;
            }
            // Cover hit from below: a ceiling. No splash or splat here.
            const bool downStatic = (s.flags & RC_STATIC) != 0;
            s.landY = hit.position.y;
            s.point = hit.position;
            s.normal = hit.normal;
            s.surface = SurfaceOf(hit);
            s.flags = RC_KNOWN | RC_HIT | RC_CEILING;
            if (downStatic && hit.hitbody && hit.hitbody->IsStatic())
                s.flags |= RC_STATIC;
            break;
        }
    }

    // Open sky: the downward trace found nothing to land on, so there is nothing to re-trace - only hits on
    // bodies that can move need the short timer.
    if (!(s.flags & RC_HIT))
        s.flags |= RC_STATIC;

    // Non-static samples get re-traced on a short timer.
    if (!(s.flags & RC_STATIC))
        s.retraceAt = static_cast<float>(now) + 0.5f;

    ++traces;
}

bool RainCover::IsSkipSurface(const Physics::HitResult& hit)
{
    switch (hit.surfaceMaterialType)
    {
    case PhysicsMaterialType::Sky:
    case PhysicsMaterialType::Rope:                 // wires never stop rain
        return true;
    case PhysicsMaterialType::Utility:              // clip / nodraw faces: ignore the ones rain could "land" on
        return hit.normal.y > 0.35f;
    default:
        return false;                               // note: Null (UINT64_MAX) is treated as solid and dry
    }
}

uint8_t RainCover::SurfaceOf(const Physics::HitResult& hit)
{
    const uint32_t bodyType = static_cast<uint32_t>(Physics::GetBodyType(hit.hitbody));
    if (bodyType & static_cast<uint32_t>(BodyType::Liquid))
        return RS_WATER;

    switch (hit.surfaceMaterialType)
    {
    case PhysicsMaterialType::Metal:
    case PhysicsMaterialType::Glass:
    case PhysicsMaterialType::Mirror:
    case PhysicsMaterialType::Ice:
        return RS_PING;
    case PhysicsMaterialType::MetalGrate:
        return RS_GRATE;
    case PhysicsMaterialType::Water:
    case PhysicsMaterialType::Slime:
        return RS_WATER;
    case PhysicsMaterialType::Foliage:
        return RS_FOLIAGE;
    case PhysicsMaterialType::Dirt:
    case PhysicsMaterialType::Grass:
    case PhysicsMaterialType::Sand:
    case PhysicsMaterialType::Gravel:
    case PhysicsMaterialType::Snow:
    case PhysicsMaterialType::Wood:
        return RS_SOFT;
    case PhysicsMaterialType::Fabric:
    case PhysicsMaterialType::Carpet:
    case PhysicsMaterialType::Paper:
    case PhysicsMaterialType::Cardboard:
    case PhysicsMaterialType::Blood:
    case PhysicsMaterialType::Flesh:
    case PhysicsMaterialType::Lava:
        return RS_NONE;
    default:
        return RS_DRY;      // stone family, tile, plastic, Bone, Unknown, Null...
    }
}
