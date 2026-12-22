// RainSystem - the "rain" entity: owns weather, cover and the drop emitter; public control API (RAIN_DESIGN.md 12).

#pragma once

#include <Particle/ParticleSystem.hpp>

#include "RainProfile.h"
#include "RainWeather.h"
#include "RainCover.h"
#include "RainLighting.h"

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
    double fixedTime = -1.0;   // >= 0: hold the rain time here (look-test determinism)
    bool floatCheck = false;   // look test: trace every splash record and drop end back to its surface
    // The probes cost more than a frame of rain, so the look test asks for them on a single frame only.
    bool floatProbe = false;
    bool additive = false;   // look test: drops and splashes draw additive instead of alpha (temporary comparison aid, not saved)
};

struct RainStats
{
    std::atomic<int> nearDrops{ 0 };
    std::atomic<int> bokehDrops{ 0 };
    std::atomic<int> cards{ 0 };
    std::atomic<int> cardBad{ 0 };
    std::atomic<int> far{ 0 };        // drawn far curtains (band F)
    std::atomic<int> farBad{ 0 };
    std::atomic<int> splashes{ 0 };
    std::atomic<int> splashInstances{ 0 };
    std::atomic<int> instances{ 0 };
    std::atomic<float> updateMs{ 0.0f };
    std::atomic<float> preFinalizeMs{ 0.0f };
    std::atomic<float> splashUpdateMs{ 0.0f };
    std::atomic<float> splashPreFinalizeMs{ 0.0f };
    std::atomic<float> cardUpdateMs{ 0.0f };
    std::atomic<float> farUpdateMs{ 0.0f };
    std::atomic<int> spray{ 0 };              // ground spray puffs drawn
    std::atomic<int> patches{ 0 };            // far splash patch quads drawn
    std::atomic<float> sprayUpdateMs{ 0.0f };     // Update + PreFinalize
    std::atomic<float> patchUpdateMs{ 0.0f };     // Update + PreFinalize
    std::atomic<float> sprayAlphaSum{ 0.0f };
    std::atomic<float> patchAlphaSum{ 0.0f };
    // Floating checks: bad / checked points under the puffs and patches.
    std::atomic<int> sprayFloatBad{ 0 };
    std::atomic<int> sprayFloatChecked{ 0 };
    std::atomic<int> patchFloatBad{ 0 };
    std::atomic<int> patchFloatChecked{ 0 };
    std::atomic<int> layers{ 0 };          // drawn ring segments (distantMode 1)
    std::atomic<float> layerUpdateMs{ 0.0f };
    std::atomic<float> layerAlphaSum{ 0.0f };
    std::atomic<int> layerUploadBytes{ 0 };   // cover texels uploaded this frame
    // Part D poplog: sum of the drawn instance alphas per emitter, and draws that landed on unknown cover
    // cells (sheets and drops never draw on unknown cells, so unkDraw stays 0 after warm-up).
    std::atomic<float> cardAlphaSum{ 0.0f };
    std::atomic<float> farAlphaSum{ 0.0f };
    std::atomic<float> dropAlphaSum{ 0.0f };
    std::atomic<float> splashAlphaSum{ 0.0f };
    std::atomic<int> unkDraw{ 0 };
    std::atomic<float> radLumMean{ 0.0f };
    std::atomic<float> radLumMax{ 0.0f };
    std::atomic<float> alphaMean{ 0.0f };
    std::atomic<float> widthPxMean{ 0.0f };
    std::atomic<float> lengthPxMean{ 0.0f };

    // Floating checks of the look test (-rain_floatcheck): bad / checked, and how many records are mid ring.
    std::atomic<int> splashFloatBad{ 0 };
    std::atomic<int> splashFloatChecked{ 0 };
    std::atomic<int> splashMid{ 0 };
    std::atomic<int> dropFloatBad{ 0 };
    std::atomic<int> dropFloatChecked{ 0 };
    // Ends that are not floating by design, counted apart: stopped by the cover above, no surface in the column,
    // or a steep sample - a wall the straight-down probe would run parallel to. A steep sample below the slab
    // bottom never reaches a wall (the drop ends at the slab bottom), so it counts as a slab end.
    std::atomic<int> dropFloatCeiling{ 0 };
    std::atomic<int> dropFloatSlab{ 0 };
    std::atomic<int> dropFloatSteep{ 0 };
    // How far the steep ends lie from the wall plane they ended on (m): mean, 90th percentile, largest.
    std::atomic<float> dropFloatSteepGapMean{ 0.0f };
    std::atomic<float> dropFloatSteepGapP90{ 0.0f };
    std::atomic<float> dropFloatSteepGapMax{ 0.0f };
};

class RainDropEmitter;
class RainSplashEmitter;
class RainSprayEmitter;
class RainPatchEmitter;
class RainCardEmitter;
class RainLayerEmitter;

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
    const RainProfile& LoadedProfile() const;   // what the level loaded; the default until a level stores one
    void Revert();
    bool ApplyProfileString(const std::string& s);   // false = not applied

    void Start(float seconds);
    void Stop(float seconds);
    void SetIntensity(float value);   // sets profile intensity (the ramp of RAIN_DESIGN.md 15 is not implemented)

    float Intensity() const;
    RainDropEmitter* Drops() const { return drops; }
    RainCardEmitter* Cards() const { return cards; }
    RainCardEmitter* FarCards() const { return farCards; }
    bool IsSheltered(const glm::vec3& p) const;
    float OutdoorFactor() const;
    bool TexturesReady() const;   // both emitters' atlas textures are uploaded (look test: the wait starts here)

    RainDebugFlags debug;
    RainStats stats;

    // Used by the emitter (game thread only, between the snapshot and ParticleSystem::AsyncUpdate()):
    const RainProfile& FrameProfile() const;
    const RainWeather& Weather() const;
    const RainCover& Cover() const;
    RainLightCache& LightCache();   // cleared each AsyncUpdate, filled by the emitters' Update

private:
    mutable std::mutex profileMutex;
    RainProfile profile;
    RainProfile loadedProfile;
    RainProfile frameProfile;

    RainWeather weather;
    RainLightCache lightCache;
    RainCover cover;
    RainDropEmitter* drops = nullptr;
    RainSplashEmitter* splashes = nullptr;
    RainSprayEmitter* spray = nullptr;
    RainPatchEmitter* patches = nullptr;
    RainCardEmitter* cards = nullptr;
    RainCardEmitter* farCards = nullptr;
    RainLayerEmitter* layers = nullptr;
    double lastRebaseCheck = 0;
};
