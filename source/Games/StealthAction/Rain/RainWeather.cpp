#include "RainWeather.h"

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <algorithm>

namespace
{
    // 2D value noise on the integer lattice: hashed corner values, smoothstep interpolation. The engine has no
    // general 2D noise helper (Camera's Perlin shake is 1D and belongs to CameraShake), so the sheet gets its own.
    float ValueNoise(const glm::vec2& p)
    {
        const float ix = std::floor(p.x);
        const float iz = std::floor(p.y);
        const float fx = p.x - ix;
        const float fz = p.y - iz;
        const float ux = fx * fx * (3.0f - 2.0f * fx);
        const float uz = fz * fz * (3.0f - 2.0f * fz);
        auto corner = [](float x, float z)
        {
            return RainHash::U01(RainHash::Cell(static_cast<int32_t>(x), static_cast<int32_t>(z)));
        };
        const float a = corner(ix, iz);
        const float b = corner(ix + 1.0f, iz);
        const float c = corner(ix, iz + 1.0f);
        const float d = corner(ix + 1.0f, iz + 1.0f);
        return glm::mix(glm::mix(a, b, ux), glm::mix(c, d, ux), uz);
    }

    float RateOf(float intensity) { return 0.25f * std::pow(200.0f, intensity); }        // mm/h
    float DiameterOf(float rate) { return 0.89f * std::pow(rate, 0.21f); }                // median drop, mm

    glm::vec2 WindOf(float dirDeg, float speed)
    {
        const float rad = glm::radians(dirDeg);
        return glm::vec2(speed * std::sin(rad), speed * std::cos(rad));
    }

    // 3 octaves of value noise (lacunarity 2, gain 0.5), normalised back to about [0, 1].
    float Fbm3(const glm::vec2& p)
    {
        return (0.5f * ValueNoise(p) + 0.25f * ValueNoise(p * 2.0f) + 0.125f * ValueNoise(p * 4.0f)) / 0.875f;
    }
}

void RainWeather::Update(float dt, const RainProfile& p, bool frozen, double fixedTime)
{
    held = fixedTime >= 0.0;
    step = held || frozen ? 0.0 : static_cast<double>(dt) * p.speed;
    time = held ? fixedTime : time + step;   // held: look-test determinism, the rain time never advances

    // Fade toward the goal; fadeRate 0 means at once.
    if (fadeRate > 0.0f && fade != fadeGoal)
    {
        float step = fadeRate * dt;
        if (fade < fadeGoal)
            fade = std::min(fadeGoal, fade + step);
        else
            fade = std::max(fadeGoal, fade - step);
    }
    else
    {
        fade = fadeGoal;
    }

    intensity = p.intensity;
    density = p.density;
    windDir = p.windDir;
    windSpeed = p.windSpeed;
    gustiness = p.gustiness;

    const glm::vec2 wind = BaseWind();
    sheetOffset = glm::dvec2(Advance(sheetOffset.x, wind.x), Advance(sheetOffset.y, wind.y));
    const float fall = FallSpeed(MedianDiameter());
    streakLength = std::max(std::clamp(fall * p.exposure, p.lenMin, p.lenMax), 0.01f);
    fallen = Advance(fallen, fall, streakLength);
}

double RainWeather::Advance(double phase, double rate, double per) const
{
    return held ? time * rate / per : phase + step * rate / per;
}

const glm::dvec2& RainWeather::SheetOffset() const { return sheetOffset; }

double RainWeather::Fallen() const { return fallen; }

float RainWeather::StreakLength() const { return streakLength; }

float RainWeather::Presence() const { return glm::smoothstep(0.0f, kFaintIntensity, Intensity()); }

double RainWeather::Time() const { return time; }

float RainWeather::Intensity() const { return intensity * fade; }

bool RainWeather::IsOn() const { return Intensity() > 0.001f; }

float RainWeather::RainRate() const { return RateOf(Intensity()); }

float RainWeather::Lambda() const { return 4.1f * std::pow(RainRate(), -0.21f); }

float RainWeather::LambdaStorm() { return 4.1f * std::pow(50.0f, -0.21f); }

float RainWeather::MedianDiameter() const { return DiameterOf(RainRate()); }

float RainWeather::DensityFraction() const
{
    if (!IsOn())
        return 0.0f;
    return std::clamp(density * std::sqrt(RainRate() / 50.0f), 0.0f, 1.0f);
}

glm::vec2 RainWeather::BaseWind() const { return WindOf(windDir, windSpeed); }

glm::vec2 RainWeather::WindAt(double t) const
{
    // Smooth gusts: slow sine sums (periods 4-12 s), never jitter (RAIN_DESIGN.md 5.2).
    const double TAU = glm::two_pi<double>();
    const double G1 = gustiness * (0.5 * std::sin(TAU * t / 4.3 + 1.3) + 0.3 * std::sin(TAU * t / 7.1 + 0.4)
                                 + 0.2 * std::sin(TAU * t / 11.7 + 2.1));
    const double G2 = gustiness * (0.6 * std::sin(TAU * t / 9.3 + 0.7) + 0.4 * std::sin(TAU * t / 5.9 + 2.9));
    const float speed = windSpeed * std::max(0.0f, 1.0f + 0.6f * static_cast<float>(G1));
    const float dirDeg = windDir + 15.0f * static_cast<float>(G2);
    const float rad = glm::radians(dirDeg);
    return glm::vec2(speed * std::sin(rad), speed * std::cos(rad));
}

glm::vec2 RainWeather::SlopeOf(const RainProfile& p)
{
    return WindOf(p.windDir, p.windSpeed) / FallSpeed(DiameterOf(RateOf(p.intensity)));
}

float RainWeather::FallSpeed(float dMm)
{
    // Gunn-Kinzer fit (m/s).
    return 9.65f - 10.3f * std::exp(-0.6f * dMm);
}

float RainWeather::Sheet(const glm::vec2& h) const
{
    // The sheet scrolls with the base wind; 60 m is the wavelength the design fixes (RAIN_DESIGN.md 5.3).
    const glm::vec2 q = (h - glm::vec2(sheetOffset)) / 60.0f;
    return std::clamp(1.0f + gustiness * (Fbm3(q) - 0.5f), kSheetMin, kSheetMax);
}

void RainWeather::Start(float seconds)
{
    fadeGoal = 1.0f;
    fadeRate = seconds > 0.0f ? 1.0f / seconds : 0.0f;
}

void RainWeather::Stop(float seconds)
{
    fadeGoal = 0.0f;
    fadeRate = seconds > 0.0f ? 1.0f / seconds : 0.0f;
}
