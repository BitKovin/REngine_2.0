#include "RainDropEmitter.h"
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
    inline int32_t PosMod(int32_t a, int32_t m) { return ((a % m) + m) % m; }

    // One band's settings (spec 7.2).
    struct BandSettings
    {
        int nb = 8;            // wrap size, even
        int layers = 2;        // K
        float slabAbove = 2.0f;
        float slabBelow = 2.0f;
        uint32_t salt = 0;
        float densityScale = 1.0f;
    };

    BandSettings BandSettingsOf(uint8_t band, const RainProfile& p)
    {
        BandSettings b;
        if (band == 0)
        {
            // The drop grid IS the cover grid: wrap just past the near range.
            b.nb = std::min(90, 2 * static_cast<int>(std::ceil((p.nearRange + 1.5f) / RainCover::CELL)));
            b.slabAbove = p.slabAbove;
            b.slabBelow = p.slabBelow;
            b.layers = 8;      // enough slots for a dense downpour (density fraction 1 = 32 drops per m^2 column)
            b.salt = 0;
            b.densityScale = 1.0f;
        }
        else
        {
            b.nb = 8;
            b.slabAbove = 2.0f;
            b.slabBelow = 2.0f;
            b.salt = 0xB0CE;
            b.densityScale = p.bokehDensity;
        }
        return b;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// CameraHeightHistory
// ---------------------------------------------------------------------------------------------------------------

void CameraHeightHistory::Reset(double t, float y)
{
    head = 0;
    count = 0;
    lastPush = t - 1.0;   // let the next Push store even if t jumped
    Push(t, y);
}

void CameraHeightHistory::Push(double t, float y)
{
    if (count > 0 && t - lastPush < 0.05)
        return;
    const int write = (head + count) % CAP;
    times[write] = t;
    ys[write] = y;
    if (count < CAP)
        ++count;
    else
        head = (head + 1) % CAP;   // overwrite the oldest
    lastPush = t;
}

float CameraHeightHistory::At(double t) const
{
    if (count == 0)
        return 0.0f;
    if (t <= times[head])
        return ys[head];
    const int lastIdx = (head + count - 1) % CAP;
    if (t >= times[lastIdx])
        return ys[lastIdx];
    // Binary search over the logical (time-sorted) order.
    int lo = 0, hi = count - 1;
    while (hi - lo > 1)
    {
        const int mid = (lo + hi) / 2;
        if (times[idx(mid)] <= t)
            lo = mid;
        else
            hi = mid;
    }
    const double t0 = times[idx(lo)], t1 = times[idx(hi)];
    const float f = static_cast<float>((t - t0) / (t1 - t0));
    return ys[idx(lo)] * (1.0f - f) + ys[idx(hi)] * f;
}

// ---------------------------------------------------------------------------------------------------------------
// RainDropEmitter
// ---------------------------------------------------------------------------------------------------------------

RainDropEmitter::RainDropEmitter(RainSystem* owner)
    : owner(owner)
{
    PixelShader = "fs_unlit";
    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;
    ParticleCulling = false;
    SetLook("heavy");
}

void RainDropEmitter::SetLook(const std::string& look)
{
    texture = "GameData/textures/particles/rain/" + look + "/rain_streaks.png";
}

void RainDropEmitter::Update(float dt)
{
    const auto t0 = std::chrono::steady_clock::now();

    building.clear();

    // Teleport detection: the history is only valid while the camera stays put.
    if (!hasLastCamPos || glm::length(Camera::position - lastCamPos) > 4.0f)
        history.Reset(owner->Weather().Time(), Camera::position.y);
    lastCamPos = Camera::position;
    hasLastCamPos = true;
    if (!owner->debug.freeze)
        history.Push(owner->Weather().Time(), Camera::position.y);

    if (owner->debug.nearBand)
        SimulateBand(0, dt);
    if (owner->debug.bokehBand)
        SimulateBand(1, dt);

    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        published.swap(building);
    }

    owner->stats.updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainDropEmitter::SimulateBand(uint8_t band, float dt)
{
    const RainProfile& p = owner->FrameProfile();
    const RainWeather& weather = owner->Weather();
    const RainCover& cover = owner->Cover();

    const BandSettings bs = BandSettingsOf(band, p);
    const float dens = weather.DensityFraction() * bs.densityScale;
    if (!weather.IsOn() || dens <= 0.0f)
    {
        if (band == 0)
            owner->stats.nearDrops = 0;
        else
            owner->stats.bokehDrops = 0;
        return;   // publish nothing for this band
    }

    const glm::vec2 s = cover.Slope();
    const glm::vec3 cam = Camera::position;
    const glm::vec2 camH = cover.ToRainSpace(cam);
    const int32_t ccx = static_cast<int32_t>(std::floor(camH.x / RainCover::CELL));
    const int32_t ccz = static_cast<int32_t>(std::floor(camH.y / RainCover::CELL));

    const double t = weather.Time();
    const float Ls = RainWeather::LambdaStorm();
    const float L = weather.Lambda();
    const double TAU = glm::two_pi<double>();

    RainLightParams lightParams;
    lightParams.kAmbient = p.kAmbient;
    lightParams.kBack = p.kBack;
    lightParams.kForward = p.kForward;
    lightParams.glintCap = p.glintCap;
    lightParams.flipDirection = owner->debug.flipLight;

    const int halfNb = bs.nb / 2;
    const size_t countBefore = building.size();   // both bands share `building`

    for (int a = 0; a < bs.nb; ++a)
        for (int b = 0; b < bs.nb; ++b)
            for (int k = 0; k < bs.layers; ++k)
            {
                // Absolute cell this wrap slot holds; stable while the camera stays in the window.
                const int32_t ix = ccx - halfNb + PosMod(a - (ccx - halfNb), bs.nb);
                const int32_t iz = ccz - halfNb + PosMod(b - (ccz - halfNb), bs.nb);

                const uint32_t seed = RainHash::Hash(RainHash::Hash(RainHash::Cell(ix, iz), static_cast<uint32_t>(k)), bs.salt);
                const float rank = RainHash::U01(RainHash::Hash(seed, 1));

                // Drop diameter, fixed per slot so nothing jumps when R ramps. What we see of rain is weighted by drop
                // cross-section (D^2 x MP number density), so the sample is gamma(3) around the storm lambda.
                const float E = -std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(seed, 2)))
                              - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(seed, 14)))
                              - std::log(1.0f - 0.999f * RainHash::U01(RainHash::Hash(seed, 15)));
                const float D = std::clamp(0.5f + E / Ls, 0.5f, 4.5f);   // mm
                // Turn the storm distribution into R's (ratio of the two gamma(3) densities).
                const float ratio = L / Ls;
                const float accept = std::exp(-(L - Ls) * (D - 0.5f)) * ratio * ratio * ratio;
                const float thr = std::min(1.0f, dens * accept);
                if (rank >= thr)
                    continue;
                const float slotFade = std::clamp((thr - rank) / 0.03f, 0.0f, 1.0f);

                const float v = RainWeather::FallSpeed(D);
                const float Hs = bs.slabAbove + bs.slabBelow;
                const float P = Hs / v + 0.25f;   // cycle period, 0.25 s rest (splash in phase 2)

                const float phi = RainHash::U01(RainHash::Hash(seed, 3));
                const double cyc = t / P + phi;
                const double n = std::floor(cyc);
                const float tau = static_cast<float>(cyc - n) * P;
                const double tStart = t - tau;

                const uint32_t cs = RainHash::Hash(seed, static_cast<uint32_t>(n));
                const glm::vec2 h = (glm::vec2(static_cast<float>(ix), static_cast<float>(iz))
                                     + glm::vec2(0.05f + 0.9f * RainHash::U01(RainHash::Hash(cs, 4)),
                                                 0.05f + 0.9f * RainHash::U01(RainHash::Hash(cs, 5)))) * RainCover::CELL;

                const RainCoverSample* smp = cover.Find(static_cast<int32_t>(std::floor(h.x / RainCover::CELL)),
                                                        static_cast<int32_t>(std::floor(h.y / RainCover::CELL)));
                if (smp == nullptr)
                    continue;   // unknown cover: no rain

                const float baseY = history.At(tStart);
                const float y0 = baseY + bs.slabAbove;
                const float yBot = baseY - bs.slabBelow;
                const float yEnd = (smp->flags & RC_HIT) ? std::max(smp->landY, yBot) : yBot;
                const float y = y0 - v * tau;
                if (y0 <= yEnd || y <= yEnd)
                    continue;   // covered above the slab, or already landed

                const glm::vec2 Wc = weather.WindAt(tStart);
                const float th = static_cast<float>(TAU) * RainHash::U01(RainHash::Hash(seed, 7));
                const glm::vec2 tv = glm::vec2(std::cos(th), std::sin(th)) * std::tan(glm::radians(2.5f))
                                     * RainHash::U01(RainHash::Hash(seed, 6));
                const glm::vec2 si = Wc / v + tv;   // this drop's slope (wind + turbulence)

                const glm::vec3 end(h.x - s.x * yEnd, yEnd, h.y - s.y * yEnd);   // landing point on the traced column
                const glm::vec3 head(end.x - si.x * (y - yEnd), y, end.z - si.y * (y - yEnd));
                const glm::vec3 axis = glm::normalize(glm::vec3(si.x * v, -v, si.y * v));

                RainDrop drop;
                drop.head = head;
                drop.axis = axis;
                drop.band = band;

                if (band == 0)
                {
                    const float dH = glm::length(glm::vec2(head.x - cam.x, head.z - cam.z));
                    const float r1 = p.nearRange + (RainHash::U01(RainHash::Hash(seed, 8)) * 2.0f - 1.0f);
                    const float r0 = r1 - 4.0f;
                    // Band D is 0.6-14 m (RAIN_DESIGN.md section 4); closer drops are the bokeh
                    // band's job - crisp lines that close look wrong.
                    const float fade = (1.0f - glm::smoothstep(r0, r1, dH))
                                       * glm::smoothstep(0.6f, 1.2f, glm::length(head - cam))
                                       * glm::smoothstep(0.0f, 1.0f, y0 - y);
                    drop.length = std::clamp(v * p.exposure, p.lenMin, p.lenMax);
                    drop.coreWidth = D * 0.001f * p.dropWidth;
                    drop.tile = static_cast<uint8_t>(RainHash::Hash(seed, 9) % 5);
                    drop.alpha = p.dropAlpha * p.visibility * slotFade * fade;
                }
                else
                {
                    // Under cover = no bokeh drop.
                    if ((smp->flags & RC_HIT) && !(smp->landY < y))
                        continue;
                    const float d3 = glm::length(head - cam);
                    const float fade = glm::smoothstep(0.25f, 0.45f, d3) * (1.0f - glm::smoothstep(1.1f, 1.5f, d3));
                    drop.length = std::clamp(v * p.exposure * 1.6f, 0.4f, 1.2f);
                    drop.coreWidth = 0.02f + 0.02f * RainHash::U01(RainHash::Hash(seed, 10));
                    drop.tile = static_cast<uint8_t>(5 + RainHash::Hash(seed, 9) % 2);
                    drop.alpha = p.bokehAlpha * (0.4f + 0.6f * RainHash::U01(RainHash::Hash(seed, 13)))
                                 * p.visibility * slotFade * fade;
                }

                if (drop.alpha < 0.002f)
                    continue;

                drop.radiance = RainLighting::Shade(drop.head - drop.axis * (drop.length * 0.5f), cam, p.gDrop, lightParams);
                building.push_back(drop);
            }

    const int added = static_cast<int>(building.size() - countBefore);
    if (band == 0)
        owner->stats.nearDrops = added;
    else
        owner->stats.bokehDrops = added;

    if (band == 0)
    {
        // Luminance and alpha stats over the band-0 drops added this call.
        float lumSum = 0.0f, lumMax = 0.0f, alphaSum = 0.0f;
        for (size_t i = countBefore; i < building.size(); ++i)
        {
            const glm::vec3& c = building[i].radiance;
            const float lum = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
            lumSum += lum;
            lumMax = std::max(lumMax, lum);
            alphaSum += building[i].alpha;
        }
        owner->stats.radLumMean = added > 0 ? lumSum / static_cast<float>(added) : 0.0f;
        owner->stats.radLumMax = lumMax;
        owner->stats.alphaMean = added > 0 ? alphaSum / static_cast<float>(added) : 0.0f;
    }
}

void RainDropEmitter::PreFinalize()
{
    const auto t0 = std::chrono::steady_clock::now();

    std::vector<RainDrop> drops;
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        drops = published;
    }

    const glm::vec3 cam = Camera::finalizedPosition;
    const glm::vec3 rot = Camera::finalizedRotation;
    const glm::vec3 fwd = MathHelper::GetForwardVector(rot);
    const glm::vec3 right = MathHelper::GetRightVector(rot);
    const glm::vec3 up = MathHelper::GetUpVector(rot);
    const float pxK = 2.0f * std::tan(glm::radians(Camera::FOV) * 0.5f) / std::max(1, Camera::ScreenHeight);

    instances.clear();
    instances.reserve(drops.size());

    float widthPxSum = 0.0f, lengthPxSum = 0.0f;
    int band0Visible = 0;

    for (const RainDrop& d : drops)
    {
        const glm::vec3 centre = d.head - d.axis * (d.length * 0.5f);
        const glm::vec3 toC = centre - cam;
        const float dist = glm::length(toC);
        if (dist < 0.05f)
            continue;
        const glm::vec3 vdir = toC / dist;

        float core = d.coreWidth;
        float a = d.alpha;
        if (d.band == 0)
        {
            // Physical width is sub-pixel: widen to >= 1.2 px and divide the alpha (constant energy).
            const float px = dist * pxK;
            const float c2 = std::max(core, 1.2f * px);
            a *= core / c2;
            core = c2;
        }
        const float frac = d.band == 0 ? 0.22f : 0.6f;   // core fraction of the tile
        const float quadW = core / frac;

        if (!Camera::frustum.IsSphereVisible(centre, d.length * 0.5f + quadW))
            continue;

        if (d.band == 0)
        {
            // Screen-space size of this drop, in pixels.
            const float denom = std::max(dist * pxK, 1e-6f);
            widthPxSum += quadW / denom;
            lengthPxSum += d.length / denom;
            ++band0Visible;
        }

        const glm::vec3 rgb = RainLighting::ApplyFog(d.radiance, dist);

        InstanceData inst;
        if (std::abs(glm::dot(d.axis, vdir)) > 0.96f)
        {
            // Head-on: a small round dot.
            const glm::mat4 m = MathHelper::CreateBillboardMatrix(d.head, cam, fwd, right, up,
                                       glm::vec3(std::max(core * 2.0f, 1.5f * dist * pxK)), 0.0f);
            inst.model[0] = m[0];
            inst.model[1] = m[1];
            inst.model[2] = m[2];
            inst.model[3] = m[3];
            inst.UvPositionAndScale = glm::vec4(7.0f / 8.0f, 0.0f, 1.0f / 8.0f, 1.0f / 8.0f);
            a *= 0.35f;
        }
        else
        {
            // Axial billboard: +y = tail (texture top), the quad turns around the drop axis to face the camera.
            const glm::vec3 side = glm::normalize(glm::cross(d.axis, vdir));
            const glm::vec3 nrm = glm::cross(side, d.axis);
            inst.model[0] = glm::vec4(side * quadW, 0.0f);
            inst.model[1] = glm::vec4(-d.axis * d.length, 0.0f);
            inst.model[2] = glm::vec4(nrm, 0.0f);
            inst.model[3] = glm::vec4(centre, 1.0f);
            inst.UvPositionAndScale = glm::vec4(static_cast<float>(d.tile) / 8.0f, 0.0f, 1.0f / 8.0f, 1.0f);
        }
        inst.Color = glm::vec4(rgb, a);
        instances.push_back(inst);
    }

    owner->stats.widthPxMean = band0Visible > 0 ? widthPxSum / static_cast<float>(band0Visible) : 0.0f;
    owner->stats.lengthPxMean = band0Visible > 0 ? lengthPxSum / static_cast<float>(band0Visible) : 0.0f;
    owner->stats.instances = static_cast<int>(instances.size());
    owner->stats.preFinalizeMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RainDropEmitter::FinalizeFrameData()
{
    if (savedTextureName != texture)
    {
        savedTexture = AssetRegistry::GetTextureFromFile(texture);
        savedTextureName = texture;
    }

    rainCommand.Instances = std::move(instances);
    rainCommand.ResolvedTexture = savedTexture;
    rainCommand.IsDecal = false;
    rainCommand.PixelShader = PixelShader;
    rainCommand.BlendMode = BlendMode;

    SyncCommandFlags(rainCommand);
}
