#include "RainSettingsMenu.h"
#include "RainSystem.h"

#include <imgui/imgui.h>
#include <Logger.hpp>

#include <string>

namespace
{
    // One slider row; returns true when the widget changed the value.
    bool Slider(const char* label, float* v, float lo, float hi)
    {
        return ImGui::SliderFloat(label, v, lo, hi);
    }
}

void RainSettingsMenu::Draw(RainSystem& rain)
{
    if (!ImGui::Begin("Rain settings"))
    {
        ImGui::End();
        return;
    }

    static std::string status;

    // Top row: presets, copy, paste, revert.
    for (int i = 0; i < 5; ++i)
    {
        if (ImGui::Button(RainProfile::PresetNames[i]))
        {
            rain.SetProfile(RainProfile::Preset(RainProfile::PresetNames[i]));
            status = std::string("preset ") + RainProfile::PresetNames[i];
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("Copy profile"))
    {
        const std::string s = rain.GetProfile().ToProfileString();
        ImGui::SetClipboardText(s.c_str());
        status = "copied " + std::to_string(s.size()) + " characters";
        // The map compiler cuts entity values at 1024 characters.
        if (s.size() > 1000)
            Logger::Log("rain: the copied profile is " + std::to_string(s.size()) + " characters, a level cannot hold it");
    }
    ImGui::SameLine();
    if (ImGui::Button("Paste profile"))
    {
        const char* clip = ImGui::GetClipboardText();
        if (clip != nullptr && rain.ApplyProfileString(clip))
            status = "pasted";
        else
            status = "clipboard is not a rain profile";
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert"))
    {
        rain.Revert();
        status = "reverted";
    }
    if (!status.empty())
        ImGui::TextUnformatted(status.c_str());

    // Work on a copy: widgets edit e, one SetProfile when anything changed.
    RainProfile e = rain.GetProfile();
    bool changed = false;

    if (ImGui::CollapsingHeader("Rain", ImGuiTreeNodeFlags_DefaultOpen))
    {
        const char* looks[3] = { "heavy", "fine", "spray" };
        int cur = 0;
        for (int i = 0; i < 3; ++i)
            if (e.look == looks[i])
                cur = i;
        if (ImGui::Combo("look", &cur, looks, 3))
        {
            e.look = looks[cur];
            changed = true;
        }
        changed |= Slider("intensity", &e.intensity, 0.0f, 1.0f);
        changed |= Slider("density", &e.density, 0.0f, RainWeather::kFullDensity);
        changed |= Slider("visibility", &e.visibility, 0.0f, 3.0f);
        changed |= Slider("Close rain density", &e.closeDensity, 0.0f, 2.0f);
        changed |= Slider("Close rain width", &e.closeWidth, 0.5f, 8.0f);
        changed |= Slider("Close rain strength", &e.nearGain, 0.0f, 5.0f);
        changed |= Slider("Distant rain strength", &e.distGain, 0.0f, 5.0f);
        changed |= Slider("Distant rain speed", &e.distSpeed, 0.2f, 5.0f);
        changed |= Slider("Distant rain haze", &e.distHaze, 0.0f, 50.0f);
        changed |= Slider("Haze movement", &e.hazeMotion, 0.0f, 1.0f);
        const char* methods[2] = { "sheets", "layers" };
        int method = e.distantMode == 1 ? 1 : 0;
        if (ImGui::Combo("Distant rain method", &method, methods, 2))
        {
            e.distantMode = method;
            changed = true;
        }
    }

    if (ImGui::CollapsingHeader("Wind", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= Slider("wind direction", &e.windDir, 0.0f, 360.0f);
        changed |= Slider("wind speed", &e.windSpeed, 0.0f, 20.0f);
        changed |= Slider("gustiness", &e.gustiness, 0.0f, 1.0f);
    }

    if (ImGui::CollapsingHeader("Drops", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= Slider("fall speed", &e.speed, 0.2f, 3.0f);
        changed |= Slider("exposure", &e.exposure, 0.01f, 0.25f);
        changed |= Slider("length min", &e.lenMin, 0.02f, 1.0f);
        changed |= Slider("length max", &e.lenMax, 0.1f, 4.0f);
        changed |= Slider("drop alpha", &e.dropAlpha, 0.0f, 1.0f);
        changed |= Slider("drop width", &e.dropWidth, 0.2f, 5.0f);
        changed |= Slider("water brightness", &e.waterBright, 0.0f, 2.0f);
        changed |= Slider("water rim darkness", &e.waterRim, 0.0f, 1.0f);
        changed |= Slider("strength by day", &e.dayStrength, 0.0f, 1.0f);
        changed |= Slider("near range", &e.nearRange, 10.0f, 50.0f);
        changed |= Slider("bokeh density", &e.bokehDensity, 0.0f, 2.0f);
        changed |= Slider("bokeh alpha", &e.bokehAlpha, 0.0f, 0.3f);
        changed |= Slider("slab above", &e.slabAbove, 2.0f, 30.0f);
        changed |= Slider("slab below", &e.slabBelow, 2.0f, 40.0f);
    }

    if (ImGui::CollapsingHeader("Splashes", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= ImGui::Checkbox("splashes", &e.splashes);
        changed |= Slider("splash alpha", &e.splashAlpha, 0.0f, 1.0f);
        changed |= Slider("splash size", &e.splashSize, 0.3f, 3.0f);
        changed |= Slider("Splash brightness", &e.splashBright, 0.0f, 8.0f);
        changed |= Slider("splat alpha", &e.splatAlpha, 0.0f, 1.0f);
        changed |= Slider("puff alpha", &e.puffAlpha, 0.0f, 1.0f);
        changed |= Slider("ripple alpha", &e.rippleAlpha, 0.0f, 1.0f);
        changed |= Slider("ripple size", &e.rippleSize, 0.05f, 1.0f);
        changed |= Slider("g (splashes)", &e.gSplash, 0.0f, 0.95f);
        changed |= Slider("Mid splashes", &e.midSplashes, 0.0f, 1.0f);
        changed |= Slider("Ground spray", &e.groundSpray, 0.0f, 2.0f);
        changed |= Slider("Far splashes", &e.farSplashes, 0.0f, 2.0f);
        changed |= Slider("Mid cards", &e.cardAlpha, 0.0f, 1.0f);
        changed |= Slider("Far curtains", &e.farAlpha, 0.0f, 1.0f);
        changed |= Slider("Rain layers", &e.layerAlpha, 0.0f, 1.0f);
    }

    if (ImGui::CollapsingHeader("Lighting", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= Slider("kAmbient", &e.kAmbient, 0.0f, 3.0f);
        changed |= Slider("kBack", &e.kBack, 0.0f, 2.0f);
        changed |= Slider("kForward", &e.kForward, 0.0f, 1.0f);
        changed |= Slider("g (drops)", &e.gDrop, 0.0f, 0.95f);
        changed |= Slider("glint cap", &e.glintCap, 1.0f, 10.0f);
    }

    if (ImGui::CollapsingHeader("Cover", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= Slider("trace top", &e.traceTop, -100.0f, 1000.0f);
        changed |= Slider("trace bottom", &e.traceBottom, -1000.0f, 100.0f);
    }

    if (ImGui::CollapsingHeader("Debug", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Checkbox("near band", &rain.debug.nearBand);
        ImGui::Checkbox("bokeh band", &rain.debug.bokehBand);
        ImGui::Checkbox("freeze rain time", &rain.debug.freeze);
        ImGui::Checkbox("flip light direction", &rain.debug.flipLight);

        ImGui::Text("near drops %d   bokeh drops %d   instances %d",
                    rain.stats.nearDrops.load(), rain.stats.bokehDrops.load(), rain.stats.instances.load());
        ImGui::Text("cover known %d / %d   traces %d   grid %d%s   outdoor %.2f",
                    rain.Cover().KnownCount(), RainCover::N * RainCover::N,
                    rain.Cover().TracesLastFrame(), rain.Cover().Generation(), rain.CoverChanging() ? " (changing)" : "",
                    rain.OutdoorFactor());
        ImGui::Text("update %.3f ms   prefinalize %.3f ms",
                    rain.stats.updateMs.load(), rain.stats.preFinalizeMs.load());
        ImGui::Text("profile string %d chars", static_cast<int>(rain.GetProfile().ToProfileString().size()));
    }

    if (changed)
        rain.SetProfile(e);

    ImGui::End();
}
