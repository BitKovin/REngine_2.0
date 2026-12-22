// RainCover - camera-following trace grid in rain space (wind-sheared), landing samples, shelter queries.
// Phase 1: the fine 0.5 m cascade; phase 3a adds the mid 2 m cascade the mid cards are placed on (RAIN_DESIGN.md 11).

#pragma once

#include "RainWeather.h"   // RainHash

#include <glm/glm.hpp>
#include <Physics.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

// Surface classes (stored per sample), copied from the old Rain.cpp.
enum RainSurface : uint8_t
{
    RS_DRY = 0,     // stone family, tile, plastic, unknown...
    RS_PING,        // metal, glass, ice
    RS_WATER,       // water, slime, Liquid bodies
    RS_SOFT,        // dirt, grass, sand, gravel, snow, wood
    RS_NONE,        // cloth, paper, flesh, blood, lava: no splash
    RS_FOLIAGE,     // porous, soft splash
    RS_GRATE        // porous, ping splash
};

enum RainCoverFlags : uint8_t
{
    RC_KNOWN = 1,
    RC_HIT = 2,
    RC_STATIC = 4,
    RC_WATER = 8,
    RC_STEEP = 16,      // normal.y < 0.7
    RC_CEILING = 32     // covered by a surface seen only from below: no splash or splat here
};

struct RainCoverSample
{
    int32_t ix = 0, iz = 0;
    float landY = 0.0f;
    glm::vec3 point = glm::vec3(0.0f);
    glm::vec3 normal = glm::vec3(0.0f);
    uint8_t surface = RS_DRY;
    uint8_t flags = 0;
    float retraceAt = 0.0f;
    float knownAt = 0.0f;      // cover time (s) when the cell became known or last changed (Part D cell fade)
};

// The four sub-samples of one edge cell, at its quadrant centres (RAIN_DESIGN.md 8.2 "Edge refinement").
struct RainEdgeSamples
{
    static constexpr int COUNT = 4;

    RainCoverSample sub[COUNT];
    float retraceAt = 0.0f;   // non-static sub-samples are re-traced on the short timer
    bool isStatic = false;    // every sub-sample static: cached for the level's lifetime
};

class RainCover
{
public:
    static constexpr float CELL = 0.5f;
    static constexpr int   N = 256;   // 128 m window: the fine cascade's known radius covers nearRange + 6 m (Part H)

    // The mid cascade: 2 m cells on a 64 x 64 torus (128 m window), same rain space and slot-ownership rules.
    static constexpr float MID_CELL = 2.0f;
    static constexpr int   MID_N = 64;

    // The coarse cascade: 8 m cells on a 64 x 64 torus (512 m window), the far curtains' cover (RAIN_DESIGN.md 11).
    static constexpr float COARSE_CELL = 8.0f;
    static constexpr int   COARSE_N = 64;

    // Two neighbouring cells whose landing heights differ by more than this are two levels in one cell.
    static constexpr float kEdgeStep = 0.1f;

    // A card-open mid cell and its 4 neighbours must all land within this spread (m) of each other.
    static constexpr float kMidCardStep = 1.5f;

    // A curtain-open coarse cell and its 4 neighbours must all land within this spread (m) of each other.
    static constexpr float kCoarseCurtainStep = 4.0f;

    // Rebase check, then fill cells within the budget. now = rain time (s).
    void Update(const glm::vec3& camPos, const glm::vec3& camForward, glm::vec2 desiredSlope, float traceTop, float traceBottom,
                double now);

    glm::vec2 Slope() const;                       // the slope the grid was traced with
    glm::vec2 ToRainSpace(const glm::vec3& p) const;   // h(p) = p.xz + s * p.y
    const RainCoverSample* Find(int32_t ix, int32_t iz) const;   // nullptr = unknown
    const RainCoverSample* FindMid(int32_t ix, int32_t iz) const;   // mid cascade, nullptr = unknown
    bool MidCardOpen(int32_t ix, int32_t iz) const;   // known hit, not steep/ceiling, and the 4 neighbours land within kMidCardStep
    const RainCoverSample* FindCoarse(int32_t ix, int32_t iz) const;   // coarse cascade, nullptr = unknown
    bool CoarseCurtainOpen(int32_t ix, int32_t iz) const;   // known hit, not steep/ceiling, and the 4 neighbours land within kCoarseCurtainStep
    bool  IsSheltered(const glm::vec3& p) const;   // unknown -> true; else Hit && landY > p.y + 0.05
    float FreeRadius(int32_t ix, int32_t iz) const;   // splash spread radius (m), computed on demand (RAIN_DESIGN.md 8)
    // True when all cells within `radius` cells of (ix, iz) are known, static, hard, level ground on the centre
    // sample's plane with no edge among them: a far splash patch may stand there. newestKnown = the latest knownAt.
    bool OpenGround(int32_t ix, int32_t iz, int radius, const RainCoverSample*& centre, float& newestKnown) const;
    const RainEdgeSamples* EdgeSamples(int32_t ix, int32_t iz) const;   // nullptr = not an edge cell or not traced yet
    float SubFreeRadius(int32_t ix, int32_t iz, int quadrant) const;    // spread radius of one edge sub-sample (m)
    static int EdgeQuadrant(int32_t ix, int32_t iz, const glm::vec2& h);   // quadrant of a rain-space point in the cell
    // An offset toward the cell's outer side survives only where the cell neighbour across that side is a known
    // hit on the sub-sample's plane; otherwise that axis is clamped to 0, so a splash cannot hang over the edge.
    glm::vec2 ClampEdgeOffset(int32_t ix, int32_t iz, int quadrant, const glm::vec2& o) const;
    static uint64_t CellKey(int32_t ix, int32_t iz);   // packed cell id, keys per-frame caches
    static bool IsSplashCapable(const RainCoverSample& s);   // known, hit, static, not steep/ceiling, surface != RS_NONE
    static bool IsHard(uint8_t surface) { return surface == RS_DRY || surface == RS_PING || surface == RS_GRATE; }
    float OutdoorFactor() const;                   // smoothed open-sky fraction around the camera

    // stats for the menu
    int KnownCount() const;
    int MidKnownCount() const;
    int CoarseKnownCount() const;
    // Cover time (s): advances with real frames even while the rain time is frozen, so the cell fades never
    // stall. The emitters fade a cell's rain in over kCellFade s from its knownAt (Part D).
    float CoverTime() const { return coverTime; }
    static constexpr float kCellFade = 0.6f;
    // Radius (m) of the region each cascade already knows: the distance to the nearest slot that is not a
    // known cell of this cascade, over the distance-sorted fill order. Bands draw only inside it minus a
    // margin, so new cells become known beyond the drawn range (Part D cover margins).
    // The torus slots of the mid and coarse cascades as they are, for the layer shader's cover textures.
    const RainCoverSample& MidSlot(int x, int z) const { return midSlots[x][z]; }
    const RainCoverSample& CoarseSlot(int x, int z) const { return coarseSlots[x][z]; }
    float FineKnownRadius() const { return fineKnownR; }
    float MidKnownRadius() const { return midKnownR; }
    float CoarseKnownRadius() const { return coarseKnownR; }
    int TracesLastFrame() const;
    int MidTracesLastFrame() const;   // mid cell traces run this frame
    int CoarseTracesLastFrame() const;   // coarse cell traces run this frame
    int Rebases() const;

    int maxTracesPerFrame = 1500;
    float maxTraceMs = 2.0f;

    // Copied from the old Rain.cpp surface rules.
    static bool IsSkipSurface(const Physics::HitResult& hit);
    static uint8_t SurfaceOf(const Physics::HitResult& hit);

private:
    // Mid cascade fill budget: at most this many mid cell traces per frame (RAIN_DESIGN.md 11, phase 3a).
    static constexpr int kMidTracesPerFrame = 48;

    // Coarse cascade fill budget and the conservative sample radius: one sphere sweep per 8 m cell (phase 3b).
    static constexpr int   kCoarseTracesPerFrame = 16;
    static constexpr float kCoarseRadius = 3.5f;

    void Clear();
    void FillCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces);
    void FillMidPass(int32_t cx, int32_t cz, double now, int& traces);   // nearest first, kMidTracesPerFrame budget
    void FillMidCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces);
    void FillCoarsePass(int32_t cx, int32_t cz, double now, int& traces);   // nearest first, kCoarseTracesPerFrame budget
    void FillCoarseCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces);
    void TraceCoarseSample(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now,
                           RainCoverSample& out, int& traces) const;   // conservative sphere sweep + ceiling check
    bool NeedsTrace(const RainCoverSample& slot, int32_t ix, int32_t iz, double now) const;   // also when the slot holds another cell
    void TraceSample(int32_t ix, int32_t iz, const glm::vec2& h, float traceTop, float traceBottom, double now,
                     RainCoverSample& out, int& traces) const;   // one column: the down trace and the ceiling check
    void FillEdgePass(int32_t cx, int32_t cz, double now, int& traces);   // sub-samples of the cells touched this frame
    void FillEdgeSamples(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces);
    void PruneEdgeSamples(int32_t cx, int32_t cz);   // drop the edge samples of cells that left the torus window
    bool IsEdgeCell(int32_t ix, int32_t iz) const;
    bool NeighbourPlanar(int32_t ix, int32_t iz, const RainCoverSample& p) const;   // known hit on p's plane
    static bool PlanarWith(const RainCoverSample& p, const RainCoverSample& q);   // q lies on p's plane

    glm::vec2 slope = glm::vec2(0.0f);
    float curTraceTop = 0.0f, curTraceBottom = 0.0f;
    bool hasTraceRange = false;

    // Torus of N x N slots around the camera cell; each slot keeps the absolute ix, iz it holds.
    RainCoverSample slots[N][N];

    // Static samples are cached for the level's lifetime, so returning to a place costs no traces.
    std::unordered_map<uint64_t, RainCoverSample> staticCache;

    // The mid cascade: its own torus, static cache and distance-sorted fill order.
    RainCoverSample midSlots[MID_N][MID_N];
    std::unordered_map<uint64_t, RainCoverSample> midStaticCache;
    std::vector<glm::ivec2> midOffsets;
    int midTracesLastFrame = 0;

    // The coarse cascade: same layout as the mid one.
    RainCoverSample coarseSlots[COARSE_N][COARSE_N];
    std::unordered_map<uint64_t, RainCoverSample> coarseStaticCache;
    std::vector<glm::ivec2> coarseOffsets;
    int coarseTracesLastFrame = 0;

    // Edge sub-samples per absolute cell; entries of cells that left the torus window are erased.
    std::unordered_map<uint64_t, RainEdgeSamples> edgeSamples;

    // Fill order: every (dx, dz) inside the torus radius, sorted by distance.
    std::vector<glm::ivec2> offsets;

    int rebaseCount = 0;
    int tracesLastFrame = 0;
    double coverTime = 0.0;
    float fineKnownR = 0.0f, midKnownR = 0.0f, coarseKnownR = 0.0f;
    float outdoor = 1.0f;
    double lastNow = 0.0;
    bool hasLastNow = false;
};
