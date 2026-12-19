#include "RainCover.h"

#include <Level.hpp>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    inline int32_t PosMod(int32_t a, int32_t m) { return ((a % m) + m) % m; }

    inline uint64_t PackKey(int32_t ix, int32_t iz)
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(ix)) << 32) | static_cast<uint32_t>(iz);
    }

    // 3D direction of falling rain for a slope s (metres sideways per metre fallen): (s.x, -1, s.y).
    inline glm::vec3 FallDir(const glm::vec2& s) { return glm::normalize(glm::vec3(s.x, -1.0f, s.y)); }
}

void RainCover::Clear()
{
    for (auto& row : slots)
        for (auto& s : row)
            s = RainCoverSample();
    staticCache.clear();
}

void RainCover::Update(const glm::vec3& camPos, const glm::vec3& camForward, glm::vec2 desiredSlope, float traceTop, float traceBottom,
                       double now)
{
    if (offsets.empty())
    {
        // Built once: every (dx, dz) with dx*dx + dz*dz <= (N/2 - 1)^2, sorted by distance.
        const float r = RainCover::N * 0.5f - 1.0f;
        std::vector<std::pair<float, glm::ivec2>> dist;
        for (int dx = -RainCover::N / 2 + 1; dx < RainCover::N / 2; ++dx)
            for (int dz = -RainCover::N / 2 + 1; dz < RainCover::N / 2; ++dz)
            {
                const float d = static_cast<float>(dx * dx + dz * dz);
                if (d <= r * r)
                    dist.push_back({ d, glm::ivec2(dx, dz) });
            }
        std::sort(dist.begin(), dist.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& e : dist)
            offsets.push_back(e.second);
    }

    // Rebase: trace range changed, or the rain direction drifted more than 4 degrees.
    if (!hasTraceRange)
    {
        slope = desiredSlope;
        curTraceTop = traceTop;
        curTraceBottom = traceBottom;
        hasTraceRange = true;
        Clear();
        ++rebaseCount;
    }
    else if (traceTop != curTraceTop || traceBottom != curTraceBottom
             || glm::dot(FallDir(slope), FallDir(desiredSlope)) < std::cos(glm::radians(4.0f)))
    {
        slope = desiredSlope;
        curTraceTop = traceTop;
        curTraceBottom = traceBottom;
        Clear();
        ++rebaseCount;
    }

    tracesLastFrame = 0;

    const glm::vec2 camH = ToRainSpace(camPos);
    const int32_t cx = static_cast<int32_t>(std::floor(camH.x / CELL));
    const int32_t cz = static_cast<int32_t>(std::floor(camH.y / CELL));

    // View cone: horizontal angle between camForward.xz and the cell centre direction below 60 degrees, or distance below 3 m.
    const glm::vec2 fwd = glm::normalize(glm::vec2(camForward.x, camForward.z));
    const float coneCos = std::cos(glm::radians(60.0f));

    const auto needsAndFill = [&](bool inConeOnly)
    {
        if (tracesLastFrame >= maxTracesPerFrame)
            return;
        const auto start = std::chrono::steady_clock::now();
        int sinceCheck = 0;
        for (const glm::ivec2& off : offsets)
        {
            const int32_t ix = cx + off.x;
            const int32_t iz = cz + off.y;
            RainCoverSample& slot = slots[PosMod(ix, RainCover::N)][PosMod(iz, RainCover::N)];

            if (!NeedsTrace(slot, ix, iz, now))
                continue;

            if (inConeOnly)
            {
                // Cell centre in rain space, converted back to world XZ at camera height for the direction test.
                const glm::vec2 centreH((static_cast<float>(ix) + 0.5f) * CELL, (static_cast<float>(iz) + 0.5f) * CELL);
                const glm::vec2 toCell = centreH - camH;
                const float len = glm::length(toCell);
                const bool close = len < 3.0f;
                const bool inCone = len > 1e-4f && glm::dot(glm::vec2(toCell.x, toCell.y) / len, fwd) > coneCos;
                if (!close && !inCone)
                    continue;
            }

            FillCell(ix, iz, curTraceTop, curTraceBottom, now, tracesLastFrame);
            ++sinceCheck;
            if (tracesLastFrame >= maxTracesPerFrame)
                break;
            if (sinceCheck >= 32)
            {
                sinceCheck = 0;
                const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
                if (ms >= maxTraceMs)
                    break;
            }
        }
    };

    needsAndFill(true);    // pass 1: view cone first
    needsAndFill(false);   // pass 2: everything else in the window

    // Outdoor factor: open-sky fraction over cells within 3 m of the camera cell, smoothed.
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
        const float target = known > 0 ? static_cast<float>(open) / static_cast<float>(known) : 0.0f;
        const float dt = hasLastNow ? static_cast<float>(std::max(0.0, now - lastNow)) : 0.0f;
        outdoor += (target - outdoor) * std::min(1.0f, dt / 0.5f);
    }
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
    const RainCoverSample& s = slots[PosMod(ix, RainCover::N)][PosMod(iz, RainCover::N)];
    if (!(s.flags & RC_KNOWN) || s.ix != ix || s.iz != iz)
        return nullptr;   // slot holds another cell: unknown
    return &s;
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

int RainCover::Rebases() const { return rebaseCount; }

bool RainCover::NeedsTrace(const RainCoverSample& slot, int32_t ix, int32_t iz, double now) const
{
    // A torus slot still holding a cell from an earlier camera position is as good as empty.
    if (!(slot.flags & RC_KNOWN) || slot.ix != ix || slot.iz != iz)
        return true;
    return !(slot.flags & RC_STATIC) && now >= static_cast<double>(slot.retraceAt);
}

void RainCover::FillCell(int32_t ix, int32_t iz, float traceTop, float traceBottom, double now, int& traces)
{
    RainCoverSample& slot = slots[PosMod(ix, RainCover::N)][PosMod(iz, RainCover::N)];
    const uint64_t key = PackKey(ix, iz);

    // Static samples are cached for the level's lifetime: filling a slot looks there first.
    auto cached = staticCache.find(key);
    if (cached != staticCache.end())
    {
        slot = cached->second;
        return;
    }

    // One jittered sample per cell, stable across frames.
    const uint32_t cell = RainHash::Cell(ix, iz);
    const glm::vec2 j(0.1f + 0.8f * RainHash::U01(RainHash::Hash(cell, 11)),
                      0.1f + 0.8f * RainHash::U01(RainHash::Hash(cell, 12)));
    const glm::vec2 h = (glm::vec2(static_cast<float>(ix), static_cast<float>(iz)) + j) * CELL;
    const glm::vec3 start(h.x - slope.x * traceTop, traceTop, h.y - slope.y * traceTop);
    const glm::vec3 end(h.x - slope.x * traceBottom, traceBottom, h.y - slope.y * traceBottom);
    const glm::vec3 dir = glm::normalize(end - start);

    RainCoverSample s;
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

    // Non-static samples get re-traced on a short timer.
    if (!(s.flags & RC_STATIC))
        s.retraceAt = static_cast<float>(now) + 0.5f;

    slot = s;
    if (s.flags & RC_STATIC)
        staticCache[key] = s;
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
