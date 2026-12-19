// RainWeather - rain time, intensity -> physical values, wind and gusts (RAIN_DESIGN.md 5).

#pragma once

#include "RainProfile.h"

#include <glm/glm.hpp>
#include <cstdint>

namespace RainHash
{
    inline uint32_t Hash(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
    inline uint32_t Hash(uint32_t a, uint32_t b) { return Hash(a ^ Hash(b + 0x9e3779b9U)); }
    inline uint32_t Cell(int32_t ix, int32_t iz) { return Hash(static_cast<uint32_t>(ix), static_cast<uint32_t>(iz) * 0x85ebca6bU); }
    inline float U01(uint32_t h) { return static_cast<float>(h >> 8) * (1.0f / 16777216.0f); }   // [0, 1)
}

class RainWeather
{
public:
    // Advances rain time unless frozen or held at fixedTime, then recomputes the derived values from p.
    void Update(float dt, const RainProfile& p, bool frozen, double fixedTime);

    double Time() const;               // rain time, s (double: long sessions)
    float  Intensity() const;          // profile intensity x start/stop fade
    bool   IsOn() const;               // Intensity() > 0.001
    float  RainRate() const;           // R = 0.25 * pow(200, I) mm/h
    float  Lambda() const;             // 4.1 * pow(R, -0.21)  (1/mm)
    static float LambdaStorm();        // 4.1 * pow(50, -0.21)
    float  MedianDiameter() const;     // D0 = 0.89 * pow(R, 0.21) mm
    float  DensityFraction() const;    // clamp(p.density * sqrt(R / 50), 0, 1), 0 when off
    glm::vec2 BaseWind() const;        // windSpeed * (sin(dir), cos(dir)), dir in radians from windDir
    glm::vec2 WindAt(double t) const;  // with gusts
    glm::vec2 MeanSlope() const;       // BaseWind() / FallSpeed(MedianDiameter())
    static float FallSpeed(float dMm); // 9.65 - 10.3 * exp(-0.6 * d)   (m/s)

    // Density sheet (RAIN_DESIGN.md 5.3): S = 1 + gustiness * (fbm((h - wind * t) / 60 m) - 0.5), h in rain
    // space, clamped to [kSheetMin, kSheetMax]. Multiplies drop rank thresholds, card alpha and splash rates.
    float Sheet(const glm::vec2& h) const;

    static constexpr float kSheetMin = 0.3f;
    static constexpr float kSheetMax = 1.7f;

    void Start(float seconds);         // fade 0 -> 1 over seconds (0 = at once)
    void Stop(float seconds);          // fade -> 0

private:
    double time = 0;
    float fade = 1.0f;                 // rain is on when spawned
    float fadeGoal = 1.0f;
    float fadeRate = 0.0f;             // fade units per second; 0 = at once

    // Copies of the profile values Update() needs, so the derived getters stay const.
    float intensity = 0.8f;
    float density = 1.0f;
    float windDir = 215.0f;
    float windSpeed = 3.0f;
    float gustiness = 0.35f;
};
