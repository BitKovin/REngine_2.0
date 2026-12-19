// RainCover - camera-following trace grid in rain space (wind-sheared), landing samples, shelter queries.
// Phase 1: the fine 0.5 m cascade only (RAIN_DESIGN.md 11).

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
};

class RainCover
{
public:
    static constexpr float CELL = 0.5f;
    static constexpr int   N = 96;

    // Rebase check, then fill cells within the budget. now = rain time (s).
    void Update(const glm::vec3& camPos, const glm::vec3& camForward, glm::vec2 desiredSlope, float traceTop, float traceBottom,
                double now);

    glm::vec2 Slope() const;                       // the slope the grid was traced with
    glm::vec2 ToRainSpace(const glm::vec3& p) const;   // h(p) = p.xz + s * p.y
    const RainCoverSample* Find(int32_t ix, int32_t iz) const;   // nullptr = unknown
    bool  IsSheltered(const glm::vec3& p) const;   // unknown -> true; else Hit && landY > p.y + 0.05
    float OutdoorFactor() const;                   // smoothed open-sky fraction around the camera

    // stats for the menu
    int KnownCount() const;
    int TracesLastFrame() const;
    int Rebases() const;

    int maxTracesPerFrame = 1500;
    float maxTraceMs = 2.0f;

    // Copied from the old Rain.cpp surface rules.
    static bool IsSkipSurface(const Physics::HitResult& hit);
    static uint8_t SurfaceOf(const Physics::HitResult& hit);

private:
    void Clear();
    void FillCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces);
    bool NeedsTrace(const RainCoverSample& slot, int32_t ix, int32_t iz, double now) const;   // also when the slot holds another cell

    glm::vec2 slope = glm::vec2(0.0f);
    float curTraceTop = 0.0f, curTraceBottom = 0.0f;
    bool hasTraceRange = false;

    // Torus of N x N slots around the camera cell; each slot keeps the absolute ix, iz it holds.
    RainCoverSample slots[N][N];

    // Static samples are cached for the level's lifetime, so returning to a place costs no traces.
    std::unordered_map<uint64_t, RainCoverSample> staticCache;

    // Fill order: every (dx, dz) inside the torus radius, sorted by distance.
    std::vector<glm::ivec2> offsets;

    int rebaseCount = 0;
    int tracesLastFrame = 0;
    float outdoor = 1.0f;
    double lastNow = 0.0;
    bool hasLastNow = false;
};
