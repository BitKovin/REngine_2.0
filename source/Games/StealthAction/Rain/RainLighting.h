// RainLighting - lightvol sample, Henyey-Greenstein phase, level fog on particle colour (RAIN_DESIGN.md 9).

#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <unordered_map>

struct RainLightParams
{
    float kAmbient = 1.0f;
    float kBack = 0.3f;
    float kForward = 0.15f;
    float glintCap = 3.0f;
    bool flipDirection = false;
};

// The BSP lightvol answer for one point: everything Shade needs before the per-drop phase.
struct RainLightSample
{
    glm::vec3 ambient = glm::vec3(0.0f);
    glm::vec3 direct = glm::vec3(0.0f);
    glm::vec3 direction = glm::vec3(0.0f);
};

// Per-frame cache of those samples: the BSP lookup is the expensive part of Shade, and drops crowd into few
// cells, so one sample serves every drop inside a 0.5 m cell. The owner clears it once per frame.
class RainLightCache
{
public:
    void Clear();
    const RainLightSample& Get(const glm::vec3& pos);   // the cell's sample, looked up on first use

    static constexpr float CELL = 0.5f;   // m

private:
    static uint64_t CellKey(const glm::vec3& p);

    std::unordered_map<uint64_t, RainLightSample> cells;
};

class RainLighting
{
public:
    // Normalised Henyey-Greenstein: isotropic (g = 0) gives 1.
    static float PhaseHG(float cosT, float g);

    // The BSP lightvol answer for one point, looked up directly (no cache). No level -> the zero sample.
    static RainLightSample SampleDirect(const glm::vec3& pos);

    // radiance = A * kAmbient + C * (kBack + kForward * phase), capped at glintCap * (A + C).
    static glm::vec3 Shade(const RainLightSample& s, const glm::vec3& pos, const glm::vec3& camPos, float g,
                           const RainLightParams& p);

    // The FogManager formula the surface shaders apply; particles need it on the CPU.
    static glm::vec3 ApplyFog(const glm::vec3& rgb, float dist);
};
