// RainSystem - the "rain" entity: owns weather, cover and the drop emitter; public control API (RAIN_DESIGN.md 12).

#pragma once

#include <Particle/ParticleSystem.hpp>

#include "RainProfile.h"
#include "RainWeather.h"
#include "RainCover.h"

#include <glm/glm.hpp>

#include <atomic>
#include <mutex>
#include <string>

// Debug-only controls, never saved (RAIN_DESIGN.md 12.3).
struct RainDebugFlags
{
    bool nearBand = true;
    bool bokehBand = true;
    bool freeze = false;
    bool flipLight = false;
};

struct RainStats
{
    std::atomic<int> nearDrops{ 0 };
    std::atomic<int> bokehDrops{ 0 };
    std::atomic<int> instances{ 0 };
    std::atomic<float> updateMs{ 0.0f };
    std::atomic<float> preFinalizeMs{ 0.0f };
    std::atomic<float> radLumMean{ 0.0f };
    std::atomic<float> radLumMax{ 0.0f };
    std::atomic<float> alphaMean{ 0.0f };
    std::atomic<float> widthPxMean{ 0.0f };
    std::atomic<float> lengthPxMean{ 0.0f };
};

class RainDropEmitter;

class RainSystem : public ParticleSystem
{
public:
    static RainSystem* Instance;   // set in the constructor, cleared in the destructor if it is this

    RainSystem();
    ~RainSystem();

    void AsyncUpdate() override;
    void UpdateDebugUI() override;

    RainProfile GetProfile() const;
    void SetProfile(const RainProfile& p);
    const RainProfile& LoadedProfile() const;   // what the level loaded (phase 1: the default profile)
    void Revert();
    bool ApplyProfileString(const std::string& s);   // false = not applied

    void Start(float seconds);
    void Stop(float seconds);
    void SetIntensity(float value);   // sets profile intensity (ramps come in phase 6)

    float Intensity() const;
    bool IsSheltered(const glm::vec3& p) const;
    float OutdoorFactor() const;

    RainDebugFlags debug;
    RainStats stats;

    // Used by the emitter (game thread only, between the snapshot and ParticleSystem::AsyncUpdate()):
    const RainProfile& FrameProfile() const;
    const RainWeather& Weather() const;
    const RainCover& Cover() const;

private:
    mutable std::mutex profileMutex;
    RainProfile profile;
    RainProfile loadedProfile;
    RainProfile frameProfile;

    RainWeather weather;
    RainCover cover;
    RainDropEmitter* drops = nullptr;
    double lastRebaseCheck = 0;
};
