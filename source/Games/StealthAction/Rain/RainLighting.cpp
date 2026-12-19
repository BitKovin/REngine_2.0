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

glm::vec3 RainLighting::Shade(const glm::vec3& pos, const glm::vec3& camPos, float g, const RainLightParams& p)
{
    if (Level::Current == nullptr)
        return glm::vec3(0.0f);

    const LightVolPointData s = Level::Current->BspData.GetLightvolColorPoint(pos * MAP_SCALE);

    glm::vec3 L = s.direction;
    if (glm::length(L) < 1e-4f)
        L = glm::vec3(0.0f, 1.0f, 0.0f);
    else
        L = glm::normalize(L);
    if (p.flipDirection)
        L = -L;

    const glm::vec3 v = glm::normalize(pos - camPos);
    const float cosT = glm::dot(v, L);   // 1 = looking through the drop toward the light

    glm::vec3 rad = s.ambientColor * p.kAmbient + s.directColor * (p.kBack + p.kForward * PhaseHG(cosT, g));
    // No fireflies: cap per component.
    const glm::vec3 cap = p.glintCap * (s.ambientColor + s.directColor);
    return glm::min(rad, cap);
}

glm::vec3 RainLighting::ApplyFog(const glm::vec3& rgb, float dist)
{
    const float f = std::clamp((dist - FogManager::StartDistance) / (FogManager::EndDistance - FogManager::StartDistance),
                               0.0f, 1.0f) * FogManager::Opacity;
    return glm::mix(rgb, FogManager::Color, f);
}
