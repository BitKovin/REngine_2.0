#include "RainLighting.h"
#include "FogManager.h"

#include <Level.hpp>
#include <BSP/Quake3Bsp.h>

#include <cmath>
#include <algorithm>

float RainLighting::PhaseHG(float cosT, float g)
{
    const float d = 1.0f + g * g - 2.0f * g * cosT;
    return (1.0f - g * g) / (d * std::sqrt(d));
}

uint64_t RainLightCache::CellKey(const glm::vec3& p)
{
    // 21 bits per axis: cells out to +/- 524 km, far beyond any level.
    const int32_t cx = static_cast<int32_t>(std::floor(p.x / CELL));
    const int32_t cy = static_cast<int32_t>(std::floor(p.y / CELL));
    const int32_t cz = static_cast<int32_t>(std::floor(p.z / CELL));
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx) & 0x1FFFFFu) << 42)
         | (static_cast<uint64_t>(static_cast<uint32_t>(cy) & 0x1FFFFFu) << 21)
         | (static_cast<uint64_t>(static_cast<uint32_t>(cz) & 0x1FFFFFu));
}

void RainLightCache::Clear()
{
    cells.clear();
}

const RainLightSample& RainLightCache::Get(const glm::vec3& pos)
{
    const uint64_t key = CellKey(pos);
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

glm::vec3 RainLighting::ApplyFog(const glm::vec3& rgb, float dist)
{
    const float f = std::clamp((dist - FogManager::StartDistance) / (FogManager::EndDistance - FogManager::StartDistance),
                               0.0f, 1.0f) * FogManager::Opacity;
    return glm::mix(rgb, FogManager::Color, f);
}
