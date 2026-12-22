#include "RainSystem.h"
#include "RainDropEmitter.h"
#include "RainSplashEmitter.h"
#include "RainSprayEmitter.h"
#include "RainPatchEmitter.h"
#include "RainCardEmitter.h"
#include "RainLayerEmitter.h"
#include "RainSettingsMenu.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <Time.hpp>
#include <RegisterLevelObject.h>

RainSystem* RainSystem::Instance = nullptr;

RainSystem::RainSystem()
{
    Instance = this;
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

void RainSystem::AsyncUpdate()
{
    // Snapshot the profile once, so a menu edit mid-frame cannot split one frame across two profiles.
    {
        std::lock_guard<std::mutex> lock(profileMutex);
        frameProfile = profile;
    }

    // Cover "now" uses rain time, so frozen time freezes retraces too.
    weather.Update(Time::DeltaTimeF, frameProfile, debug.freeze, debug.fixedTime);
    cover.Update(Camera::position, MathHelper::GetForwardVector(Camera::rotation), weather.MeanSlope(),
                 frameProfile.traceTop, frameProfile.traceBottom, weather.Time());
    lightCache.Clear();
    drops->SetLook(frameProfile.LookOrDefault());
    splashes->SetLook(frameProfile.LookOrDefault());
    spray->SetLook(frameProfile.LookOrDefault());
    patches->SetLook(frameProfile.LookOrDefault());
    cards->SetLook(frameProfile.LookOrDefault());
    farCards->SetLook(frameProfile.LookOrDefault());
    layers->SetLook(frameProfile.LookOrDefault());

    ParticleSystem::AsyncUpdate();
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
    profile = p;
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

void RainSystem::Start(float seconds)
{
    weather.Start(seconds);
}

void RainSystem::Stop(float seconds)
{
    weather.Stop(seconds);
}

void RainSystem::SetIntensity(float value)
{
    std::lock_guard<std::mutex> lock(profileMutex);
    profile.intensity = value;
}

float RainSystem::Intensity() const
{
    return weather.Intensity();
}

bool RainSystem::IsSheltered(const glm::vec3& p) const
{
    return cover.IsSheltered(p);
}

float RainSystem::OutdoorFactor() const
{
    return cover.OutdoorFactor();
}

const RainProfile& RainSystem::FrameProfile() const { return frameProfile; }
const RainWeather& RainSystem::Weather() const { return weather; }
const RainCover& RainSystem::Cover() const { return cover; }
RainLightCache& RainSystem::LightCache() { return lightCache; }

bool RainSystem::TexturesReady() const
{
    return drops->TextureReady() && splashes->TextureReady() && spray->TextureReady() && patches->TextureReady()
           && cards->TextureReady() && farCards->TextureReady();
}

REGISTER_ENTITY(RainSystem, "rain")
