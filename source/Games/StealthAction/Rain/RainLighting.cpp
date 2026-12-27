#include "RainLighting.h"
#include "FogManager.h"

#include <Level.hpp>
#include <BSP/Quake3Bsp.h>

#include <cmath>
#include <algorithm>
#include <thread>

namespace
{
    // 21 bits per axis: indices out to +/- one million, far beyond any level.
    uint64_t PackKey(const glm::ivec3& c)
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(c.x) & 0x1FFFFFu) << 42)
             | (static_cast<uint64_t>(static_cast<uint32_t>(c.y) & 0x1FFFFFu) << 21)
             | (static_cast<uint64_t>(static_cast<uint32_t>(c.z) & 0x1FFFFFu));
    }

    // A node with any other light style than the constant one changes with the level clock.
    bool IsAnimated(const CQuake3BSP& bsp, int node)
    {
        const tBSPLightvolRBSP vol = bsp.GetLightVolRBSP(node);
        for (int s = 0; s < BSP_MAX_LIGHTMAP_STYLES; ++s)
            if (vol.styles[s] != LS_NORMAL && vol.styles[s] != LS_NONE)
                return true;
        return false;
    }

    // Held for well under a microsecond, so waiting is cheaper than sleeping.
    class SpinGuard
    {
    public:
        explicit SpinGuard(std::atomic_flag& flag) : flag(flag)
        {
            while (flag.test_and_set(std::memory_order_acquire))
                std::this_thread::yield();
        }
        ~SpinGuard() { flag.clear(std::memory_order_release); }
        SpinGuard(const SpinGuard&) = delete;
        SpinGuard& operator=(const SpinGuard&) = delete;

    private:
        std::atomic_flag& flag;
    };

    // Engine space (Y up, world units) to BSP grid space (Z up, BSP units).
    glm::vec3 ToGridSpace(const glm::vec3& pos)
    {
        const glm::vec3 p = pos * MAP_SCALE;
        return glm::vec3(p.x, -p.z, p.y);
    }
}

float RainLighting::PhaseHG(float cosT, float g)
{
    const float d = 1.0f + g * g - 2.0f * g * cosT;
    return (1.0f - g * g) / (d * std::sqrt(d));
}

uint64_t RainLightCache::CellKey(const glm::vec3& p)
{
    return PackKey(glm::ivec3(glm::floor(p / CELL)));
}

void RainLightCache::Clear()
{
    cells.clear();
    animatedNodes.clear();
    ++frame;
    ReadGrid();
    const uint32_t level = static_cast<uint32_t>(Level::CurrentLevelChangeId);
    if (level != gridLevel || constantNodes.size() > kMaxConstantNodes)
    {
        constantNodes.clear();
        table.assign(table.size(), GridCell());
        gridLevel = level;
    }
}

// As CQuake3BSP::GetLightvolColorPoint lays the grid out.
void RainLightCache::ReadGrid()
{
    if (Level::Current == nullptr)
        return;
    const CQuake3BSP& bsp = Level::Current->BspData;
    grid.size = CQuake3BSP::lightVolGridSize;
    grid.mins = bsp.originalMins;
    grid.dims = glm::ivec3(glm::floor(bsp.originalMaxs / grid.size) - glm::ceil(bsp.originalMins / grid.size)) + 1;
    if (bsp.m_isRBSP2)
    {
        grid.mins = bsp.m_gridOrigin;
        grid.dims = bsp.m_gridDims;
    }
}

void RainLightCache::FillCell(GridCell& cell, const glm::ivec3& n)
{
    const std::lock_guard<std::mutex> lock(nodesMutex);
    CQuake3BSP& bsp = Level::Current->BspData;
    cell.frame = frame;
    cell.animated = false;
    for (int i = 0; i < 8; ++i)
    {
        const glm::ivec3 at = glm::clamp(n + glm::ivec3(i & 1, (i >> 1) & 1, i >> 2), glm::ivec3(0), grid.dims - 1);
        const uint64_t key = PackKey(at);
        if (auto kept = constantNodes.find(key); kept != constantNodes.end())
        {
            cell.corner[i] = kept->second;
            continue;
        }
        const bool animated = IsAnimated(bsp, (at.z * grid.dims.y + at.y) * grid.dims.x + at.x);
        cell.animated |= animated;
        if (auto live = animatedNodes.find(key); live != animatedNodes.end())
        {
            cell.corner[i] = live->second;
            continue;
        }
        // The engine's answer at a node is that node's own value (the blend is continuous there).
        const glm::vec3 q = grid.mins + glm::vec3(at) * grid.size;
        const LightVolPointData v = bsp.GetLightvolColorPoint(glm::vec3(q.x, q.z, -q.y));
        cell.corner[i] = RainLightSample{ v.ambientColor, v.directColor, v.direction };
        (animated ? animatedNodes : constantNodes).emplace(key, cell.corner[i]);
    }
}

RainLightSample RainLightCache::Interpolated(const glm::vec3& pos)
{
    // A level without a light volume is lit from its lightmaps: there is no grid to blend.
    if (Level::Current == nullptr || Level::Current->BspData.lightVolIndices.empty())
        return RainLighting::SampleDirect(pos);

    glm::vec3 f = (ToGridSpace(pos) - grid.mins) / grid.size;
    // floor() without the library calls: this runs for every drop in view.
    glm::ivec3 n = glm::ivec3(f);
    n -= glm::ivec3(glm::lessThan(f, glm::vec3(n)));
    f -= glm::vec3(n);

    const uint64_t key = PackKey(n);
    const size_t at = static_cast<size_t>((key * 0x9E3779B97F4A7C15ull) >> (64 - kTableBits));   // Fibonacci hashing
    const SpinGuard guard(cellLocks[at % cellLocks.size()]);
    GridCell& cell = table[at];
    if (cell.frame == 0 || cell.key != key || (cell.animated && cell.frame != frame))
    {
        cell.key = key;
        FillCell(cell, n);
    }

    const glm::vec3 g = 1.0f - f;
    const float yz[4] = { g.y * g.z, f.y * g.z, g.y * f.z, f.y * f.z };
    const float w[8] = { g.x * yz[0], f.x * yz[0], g.x * yz[1], f.x * yz[1],
                         g.x * yz[2], f.x * yz[2], g.x * yz[3], f.x * yz[3] };
    RainLightSample s;
    float total = 0.0f;
    for (int i = 0; i < 8; ++i)
    {
        s.ambient += cell.corner[i].ambient * w[i];
        s.direct += cell.corner[i].direct * w[i];
        s.direction += cell.corner[i].direction * w[i];
        total += w[i];
    }
    s.ambient /= total;
    s.direct /= total;
    s.direction = glm::normalize(s.direction / total);
    return s;
}

RainLightSample RainLightCache::Get(const glm::vec3& pos)
{
    const uint64_t key = CellKey(pos);
    const std::lock_guard<std::mutex> lock(cellsMutex);
    auto it = cells.find(key);
    if (it != cells.end())
        return it->second;

    RainLightSample& s = cells.emplace(key, RainLightSample()).first->second;
    s = RainLighting::SampleDirect(pos);
    return s;
}

RainLightSample RainLighting::SampleDirect(const glm::vec3& pos)
{
    RainLightSample s;
    if (Level::Current != nullptr)
    {
        const LightVolPointData v = Level::Current->BspData.GetLightvolColorPoint(pos * MAP_SCALE);
        s.ambient = v.ambientColor;
        s.direct = v.directColor;
        s.direction = v.direction;
    }
    return s;
}

glm::vec3 RainLighting::Shade(const RainLightSample& s, const glm::vec3& pos, const glm::vec3& camPos, float g,
                              const RainLightParams& p)
{
    glm::vec3 L = s.direction;
    if (glm::length(L) < 1e-4f)
        L = glm::vec3(0.0f, 1.0f, 0.0f);
    else
        L = glm::normalize(L);
    if (p.flipDirection)
        L = -L;

    const glm::vec3 v = glm::normalize(pos - camPos);
    const float cosT = glm::dot(v, L);   // 1 = looking through the drop toward the light

    glm::vec3 rad = s.ambient * p.kAmbient + s.direct * (p.kBack + p.kForward * PhaseHG(cosT, g));
    // No fireflies: cap per component.
    const glm::vec3 cap = p.glintCap * (s.ambient + s.direct);
    return glm::min(rad, cap);
}

float RainLighting::FogAmount(float dist)
{
    return std::clamp((dist - FogManager::StartDistance) / (FogManager::EndDistance - FogManager::StartDistance),
                      0.0f, 1.0f) * FogManager::Opacity;
}

glm::vec3 RainLighting::ApplyFog(const glm::vec3& rgb, float dist)
{
    return glm::mix(rgb, FogManager::Color, FogAmount(dist));
}
