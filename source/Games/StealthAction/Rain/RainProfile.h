// RainProfile - every rain value in one class, JSON to and from the quote-free profile string (RAIN_DESIGN.md 12.1).
// The level entity stores the string with single quotes instead of double quotes, so the BSP entity parser
// (which reads "key" "value" pairs) can carry it.

#pragma once

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>
#include <json.hpp>

class RainProfile
{
public:
    // Format version of the stored string.
    int version = 1;

    // Texture set: heavy | fine | spray (unknown names fall back to heavy).
    std::string look = "heavy";

    // 0 = off, 1 = storm. Maps to rain rate R = 0.25 * 200^i mm/h (RAIN_DESIGN.md 5.1).
    float intensity = 0.8f;

    // Degrees, direction the wind blows TOWARD; 0 = +Z, 90 = +X.
    float windDir = 215.0f;
    float windSpeed = 2.0f;     // m/s
    float gustiness = 0.35f;    // 0..1

    float visibility = 0.22f;   // multiplies the alpha of all rain but the haze
    float density = 1.28f;      // art scale on the drop count: RainWeather::kFullDensity (1.6) fills every slot

    float speed = 1.5f;         // rain time runs this much faster than real time (art)
    float exposure = 0.12f;     // streak length = fall speed x exposure (s)
    float lenMin = 0.15f;       // streak length clamp, m
    float lenMax = 1.8f;

    float dropAlpha = 0.6f;
    float dropWidth = 1.5f;     // streak core = drop diameter x this

    // Water shows the view around it like a lens (rain_water.sh): how bright that view is, and how dark its rim.
    float waterBright = 1.15f;
    float waterRim = 0.6f;
    float dayStrength = 0.45f;  // share of all rain's alpha left in a bright scene; dark scenes keep it whole

    // Near splashes (RAIN_DESIGN.md 8, phase 2a).
    bool splashes = true;
    float splashAlpha = 0.6f;
    float splashSize = 1.25f;
    float splashBright = 3.0f;   // multiplies the radiance of every splash record
    float splatAlpha = 0.35f;
    float puffAlpha = 0.9f;
    float rippleAlpha = 0.5f;
    float rippleSize = 0.3f;    // m, grown ripple diameter scale
    float gSplash = 0.35f;      // Henyey-Greenstein g for splashes

    // Ground spray jumping off hard surfaces and the far splash patches (RAIN_DESIGN.md 8), 0 = off. The spray is
    // off by default: without a texture of its own it reads as rows of dots.
    float groundSpray = 0.0f;
    float farSplashes = 1.0f;

    float nearRange = 30.0f;    // band D outer edge, m (horizontal); the distant bands start beyond it (Part H)
    float midSplashes = 0.5f;   // mid-ring splash rate, x the near band's landing rate per cell (RAIN_DESIGN.md 8.2)
    float cardAlpha = 1.0f;     // mid cards (band M) multiplier around the density-matched alpha (Part F)
    float farAlpha = 1.0f;      // far curtains (band F) multiplier around the density-matched alpha (Part F)
    float closeDensity = 1.5f;  // more drops within a few metres of the camera, x the near drops' density
    float closeWidth = 4.0f;    // width of the drops close by, x dropWidth (RainDensity::CloseShare)
    float nearGain = 1.4f;      // strength of the rain close by (RainDensity::DistanceGain)
    float distGain = 1.2f;      // strength of the distant rain, drops and sheets alike
    float distSpeed = 1.6f;     // fall speed and length of the distant streaks x the median drop's
    float distHaze = 9.5f;      // layers: veil of rain too fine to see as streaks, x the rain there is, whatever its visibility (0 = off)
    float hazeMotion = 0.35f;   // how much the haze gathers in drifting shafts: 0 = even, 1 = clear gaps between them
    int distantMode = 1;        // the distant rain method: 0 = sheets (RainCardEmitter), 1 = layers (RainLayerEmitter)
    float layerAlpha = 1.0f;    // layers multiplier around the density-matched alpha, like cardAlpha
    float bokehDensity = 1.0f;
    float bokehAlpha = 0.2f;

    float slabAbove = 6.0f;     // drops start this far above the camera
    float slabBelow = 8.0f;     // and end at most this far below it

    // Cover traces start at this height and end here.
    float traceTop = 200.0f;
    float traceBottom = -100.0f;

    // Lighting (RAIN_DESIGN.md 9).
    float kAmbient = 1.0f;
    float kBack = 0.5f;
    float kForward = 0.15f;
    float gDrop = 0.75f;        // Henyey-Greenstein g for drops
    float glintCap = 3.0f;      // no fireflies: radiance <= glintCap * (ambient + direct)

    nlohmann::json ToJson() const;
    // Missing keys keep the current value, unknown keys ignored, wrong-typed keys ignored.
    // Returns false only if j is not an object.
    bool FromJson(const nlohmann::json& j);
    // Brings every value inside its safe limits; a level's or a caller's numbers are not trusted.
    void Clamp();

    // Compact dump with every '"' replaced by '\'' - safe for BSP entity values.
    std::string ToProfileString() const;
    // Accepts the quote-free form and normal JSON. false = not applied, out left alone.
    static bool FromProfileString(const std::string& s, RainProfile& out);

    static double R3(double x);

    static RainProfile Preset(const std::string& name);
    static const char* PresetNames[5];

    std::string LookOrDefault() const;
};

// Running changes of a profile's values over time, each value on its own clock.
class RainTransition
{
public:
    // Takes the values named by keys (none = all) from current to target over seconds, easing in and out; <= 0 sets
    // them at once. Values that cannot blend switch in the middle. Other running changes go on.
    void Start(RainProfile& current, RainProfile target, float seconds, std::initializer_list<std::string_view> keys = {});
    void Advance(RainProfile& current, float dt);
    void Cancel();

private:
    struct Change
    {
        float seconds = 0.0f;   // 0 = not running
        float elapsed = 0.0f;
    };

    RainProfile from, to;
    std::vector<Change> changes;   // one per value, as they are listed in the profile's table
};
