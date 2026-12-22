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
    // A value that moves at rate / per units a second. The rate may change, so it is accumulated frame by frame:
    // rate x total time would race across the whole session's length. While the test time is held it is exactly that.
    double Advance(double phase, double rate, double per = 1.0) const;
    float  Intensity() const;          // profile intensity x start/stop fade
    float  Presence() const;           // alpha of all rain: it thins out to nothing below the lightest rain
    bool   IsOn() const;               // Intensity() > 0.001
    float  RainRate() const;           // R = 0.25 * pow(200, I) mm/h
    float  Lambda() const;             // 4.1 * pow(R, -0.21)  (1/mm)
    static float LambdaStorm();        // 4.1 * pow(50, -0.21)
    float  MedianDiameter() const;     // D0 = 0.89 * pow(R, 0.21) mm
    float  DensityFraction() const;    // clamp(p.density * sqrt(R / 50), 0, 1), 0 when off
    glm::vec2 BaseWind() const;        // windSpeed * (sin(dir), cos(dir)), dir in radians from windDir
    glm::vec2 WindAt(double t) const;  // with gusts
    // Sideways metres per metre fallen of the median drop: the slant the cover is traced along. The start/stop fade
    // plays no part in it.
    static glm::vec2 SlopeOf(const RainProfile& p);
    const glm::dvec2& SheetOffset() const;   // how far the density sheet has drifted (m)
    float StreakLength() const;        // streak of a drop of the median diameter (m)
    double Fallen() const;             // how far that drop has fallen, in its own streak lengths
    static float FallSpeed(float dMm); // 9.65 - 10.3 * exp(-0.6 * d)   (m/s)

    // Density sheet (RAIN_DESIGN.md 5.3): S = 1 + gustiness * (fbm((h - wind * t) / 60 m) - 0.5), h in rain
    // space, clamped to [kSheetMin, kSheetMax]. Multiplies drop rank thresholds, card alpha and splash rates.
    float Sheet(const glm::vec2& h) const;

    static constexpr float kSheetMin = 0.3f;
    static constexpr float kSheetMax = 1.7f;

    // Under this intensity (the lightest preset) the rain also fades in alpha: the drop count alone does not reach
    // zero, so a stopping rain would vanish at a tenth of a storm's density.
    static constexpr float kFaintIntensity = 0.15f;

    void Start(float seconds);         // fade 0 -> 1 over seconds (0 = at once)
    void Stop(float seconds);          // fade -> 0

private:
    double time = 0;
    double step = 0;                   // how far the rain time moved this frame
    bool held = false;                 // the test time is held
    glm::dvec2 sheetOffset{ 0.0 };
    double fallen = 0;
    float fade = 1.0f;                 // rain is on when spawned
    float fadeGoal = 1.0f;
    float fadeRate = 0.0f;             // fade units per second; 0 = at once

    // Copies of the profile values Update() needs, so the derived getters stay const.
    float intensity = 0.8f;
    float density = 1.0f;
    float windDir = 215.0f;
    float windSpeed = 3.0f;
    float gustiness = 0.35f;
    float streakLength = 1.0f;
};
