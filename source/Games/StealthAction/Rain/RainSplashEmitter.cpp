#include "RainSplashEmitter.h"
#include "RainSystem.h"
#include "RainLighting.h"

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
    PixelShader = "fs_unlit";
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
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();

    if (owner != nullptr && owner->Drops() != nullptr)
    {
        const RainProfile& p = owner->FrameProfile();
        if (p.splashes)
        {
            RainLightParams lightParams;
            lightParams.kAmbient = p.kAmbient;
            lightParams.kBack = p.kBack;
            lightParams.kForward = p.kForward;
            lightParams.glintCap = p.glintCap;
            lightParams.flipDirection = owner->debug.flipLight;

            const glm::vec3 cam = Camera::position;

            auto push = [&](const RainLanding& l, bool flat, uint8_t row, uint8_t col, float life,
                            float side, float alpha, float angle, float radMul)
            {
                if (l.age >= life || alpha < 0.002f)
                    return;
                SplashRecord r;
                r.point = l.point;
                r.normal = l.normal;
                const glm::vec3 shadePos = l.point + l.normal * 0.05f;
                r.radiance = RainLighting::Shade(owner->LightCache().Get(shadePos), shadePos, cam, p.gSplash, lightParams)
                             * radMul * p.splashBright;
                r.side = side;
                r.alpha = alpha * p.visibility * l.fade * l.cellFade;
                r.angle = angle;
                r.flat = flat;
                r.mid = l.mid;
                r.row = row;
                r.col = col;
                if (r.alpha >= 0.002f)
                    building.push_back(r);
            };

            for (const RainLanding& l : owner->Drops()->Landings())
            {
                const float S = CrownSize(l.diameter, p);
                const uint32_t seed = l.seed;
                switch (l.surface)
                {
                case RS_DRY:
                case RS_PING:
                case RS_GRATE:
                {
                    // Hard ground: crown (upright flipbook) + splat (flat).
                    const float radMul = (l.surface == RS_PING || l.surface == RS_GRATE) ? 1.25f : 1.0f;
                    const float crownLife = 0.15f + 0.15f * RainHash::U01(RainHash::Hash(seed, 21));
                    const uint8_t crownFrame = static_cast<uint8_t>(std::min(7, static_cast<int>(l.age / crownLife * 8.0f)));
                    push(l, false, static_cast<uint8_t>(RainHash::Hash(seed, 20) % 3), crownFrame,
                         crownLife, S, p.splashAlpha, 0.0f, radMul);

                    const float splatLife = 0.2f + 0.2f * RainHash::U01(RainHash::Hash(seed, 23));
                    const uint8_t splatFrame = static_cast<uint8_t>(std::min(7, static_cast<int>(l.age / splatLife * 8.0f)));
                    push(l, true, static_cast<uint8_t>(4 + RainHash::Hash(seed, 22) % 2), splatFrame,
                         splatLife, 1.2f * S, p.splatAlpha,
                         static_cast<float>(glm::two_pi<double>() * RainHash::U01(RainHash::Hash(seed, 24))), radMul);
                    break;
                }
                case RS_SOFT:
                case RS_FOLIAGE:
                {
                    // Soft ground: one upright puff.
                    push(l, false, 3, static_cast<uint8_t>(std::min(7, static_cast<int>(l.age / 0.15f * 8.0f))),
                         0.15f, 0.8f * S, p.puffAlpha, 0.0f, 1.0f);
                    break;
                }
                case RS_WATER:
                {
                    // Water: one ripple (single frame, grows and fades) + the water drop itself.
                    const float ripLife = 0.6f + 0.4f * RainHash::U01(RainHash::Hash(seed, 26));
                    const float t = std::clamp(l.age / ripLife, 0.0f, 1.0f);
                    const float ripSide = 0.03f + (p.rippleSize - 0.03f) * std::sqrt(t);
                    push(l, true, 6, static_cast<uint8_t>(RainHash::Hash(seed, 25) % 8),
                         ripLife, ripSide, p.rippleAlpha * std::pow(1.0f - t, 1.5f), 0.0f, 1.0f);

                    push(l, false, 7, static_cast<uint8_t>(std::min(7, static_cast<int>(l.age / 0.25f * 8.0f))),
                         0.25f, 0.8f * S, p.splashAlpha, 0.0f, 1.0f);
                    break;
                }
                default:
                    break;   // RS_NONE and unknown: no splash
                }
            }
        }
    }

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }

    owner->stats.splashes = static_cast<int>(published.size());
    owner->stats.splashUpdateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // After the timing above, so the traces do not show up in splashUpdateMs, and only on the frame the look
    // test asks for: the probes are a test, not part of the rain's cost.
    if (owner->debug.floatCheck && owner->debug.floatProbe)
        CheckFloating(published);
}

void RainSplashEmitter::CheckFloating(const std::vector<SplashRecord>& records) const
{
    const uint32_t mask = static_cast<uint32_t>(BodyType::World) | static_cast<uint32_t>(BodyType::Liquid);
    owner->stats.splashFloatChecked = 0;
    owner->stats.splashFloatBad = 0;
    owner->stats.splashMid = 0;

    for (const SplashRecord& r : records)
    {
        const Physics::HitResult hit = Physics::LineTrace(r.point + r.normal * kProbeUp,
                                                          r.point - r.normal * kProbeDown,
                                                          static_cast<BodyType>(mask));
        const bool bad = !hit.hasHit || glm::length(hit.position - r.point) > kProbeTolerance
                         || hit.hitbody == nullptr || !hit.hitbody->IsStatic();
        ++owner->stats.splashFloatChecked;
        if (bad)
            ++owner->stats.splashFloatBad;
        if (r.mid)
            ++owner->stats.splashMid;
    }
}

void RainSplashEmitter::PreFinalize()
{
    const auto t0 = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(scratch);   // hand this frame's records over without copying them
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec3 camRight = MathHelper::GetRightVector(Camera::finalizedRotation);
    const glm::vec3 up(0.0f, 1.0f, 0.0f);

    instances.clear();
    instances.reserve(scratch.size());
    float splashAlphaSum = 0.0f;

    for (const SplashRecord& r : scratch)
    {
        InstanceData inst;

        if (r.flat)
        {
            const glm::vec3 centre = r.point + r.normal * kSplatLift;
            if (!Camera::frustum.IsSphereVisible(centre, r.side))
                continue;

            const glm::vec3 n = glm::normalize(r.normal);
            glm::vec3 t1 = glm::normalize(glm::cross(n, std::abs(n.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f)
                                                                              : glm::vec3(0.0f, 0.0f, 1.0f)));
            const glm::vec3 t2 = glm::cross(n, t1);
            const float c = std::cos(r.angle), s = std::sin(r.angle);
            const glm::vec3 rt = t1 * c + t2 * s;
            const glm::vec3 ut = -t1 * s + t2 * c;

            inst.model[0] = glm::vec4(rt * r.side, 0.0f);
            inst.model[1] = glm::vec4(ut * r.side, 0.0f);
            inst.model[2] = glm::vec4(n, 0.0f);
            inst.model[3] = glm::vec4(centre, 1.0f);
        }
        else
        {
            // Upright billboard around world up, anchored at its base.
            const glm::vec3 centre = r.point + up * (0.28f * r.side);
            if (!Camera::frustum.IsSphereVisible(centre, r.side))
                continue;

            glm::vec3 toCam = cam - r.point;
            toCam.y = 0.0f;
            if (glm::length(toCam) < 1e-4f)
                toCam = camRight;
            const glm::vec3 dir = glm::normalize(toCam);
            const glm::vec3 right = glm::normalize(glm::cross(up, dir));

            inst.model[0] = glm::vec4(right * r.side, 0.0f);
            inst.model[1] = glm::vec4(up * r.side, 0.0f);
            inst.model[2] = glm::vec4(dir, 0.0f);
            inst.model[3] = glm::vec4(centre, 1.0f);
        }

        const float dist = glm::length(r.point - cam);
        const glm::vec3 rgb = RainLighting::ApplyFog(r.radiance, dist);
        // Additive comparison aid (-rain_additive): premultiply so the added energy matches the alpha blend.
        inst.Color = owner->debug.additive ? glm::vec4(rgb * r.alpha, r.alpha) : glm::vec4(rgb, r.alpha);
        inst.UvPositionAndScale = glm::vec4(static_cast<float>(r.col) / 8.0f, static_cast<float>(r.row) / 8.0f,
                                            1.0f / 8.0f, 1.0f / 8.0f);
        instances.push_back(inst);
        splashAlphaSum += r.alpha;
    }

    owner->stats.splashAlphaSum = splashAlphaSum;
    owner->stats.splashInstances = static_cast<int>(instances.size());
    owner->stats.splashPreFinalizeMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainSplashEmitter::FinalizeFrameData()
{
    // The registry frees textures at a level change, so a kept pointer can dangle: re-fetch by path every frame.
    Texture* tex = AssetRegistry::GetTextureFromFile(texture);
    splashCommand.Instances = std::move(instances);
    // Until the async upload lands the shader binds its black fallback (Shader.cpp: SetTexture): draw nothing.
    if (tex == nullptr || tex->loadState.currentTier.load(std::memory_order_acquire) != AssetLoadTier::Visual)
    {
        splashCommand.Instances.clear();
        tex = nullptr;
    }
    splashCommand.ResolvedTexture = tex;
    splashCommand.IsDecal = false;
    splashCommand.PixelShader = PixelShader;
    splashCommand.BlendMode = owner->debug.additive ? BgfxStateManager::Blend::Additive : BlendMode;

    SyncCommandFlags(splashCommand);
}
