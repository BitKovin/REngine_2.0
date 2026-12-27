#include "RainSprayEmitter.h"
#include "RainSystem.h"
#include "RainDropEmitter.h"
#include "RainLighting.h"
#include "RainSprite.h"

#include <Camera.h>
#include <MathHelper.hpp>

#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    constexpr uint32_t kSpraySalt = 0x53505259;   // "SPRY": keeps the spray hashes apart from the splashes'

    // Puffs per m^2 of hard ground per second at full strength; each landing that could carry one is picked with
    // the chance that gives this rate, so the spray stays even where the drops thin out with distance.
    constexpr float kPuffRate = 1.8f;
    constexpr float kIntensityStart = 0.45f;      // none in light rain ...
    constexpr float kIntensityFull = 0.85f;       // ... all of it in a downpour

    // A puff lives this long (s); a landing record is kept for 0.4 s, so it cannot be longer.
    constexpr float kLifeMin = 0.3f, kLifeMax = 0.4f;
    constexpr float kWidthMin = 0.35f, kWidthMax = 1.0f;   // m, fully spread
    constexpr float kMinFreeRadius = 0.25f;       // m, flat ground needed around the landing (RainCover::FreeRadius)
    constexpr float kDriftShare = 0.15f;          // share of the wind speed the water keeps off the ground
    constexpr float kDriftMax = 0.1f;             // m
    constexpr float kNearFadeStart = 1.2f, kNearFadeEnd = 2.0f;   // m from the camera: nothing fills the screen
    constexpr float kFarFadeStart = 22.0f, kFarFadeEnd = 30.0f;   // m

    // The droplets: frames 5 and 6 of the hard ground splashes, where the crown is gone and only drops fly. A puff
    // is a few small groups of them side by side, so it reads as broken spatter and never as one big splash. Their
    // ground contact sits at (0.5, 0.78) of the cell.
    constexpr int kDropletFrame = 5;              // the first of the two, of 8
    constexpr int kGroups = 3;
    constexpr float kGroupSize = 0.5f;            // of the puff's width
    constexpr float kGroupSpread = 0.3f;          // groups stand this far to either side, of the puff's width
    constexpr float kContactBelowCentre = 0.28f;  // of the quad's height
    constexpr float kDropletAlpha = 2.0f;         // the flying drops are a few faint texels: lifted
    constexpr float kDropletRise = 0.2f;          // m
    constexpr float kStretchMin = 1.3f, kStretchMax = 2.6f;   // taller than wide: the ring of drops becomes a jump

    // The fine water between them: a small torn tile of rain_mist.png, very faint.
    constexpr const char* kWispTexture = "GameData/textures/particles/rain/rain_mist.png";
    constexpr float kWispAlpha = 0.06f;
    constexpr float kWispAspect = 0.55f;          // height / width: low
    constexpr float kWispBottom = 0.2f;           // the tile's puff ends this far below its centre, of the height
    constexpr float kWispRise = 0.12f;            // m
}

RainSprayEmitter::RainSprayEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_rain_spray";
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainSprayEmitter::SetLook(const std::string& look)
{
    dropletTexture = "GameData/textures/particles/rain/" + look + "/rain_splashes.png";
}

bool RainSprayEmitter::TextureReady() const
{
    return RainSprite::Ready(AssetRegistry::GetTextureFromFile(dropletTexture))
           && RainSprite::Ready(AssetRegistry::GetTextureFromFile(kWispTexture));
}

void RainSprayEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();

    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const float strength = p.groundSpray * glm::smoothstep(kIntensityStart, kIntensityFull, weather.Intensity());
    const float landingRate = RainDropEmitter::NearLandingRate(weather, p, 1.0f) / (RainCover::CELL * RainCover::CELL);

    if (strength > 0.0f && landingRate > 0.0f && weather.IsOn() && owner->Drops() != nullptr)
    {
        RainLightParams lightParams;
        lightParams.kAmbient = p.kAmbient;
        lightParams.kBack = p.kBack;
        lightParams.kForward = p.kForward;
        lightParams.glintCap = p.glintCap;
        lightParams.flipDirection = owner->debug.flipLight;

        const glm::vec3 cam = Camera::position;
        const glm::vec2 wind = weather.WindAt(weather.Time());

        landings.clear();
        owner->Drops()->CollectLandings(landings);
        for (const RainLanding& l : landings)
        {
            if (l.mid || l.freeRadius < kMinFreeRadius || !RainCover::IsHard(l.surface))
                continue;
            const uint32_t seed = RainHash::Hash(l.seed, kSpraySalt);
            const float life = kLifeMin + (kLifeMax - kLifeMin) * RainHash::U01(RainHash::Hash(seed, 1));
            if (l.age >= life)
                continue;

            const float dH = glm::length(glm::vec2(l.point.x - cam.x, l.point.z - cam.z));
            const float share = RainDropEmitter::SingleSplashShare(p, dH);
            const float chance = kPuffRate * strength / std::max(landingRate * share, 1e-3f);
            if (RainHash::U01(RainHash::Hash(seed, 2)) >= chance)
                continue;

            const float fade = glm::smoothstep(kNearFadeStart, kNearFadeEnd, glm::length(l.point - cam))
                               * (1.0f - glm::smoothstep(kFarFadeStart, kFarFadeEnd, dH));
            const float u = l.age / life;
            const float left = 1.0f - u;

            Puff puff;
            puff.alpha = fade * glm::smoothstep(0.0f, 0.1f, u) * left * std::sqrt(left) * p.visibility * l.cellFade;
            if (puff.alpha < 0.01f)
                continue;
            // As wide as the flat ground around the landing carries: half of it, plus the drift, stays on it.
            const float widest = std::min(kWidthMax, 2.0f * l.freeRadius + 0.2f);
            const float full = kWidthMin + (widest - kWidthMin) * RainHash::U01(RainHash::Hash(seed, 3));
            puff.width = full * (0.45f + 0.55f * std::sqrt(u));
            puff.rise = 1.0f - left * left;
            if (!Camera::frustum.IsSphereVisible(l.point, puff.width))
                continue;

            glm::vec2 drift = wind * (kDriftShare * l.age);
            const float length = glm::length(drift);
            if (length > kDriftMax)
                drift *= kDriftMax / length;

            puff.ground = l.point;
            puff.drift = glm::vec3(drift.x, 0.0f, drift.y);
            const glm::vec3 shadePos = l.point + glm::vec3(0.0f, 0.15f, 0.0f);
            puff.radiance = RainLighting::Shade(owner->LightCache().Get(shadePos), shadePos, cam, p.gDrop, lightParams)
                            * p.splashBright;
            puff.seed = RainHash::Hash(seed, 4);
            puff.col = static_cast<uint8_t>(kDropletFrame + (u < 0.5f ? 0 : 1));
            puff.wisp = static_cast<uint8_t>(2 + RainHash::Hash(seed, 5) % 2);
            building.push_back(puff);
        }
    }

    owner->stats.spray = static_cast<int>(building.size());
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }
    updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // A test, not part of the rain's cost: after the timing, on the frame the look test asks for.
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        CheckFloating(published);
}

void RainSprayEmitter::CheckFloating(const std::vector<Puff>& puffs) const
{
    const BodyType mask = static_cast<BodyType>(static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid));
    owner->stats.sprayFloatChecked = 0;
    owner->stats.sprayFloatBad = 0;
    // Rain comes down at a slant, so ground just under a roof edge is wet: "open above" is along the rain.
    const glm::vec2 slope = owner->Cover().Slope();
    const glm::vec3 upRain(-slope.x, 1.0f, -slope.y);
    const glm::vec3 offsets[5] = { glm::vec3(0.0f), glm::vec3(1, 0, 0), glm::vec3(-1, 0, 0), glm::vec3(0, 0, 1),
                                   glm::vec3(0, 0, -1) };
    for (const Puff& puff : puffs)
        for (const glm::vec3& o : offsets)
        {
            // Ground within 5 cm of the landing height under the puff's edge, and nothing above it up to 3 m.
            const glm::vec3 at = puff.ground + puff.drift + o * (0.5f * puff.width);
            const Physics::HitResult down = Physics::LineTrace(at + glm::vec3(0.0f, 0.3f, 0.0f),
                                                               at - glm::vec3(0.0f, 0.3f, 0.0f), mask);
            const Physics::HitResult up = Physics::LineTrace(at + glm::vec3(0.0f, 0.05f, 0.0f),
                                                             at + upRain * 3.0f, mask);
            ++owner->stats.sprayFloatChecked;
            if (!down.hasHit || std::abs(down.position.y - at.y) > 0.05f || up.hasHit)
                ++owner->stats.sprayFloatBad;
        }
}

void RainSprayEmitter::PreFinalize()
{
    const auto t0 = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(scratch);   // hand this frame's puffs over without copying them
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec3 camRight = MathHelper::GetRightVector(Camera::finalizedRotation);

    dropletInstances.clear();
    wispInstances.clear();
    float alphaSum = 0.0f;

    for (const Puff& puff : scratch)
    {
        const glm::vec3 base = puff.ground + puff.drift;
        const glm::vec3 rgb = RainLighting::ApplyFog(puff.radiance, glm::length(base - cam));

        const float side = kGroupSize * puff.width;
        const glm::vec3 across = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), cam - base));
        for (int i = 0; i < kGroups; ++i)
        {
            const uint32_t h = RainHash::Hash(puff.seed, static_cast<uint32_t>(i));
            // One group per third of the width, each lifted its own amount.
            const float x = (static_cast<float>(i - 1) + (RainHash::U01(h) - 0.5f)) * kGroupSpread * puff.width;
            const float lift = kDropletRise * puff.rise * RainHash::U01(RainHash::Hash(h, 1));
            const float height = side * glm::mix(kStretchMin, kStretchMax, RainHash::U01(RainHash::Hash(h, 2)));
            InstanceData droplets = RainSprite::Upright(
                base + across * x + glm::vec3(0.0f, kContactBelowCentre * height + lift, 0.0f), side, height, cam, camRight);
            droplets.Color = glm::vec4(rgb, kDropletAlpha * puff.alpha);
            const bool mirrored = (h & 1) != 0;
            droplets.UvPositionAndScale = RainSprite::WithGaze(glm::vec4((puff.col + (mirrored ? 1 : 0)) / 8.0f, ((h >> 1) % 3) / 8.0f,
                                                                         (mirrored ? -1.0f : 1.0f) / 8.0f, 1.0f / 8.0f), h >> 8);
            dropletInstances.push_back(droplets);
            alphaSum += puff.alpha;
        }

        const float height = puff.width * kWispAspect;
        InstanceData wisp = RainSprite::Upright(
            base + glm::vec3(0.0f, kWispBottom * height + kWispRise * puff.rise, 0.0f), puff.width, height, cam, camRight);
        wisp.Color = glm::vec4(rgb, kWispAlpha * puff.alpha);
        wisp.UvPositionAndScale = RainSprite::WithGaze(glm::vec4(puff.wisp / 4.0f, 0.0f, 1.0f / 4.0f, 1.0f), puff.seed);
        wispInstances.push_back(wisp);

        alphaSum += wisp.Color.a;
    }

    owner->stats.sprayAlphaSum = alphaSum;
    owner->stats.sprayUpdateMs = updateMs
        + std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainSprayEmitter::FinalizeFrameData()
{
    dropletCommand.Instances.swap(dropletInstances);
    RainSprite::Commit(dropletCommand, dropletTexture, PixelShader);
    wispCommand.Instances.swap(wispInstances);
    RainSprite::Commit(wispCommand, kWispTexture, PixelShader);
    dropletCommand.Water = wispCommand.Water = RainDrawCommand::WaterOf(owner->FrameProfile());
    SyncCommandFlags(dropletCommand);
    SyncCommandFlags(wispCommand);
}

// Nothing to draw adds no command, so with the spray off the frame's draw list is as without it.
void RainSprayEmitter::CollectDrawCommands(std::vector<IDrawCommand*>& out)
{
    if (!wispCommand.Instances.empty())
        out.push_back(&wispCommand);
    if (!dropletCommand.Instances.empty())
        out.push_back(&dropletCommand);
}
