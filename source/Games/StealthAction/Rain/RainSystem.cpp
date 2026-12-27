#include "RainSystem.h"
#include "RainDropEmitter.h"
#include "RainSplashEmitter.h"
#include "RainSprayEmitter.h"
#include "RainPatchEmitter.h"
#include "RainCardEmitter.h"
#include "RainLayerEmitter.h"
#include "RainSettingsMenu.h"

#include <Camera.h>
#include <Logger.hpp>
#include <MathHelper.hpp>
#include <Time.hpp>
#include <RegisterLevelObject.h>

#include <chrono>

namespace
{
    float MsSince(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
}

RainSystem* RainSystem::Instance = nullptr;

RainSystem::RainSystem()
{
    Instance = this;
    cover = std::make_unique<RainCover>();
    drops = new RainDropEmitter(this);
    emitters.push_back(drops);
    // Right after the drop emitter: emitters update in order, so the splash emitter reads this frame's landings.
    splashes = new RainSplashEmitter(this);
    emitters.push_back(splashes);
    spray = new RainSprayEmitter(this);   // reads the drop emitter's landings too
    emitters.push_back(spray);
    patches = new RainPatchEmitter(this);
    emitters.push_back(patches);
    cards = new RainCardEmitter(this, RainCardBand::Mid());
    emitters.push_back(cards);
    farCards = new RainCardEmitter(this, RainCardBand::Far());
    emitters.push_back(farCards);
    layers = new RainLayerEmitter(this);
    emitters.push_back(layers);
}

RainSystem::~RainSystem()
{
    if (Instance == this)
        Instance = nullptr;
}

void RainSystem::FromData(EntityData data)
{
    ParticleSystem::FromData(data);

    RainProfile p;
    if (!data.HasPropery("profile"))
        Logger::Log("rain: no profile key, using the default profile");
    else if (const std::string text = data.GetPropertyString("profile"); text.empty())
        Logger::Log("rain: the profile key is empty, using the default profile");
    else if (!RainProfile::FromProfileString(text, p))
        Logger::Log("rain: the profile does not parse, using the default profile");

    SetProfile(p);
    std::lock_guard<std::mutex> lock(profileMutex);
    loadedProfile = p;
}

void RainSystem::AsyncUpdate()
{
    const auto t0 = std::chrono::steady_clock::now();

    // Snapshot the profile once, so a menu edit mid-frame cannot split one frame across two profiles.
    {
        std::lock_guard<std::mutex> lock(profileMutex);
        transition.Advance(profile, Time::DeltaTimeF);
        // Cover "now" uses rain time, so frozen time freezes retraces too.
        weather.Update(Time::DeltaTimeF, profile, debug.freeze, debug.fixedTime);
        frameProfile = profile;
    }
    frameProfile.visibility *= weather.Presence();

    // This frame's rain falls on the cover of the last one. Only the first frame has none yet.
    coverDue = cover->Aimed();
    if (!coverDue)
        UpdateCover();
    lightCache.Clear();
    drops->SetLook(frameProfile.LookOrDefault());
    splashes->SetLook(frameProfile.LookOrDefault());
    spray->SetLook(frameProfile.LookOrDefault());
    patches->SetLook(frameProfile.LookOrDefault());
    cards->SetLook(frameProfile.LookOrDefault());
    farCards->SetLook(frameProfile.LookOrDefault());
    layers->SetLook(frameProfile.LookOrDefault());

    ParticleSystem::AsyncUpdate();
    stats.systemMs = MsSince(t0);
}

void RainSystem::UpdateCoverIfDue()
{
    if (coverDue)
        UpdateCover();
    coverDue = false;
}

void RainSystem::UpdateCover()
{
    const auto t0 = std::chrono::steady_clock::now();
    // A new grid is drawn from when it is built until the next one is: aim at the slant in the middle of that.
    const glm::vec2 slant = SlopeAhead(1.5f * buildSeconds);
    const float top = frameProfile.traceTop, bottom = frameProfile.traceBottom;
    if (!cover->Aimed())
        cover->Aim(slant, top, bottom);
    else if (!nextCover && !oldCover && !cover->Fits(slant, top, bottom))
    {
        nextCover = std::make_unique<RainCover>();
        nextCover->Aim(slant, top, bottom);
        nextCover->Succeed(*cover);
        buildStart = nextCover->CoverTime();
    }

    cover->Update(Camera::position, MathHelper::GetForwardVector(Camera::rotation), weather.Time());
    if (nextCover)
    {
        nextCover->Build(Camera::position, weather.Time());
        if (nextCover->Covers(*cover))
        {
            buildSeconds = static_cast<float>(nextCover->CoverTime() - buildStart);
            nextCover->TakeOver();
            oldCover = std::move(cover);
            cover = std::move(nextCover);
        }
    }
    // Freeing the caches of a whole grid at once would stall the frame.
    else if (oldCover && oldCover->Release())
        oldCover.reset();
    stats.coverMs = MsSince(t0);
}

void RainSystem::UpdateDebugUI()
{
    RainSettingsMenu::Draw(*this);
}

RainProfile RainSystem::GetProfile() const
{
    std::lock_guard<std::mutex> lock(profileMutex);
    return profile;
}

void RainSystem::SetProfile(const RainProfile& p)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    transition.Cancel();
    profile = p;
    profile.Clamp();
}

glm::vec2 RainSystem::SlopeAhead(float seconds) const
{
    std::lock_guard<std::mutex> lock(profileMutex);
    RainProfile p = profile;
    RainTransition ahead = transition;
    ahead.Advance(p, seconds);
    return RainWeather::SlopeOf(p);
}

const RainProfile& RainSystem::LoadedProfile() const
{
    return loadedProfile;
}

void RainSystem::Revert()
{
    SetProfile(loadedProfile);
}

bool RainSystem::ApplyProfileString(const std::string& s)
{
    RainProfile p;
    if (!RainProfile::FromProfileString(s, p))
        return false;
    SetProfile(p);
    return true;
}

void RainSystem::ApplyProfile(const RainProfile& p, float seconds)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    transition.Start(profile, p, seconds);
}

void RainSystem::SetIntensity(float value, float seconds)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    RainProfile target = profile;
    target.intensity = value;
    transition.Start(profile, target, seconds, { "i" });
}

void RainSystem::SetWind(float dirDeg, float speed, float seconds)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    RainProfile target = profile;
    target.windDir = dirDeg;
    target.windSpeed = speed;
    transition.Start(profile, target, seconds, { "wd", "ws" });
}

void RainSystem::Start(float seconds)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    weather.Start(seconds);
}

void RainSystem::Stop(float seconds)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    weather.Stop(seconds);
}

float RainSystem::Intensity() const
{
    return weather.Intensity();
}

bool RainSystem::IsSheltered(const glm::vec3& p) const
{
    return cover->IsSheltered(p);
}

float RainSystem::OutdoorFactor() const
{
    return cover->OutdoorFactor();
}

const RainProfile& RainSystem::FrameProfile() const { return frameProfile; }
const RainWeather& RainSystem::Weather() const { return weather; }
const RainCover& RainSystem::Cover() const { return *cover; }
RainLightCache& RainSystem::LightCache() { return lightCache; }

bool RainSystem::TexturesReady() const
{
    return drops->TextureReady() && splashes->TextureReady() && spray->TextureReady() && patches->TextureReady()
           && cards->TextureReady() && farCards->TextureReady() && layers->TextureReady();
}

REGISTER_ENTITY(RainSystem, "rain")
