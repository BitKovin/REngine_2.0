#include "RainWeather.h"

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <algorithm>

void RainWeather::Update(float dt, const RainProfile& p, bool frozen, double fixedTime)
{
    if (fixedTime >= 0.0)
        time = fixedTime;   // look-test determinism: the rain time never advances
    else if (!frozen)
        time += dt;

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
}

double RainWeather::Time() const { return time; }

float RainWeather::Intensity() const { return intensity * fade; }

bool RainWeather::IsOn() const { return Intensity() > 0.001f; }

float RainWeather::RainRate() const { return 0.25f * std::pow(200.0f, Intensity()); }

float RainWeather::Lambda() const { return 4.1f * std::pow(RainRate(), -0.21f); }

float RainWeather::LambdaStorm() { return 4.1f * std::pow(50.0f, -0.21f); }

float RainWeather::MedianDiameter() const { return 0.89f * std::pow(RainRate(), 0.21f); }

float RainWeather::DensityFraction() const
{
    if (!IsOn())
        return 0.0f;
    return std::clamp(density * std::sqrt(RainRate() / 50.0f), 0.0f, 1.0f);
}

glm::vec2 RainWeather::BaseWind() const
{
    const float rad = glm::radians(windDir);
    return glm::vec2(windSpeed * std::sin(rad), windSpeed * std::cos(rad));
}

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

glm::vec2 RainWeather::MeanSlope() const
{
    return BaseWind() / FallSpeed(MedianDiameter());
}

float RainWeather::FallSpeed(float dMm)
{
    // Gunn-Kinzer fit (m/s).
    return 9.65f - 10.3f * std::exp(-0.6f * dMm);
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
