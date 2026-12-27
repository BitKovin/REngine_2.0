#include "RainDensity.h"

#include <glm/glm.hpp>

#include <cmath>
#include <algorithm>

namespace
{
    // The near drop emitter's slot grid: 8 layer slots per 0.5 m x 0.5 m column (RainDropEmitter BandSettings).
    constexpr float kSlotsPerM2 = 8.0f / (0.5f * 0.5f);
    constexpr float kSlotRest = 0.25f;   // s of fall added to the slab height between two drops of a train
}

float RainDensity::TexAlpha(const std::string& look, int level)
{
    // heavy / fine / spray, each d1 / e2 / e3. Measured over the whole 1024 x 1024 atlas.
    static const float kTexA[3][3] = {
        { 0.0239f, 0.0226f, 0.0454f },
        { 0.0088f, 0.0083f, 0.0176f },
        { 0.0163f, 0.0159f, 0.0314f },
    };
    const int li = look == "fine" ? 1 : (look == "spray" ? 2 : 0);
    return kTexA[li][std::clamp(level, 0, 2)];
}

float RainDensity::TauPerMetre(const RainWeather& weather, const RainProfile& p, float sheet)
{
    return FullTauPerMetre(weather, p, sheet) * p.visibility;
}

float RainDensity::FullTauPerMetre(const RainWeather& weather, const RainProfile& p, float sheet)
{
    const float D0 = weather.MedianDiameter();
    const float v = RainWeather::FallSpeed(D0);
    const float Ls = RainWeather::LambdaStorm();
    const float ratio = weather.Lambda() / Ls;
    const float accept = std::exp(-(weather.Lambda() - Ls) * (D0 - 0.5f)) * ratio * ratio * ratio;
    const float thr = std::min(1.0f, weather.DensityFraction() * sheet * accept) * weather.DensityShare();
    const float Hs = p.slabAbove + p.slabBelow;
    // Every visible slot is a train with one drop per Hs + rest of height.
    const float perM3 = kSlotsPerM2 * thr / (Hs + kSlotRest * v);
    const float coreW = D0 * 0.001f * p.dropWidth * weather.WidthGain();
    return perM3 * weather.StreakLength() * coreW * p.dropAlpha * kTauCalibration;
}

float RainDensity::DistanceGain(const RainProfile& p, float distance)
{
    return glm::mix(p.distGain, p.nearGain, CloseShare(distance));
}

float RainDensity::CloseShare(float distance)
{
    return 1.0f - glm::smoothstep(kGainStart, kGainFull, distance);
}

float RainDensity::Coverage(float tau, float depth)
{
    return 1.0f - std::exp(-tau * depth);
}
