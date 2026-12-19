// RainLighting - lightvol sample, Henyey-Greenstein phase, level fog on particle colour (RAIN_DESIGN.md 9).

#pragma once

#include <glm/glm.hpp>

struct RainLightParams
{
    float kAmbient = 1.0f;
    float kBack = 0.3f;
    float kForward = 0.15f;
    float glintCap = 3.0f;
    bool flipDirection = false;
};

class RainLighting
{
public:
    // Normalised Henyey-Greenstein: isotropic (g = 0) gives 1.
    static float PhaseHG(float cosT, float g);

    // radiance = A * kAmbient + C * (kBack + kForward * phase), capped at glintCap * (A + C).
    static glm::vec3 Shade(const glm::vec3& pos, const glm::vec3& camPos, float g, const RainLightParams& p);

    // The FogManager formula the surface shaders apply; particles need it on the CPU.
    static glm::vec3 ApplyFog(const glm::vec3& rgb, float dist);
};
