#include "RainSplashEmitter.h"
#include "RainSystem.h"
#include "RainLighting.h"
#include "RainSprite.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <AssetRegistry.h>

#include <glm/gtc/constants.hpp>
#include <cmath>
#include <chrono>
#include <algorithm>

namespace
{
    // Flat quads sit this far along the surface normal, so they do not z-fight with the surface they land on.
    constexpr float kSplatLift = 0.005f;

    // Look-test floating check: the probe runs along the surface normal, from above the point to just below it.
    constexpr float kProbeUp = 0.3f;
    constexpr float kProbeDown = 0.1f;
    constexpr float kProbeTolerance = 0.03f;   // m, a hit further from the point is not the surface it landed on

    // Crown size in m (RAIN_DESIGN.md 8): the splash radius the landing spread was clamped against.
    inline float CrownSize(float diameterMM, const RainProfile& p)
    {
        return p.splashSize * (0.10f + 0.04f * diameterMM);
    }
}

RainSplashEmitter::RainSplashEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_rain_splash";
    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainSplashEmitter::SetLook(const std::string& look)
{
    texture = "GameData/textures/particles/rain/" + look + "/rain_splashes.png";
}

bool RainSplashEmitter::TextureReady() const
{
    // AssetRegistry's cross-thread readiness signal (AssetLoadState.h): Visual means the bgfx upload landed.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
}

void RainSplashEmitter::Update(float dt)
{
    // The splashes are built by the drop emitter's blocks (Build). After the timing there, so the traces do not show up in
    // it, and only on the frame the look test asks for: the probes are a test, not part of the rain's cost.
    owner->stats.splashUpdateMs = 0.0f;
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        CheckFloating();
}

void RainSplashEmitter::Build(const RainLanding& l, std::vector<InstanceData>& out) const
{
    const RainProfile& p = owner->FrameProfile();
    if (!p.splashes)
        return;
    const glm::vec3 cam = Camera::finalizedPosition;
    const float strength = p.visibility * l.fade * l.cellFade;
    const float S = CrownSize(l.diameter, p);
    const uint32_t seed = l.seed;
    // The flipbook frame at an age, 8 to a life.
    const auto frameAt = [&](float life) { return std::min(7, static_cast<int>(l.age / life * 8.0f)); };

    glm::vec3 radiance(-1.0f);   // of the landing point, before fog; read when the first quad needs it
    const auto push = [&](bool flat, int row, int col, float life, float side, float alpha, float angle, float radMul)
    {
        alpha *= strength;
        if (l.age >= life || alpha < 0.002f)
            return;
        if (radiance.x < 0.0f)
        {
            RainLightParams lightParams;
            lightParams.kAmbient = p.kAmbient;
            lightParams.kBack = p.kBack;
            lightParams.kForward = p.kForward;
            lightParams.glintCap = p.glintCap;
            lightParams.flipDirection = owner->debug.flipLight;
            const glm::vec3 shadePos = l.point + l.normal * 0.05f;
            radiance = RainLighting::Shade(owner->LightCache().Interpolated(shadePos), shadePos, cam, p.gSplash, lightParams)
                       * p.splashBright;
        }

        InstanceData inst;
        if (flat)
        {
            const glm::vec3 n = glm::normalize(l.normal);
            const glm::vec3 t1 = glm::normalize(glm::cross(n, std::abs(n.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f)
                                                                                   : glm::vec3(0.0f, 0.0f, 1.0f)));
            const glm::vec3 t2 = glm::cross(n, t1);
            const float c = std::cos(angle), s = std::sin(angle);
            inst.model[0] = glm::vec4((t1 * c + t2 * s) * side, 0.0f);
            inst.model[1] = glm::vec4((t2 * c - t1 * s) * side, 0.0f);
            inst.model[2] = glm::vec4(n, 0.0f);
            inst.model[3] = glm::vec4(l.point + l.normal * kSplatLift, 1.0f);
        }
        else
            // Upright billboard around world up, anchored at its base.
            inst = RainSprite::Upright(l.point + glm::vec3(0.0f, 0.28f * side, 0.0f), side, side, cam,
                                       MathHelper::GetRightVector(Camera::finalizedRotation));

        inst.Color = glm::vec4(RainLighting::ApplyFog(radiance * radMul, glm::length(l.point - cam)), alpha);
        inst.UvPositionAndScale = RainSprite::WithGaze(glm::vec4(static_cast<float>(col) / 8.0f, static_cast<float>(row) / 8.0f,
                                                                 1.0f / 8.0f, 1.0f / 8.0f), RainSprite::GazeAt(l.point));
        out.push_back(inst);
    };

    switch (l.surface)
    {
    case RS_DRY:
    case RS_PING:
    case RS_GRATE:
    {
        // Hard ground: crown (upright flipbook) + splat (flat).
        const float radMul = l.surface == RS_DRY ? 1.0f : 1.25f;
        const float crownLife = 0.15f + 0.15f * RainHash::U01(RainHash::Hash(seed, 21));
        push(false, RainHash::Hash(seed, 20) % 3, frameAt(crownLife), crownLife, S, p.splashAlpha, 0.0f, radMul);

        const float splatLife = 0.2f + 0.2f * RainHash::U01(RainHash::Hash(seed, 23));
        push(true, 4 + RainHash::Hash(seed, 22) % 2, frameAt(splatLife), splatLife, 1.2f * S, p.splatAlpha,
             static_cast<float>(glm::two_pi<double>() * RainHash::U01(RainHash::Hash(seed, 24))), radMul);
        break;
    }
    case RS_SOFT:
    case RS_FOLIAGE:
        // Soft ground: one upright puff.
        push(false, 3, frameAt(kPuffLife), kPuffLife, kPuffSize * S, p.puffAlpha, 0.0f, 1.0f);
        break;
    case RS_WATER:
    {
        // Water: one ripple (single frame, grows and fades) + the water drop itself.
        const float ripLife = 0.6f + 0.4f * RainHash::U01(RainHash::Hash(seed, 26));
        const float t = std::clamp(l.age / ripLife, 0.0f, 1.0f);
        push(true, 6, RainHash::Hash(seed, 25) % 8, ripLife, 0.03f + (p.rippleSize - 0.03f) * std::sqrt(t),
             p.rippleAlpha * std::pow(1.0f - t, 1.5f), 0.0f, 1.0f);
        push(false, 7, frameAt(0.25f), 0.25f, 0.8f * S, p.splashAlpha, 0.0f, 1.0f);
        break;
    }
    default:
        break;   // RS_NONE and unknown: no splash
    }
}

void RainSplashEmitter::CheckFloating() const
{
    const uint32_t mask = static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid);
    owner->stats.splashFloatChecked = 0;
    owner->stats.splashFloatBad = 0;
    owner->stats.splashMid = 0;

    std::vector<RainLanding> landings;
    owner->Drops()->CollectLandings(landings);
    for (const RainLanding& l : landings)
    {
        const Physics::HitResult hit = Physics::LineTrace(l.point + l.normal * kProbeUp, l.point - l.normal * kProbeDown,
                                                          static_cast<BodyType>(mask));
        const bool bad = !hit.hasHit || glm::length(hit.position - l.point) > kProbeTolerance
                         || hit.hitbody == nullptr || !hit.hitbody->IsStatic();
        ++owner->stats.splashFloatChecked;
        if (bad)
            ++owner->stats.splashFloatBad;
        if (l.mid)
            ++owner->stats.splashMid;
    }
}

void RainSplashEmitter::PreFinalize()
{
    const auto t0 = std::chrono::steady_clock::now();

    instances.clear();
    owner->Drops()->ForEachSplashes([this](const std::vector<InstanceData>& block)
    {
        instances.insert(instances.end(), block.begin(), block.end());
    });
    float alphaSum = 0.0f;
    for (const InstanceData& inst : instances)
        alphaSum += inst.Color.a;

    owner->stats.splashAlphaSum = alphaSum;
    owner->stats.splashes = static_cast<int>(instances.size());
    owner->stats.splashInstances = static_cast<int>(instances.size());
    owner->stats.splashPreFinalizeMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainSplashEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    splashCommand.Instances.swap(instances);
    // Until the async upload lands the shader binds its black fallback (Shader.cpp: SetTexture): draw nothing.
    if (tex == nullptr || tex->loadState.currentTier.load(std::memory_order_acquire) != AssetLoadTier::Visual)
    {
        splashCommand.Instances.clear();
        tex = nullptr;
    }
    splashCommand.ResolvedTexture = tex;
    splashCommand.IsDecal = false;
    splashCommand.PixelShader = PixelShader;
    splashCommand.BlendMode = BlendMode;
    splashCommand.Water = RainDrawCommand::WaterOf(owner->FrameProfile());

    SyncCommandFlags(splashCommand);
}
