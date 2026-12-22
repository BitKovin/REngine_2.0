#include "RainProfile.h"

#include <cmath>
#include <algorithm>

double RainProfile::R3(double x)
{
    if (x == 0.0)
        return 0.0;
    const double m = std::floor(std::log10(std::abs(x)));
    const double s = std::pow(10.0, 2.0 - m);
    return std::round(x * s) / s;
}

nlohmann::json RainProfile::ToJson() const
{
    nlohmann::json j;
    j["v"] = version;
    j["look"] = look;
    j["i"] = R3(intensity);
    j["wd"] = R3(windDir);
    j["ws"] = R3(windSpeed);
    j["gu"] = R3(gustiness);
    j["vis"] = R3(visibility);
    j["den"] = R3(density);
    j["exp"] = R3(exposure);
    j["lmin"] = R3(lenMin);
    j["lmax"] = R3(lenMax);
    j["da"] = R3(dropAlpha);
    j["dw"] = R3(dropWidth);
    j["spl"] = splashes;
    j["spa"] = R3(splashAlpha);
    j["spz"] = R3(splashSize);
    j["spb"] = R3(splashBright);
    j["sla"] = R3(splatAlpha);
    j["puf"] = R3(puffAlpha);
    j["rip"] = R3(rippleAlpha);
    j["rps"] = R3(rippleSize);
    j["gs"] = R3(gSplash);
    j["sy"] = R3(groundSpray);
    j["fp"] = R3(farSplashes);
    j["nr"] = R3(nearRange);
    j["msp"] = R3(midSplashes);
    j["ca"] = R3(cardAlpha);
    j["fa"] = R3(farAlpha);
    j["dg"] = R3(distGain);
    j["dm"] = distantMode;
    j["la"] = R3(layerAlpha);
    j["bd"] = R3(bokehDensity);
    j["ba"] = R3(bokehAlpha);
    j["su"] = R3(slabAbove);
    j["sd"] = R3(slabBelow);
    j["tt"] = R3(traceTop);
    j["tb"] = R3(traceBottom);
    j["ka"] = R3(kAmbient);
    j["kb"] = R3(kBack);
    j["kf"] = R3(kForward);
    j["g"] = R3(gDrop);
    j["gc"] = R3(glintCap);
    return j;
}

bool RainProfile::FromJson(const nlohmann::json& j)
{
    if (!j.is_object())
        return false;

    // Missing keys keep the current value, wrong-typed keys are ignored.
    if (j.contains("v") && j["v"].is_number_integer()) version = j["v"].get<int>();
    if (j.contains("look") && j["look"].is_string()) look = j["look"].get<std::string>();
    if (j.contains("i") && j["i"].is_number()) intensity = j["i"].get<float>();
    if (j.contains("wd") && j["wd"].is_number()) windDir = j["wd"].get<float>();
    if (j.contains("ws") && j["ws"].is_number()) windSpeed = j["ws"].get<float>();
    if (j.contains("gu") && j["gu"].is_number()) gustiness = j["gu"].get<float>();
    if (j.contains("vis") && j["vis"].is_number()) visibility = j["vis"].get<float>();
    if (j.contains("den") && j["den"].is_number()) density = j["den"].get<float>();
    if (j.contains("exp") && j["exp"].is_number()) exposure = j["exp"].get<float>();
    if (j.contains("lmin") && j["lmin"].is_number()) lenMin = j["lmin"].get<float>();
    if (j.contains("lmax") && j["lmax"].is_number()) lenMax = j["lmax"].get<float>();
    if (j.contains("da") && j["da"].is_number()) dropAlpha = j["da"].get<float>();
    if (j.contains("dw") && j["dw"].is_number()) dropWidth = j["dw"].get<float>();
    if (j.contains("spl") && j["spl"].is_boolean()) splashes = j["spl"].get<bool>();
    if (j.contains("spa") && j["spa"].is_number()) splashAlpha = j["spa"].get<float>();
    if (j.contains("spz") && j["spz"].is_number()) splashSize = j["spz"].get<float>();
    if (j.contains("spb") && j["spb"].is_number()) splashBright = j["spb"].get<float>();
    if (j.contains("sla") && j["sla"].is_number()) splatAlpha = j["sla"].get<float>();
    if (j.contains("puf") && j["puf"].is_number()) puffAlpha = j["puf"].get<float>();
    if (j.contains("rip") && j["rip"].is_number()) rippleAlpha = j["rip"].get<float>();
    if (j.contains("rps") && j["rps"].is_number()) rippleSize = j["rps"].get<float>();
    if (j.contains("gs") && j["gs"].is_number()) gSplash = j["gs"].get<float>();
    if (j.contains("sy") && j["sy"].is_number()) groundSpray = j["sy"].get<float>();
    if (j.contains("fp") && j["fp"].is_number()) farSplashes = j["fp"].get<float>();
    if (j.contains("nr") && j["nr"].is_number()) nearRange = j["nr"].get<float>();
    if (j.contains("msp") && j["msp"].is_number()) midSplashes = j["msp"].get<float>();
    if (j.contains("ca") && j["ca"].is_number()) cardAlpha = j["ca"].get<float>();
    if (j.contains("fa") && j["fa"].is_number()) farAlpha = j["fa"].get<float>();
    if (j.contains("dg") && j["dg"].is_number()) distGain = j["dg"].get<float>();
    if (j.contains("dm") && j["dm"].is_number_integer()) distantMode = j["dm"].get<int>();
    if (j.contains("la") && j["la"].is_number()) layerAlpha = j["la"].get<float>();
    if (j.contains("bd") && j["bd"].is_number()) bokehDensity = j["bd"].get<float>();
    if (j.contains("ba") && j["ba"].is_number()) bokehAlpha = j["ba"].get<float>();
    if (j.contains("su") && j["su"].is_number()) slabAbove = j["su"].get<float>();
    if (j.contains("sd") && j["sd"].is_number()) slabBelow = j["sd"].get<float>();
    if (j.contains("tt") && j["tt"].is_number()) traceTop = j["tt"].get<float>();
    if (j.contains("tb") && j["tb"].is_number()) traceBottom = j["tb"].get<float>();
    if (j.contains("ka") && j["ka"].is_number()) kAmbient = j["ka"].get<float>();
    if (j.contains("kb") && j["kb"].is_number()) kBack = j["kb"].get<float>();
    if (j.contains("kf") && j["kf"].is_number()) kForward = j["kf"].get<float>();
    if (j.contains("g") && j["g"].is_number()) gDrop = j["g"].get<float>();
    if (j.contains("gc") && j["gc"].is_number()) glintCap = j["gc"].get<float>();
    return true;
}

std::string RainProfile::ToProfileString() const
{
    std::string s = ToJson().dump();
    std::replace(s.begin(), s.end(), '"', '\'');
    return s;
}

bool RainProfile::FromProfileString(const std::string& s, RainProfile& out)
{
    std::string text = s;
    std::replace(text.begin(), text.end(), '\'', '"');

    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return false;

    out = RainProfile();
    out.FromJson(j);
    return true;
}

const char* RainProfile::PresetNames[5] = { "drizzle", "light", "moderate", "heavy", "storm" };

RainProfile RainProfile::Preset(const std::string& name)
{
    RainProfile p;
    if (name == "drizzle")
    {
        p.intensity = 0.15f; p.windSpeed = 1.5f; p.gustiness = 0.2f; p.look = "fine"; p.exposure = 0.05f;
    }
    else if (name == "light")
    {
        p.intensity = 0.35f; p.windSpeed = 2.0f; p.gustiness = 0.25f; p.look = "fine";
    }
    else if (name == "moderate")
    {
        p.intensity = 0.55f; p.windSpeed = 3.0f; p.gustiness = 0.3f; p.look = "spray";
    }
    else if (name == "heavy")
    {
        p.intensity = 0.8f; p.windSpeed = 3.0f; p.gustiness = 0.35f; p.look = "heavy";
    }
    else if (name == "storm")
    {
        p.intensity = 1.0f; p.windSpeed = 8.0f; p.gustiness = 0.6f; p.look = "heavy";
    }
    return p;
}

std::string RainProfile::LookOrDefault() const
{
    if (look == "heavy" || look == "fine" || look == "spray")
        return look;
    return "heavy";
}
