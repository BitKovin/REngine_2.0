// Rain.cpp
// --------
// Cascaded rain: ~200 streaks and splashes from 1,600 stateless slots, plus up to 64 splash patches. One file, like Fog.cpp.
// Spawn the "rain" entity the same way as "fog".
//
// HOW IT PLUGS IN
//   RainEmitter / RainPatchEmitter are ParticleEmitters that skip the usual particle routine: every frame Update() builds the
//   whole `Particles` array from scratch (scratch vector + swap under particlesMutex) and returns without calling
//   ParticleEmitter::Update. SnapshotParticles, the BuildInstances jobs (cull off, lightvol lighting on), PreFinalize,
//   FinalizeFrameData and the instanced billboard draw then run unchanged. RainWorld is the only code that calls physics:
//   three camera-following 32 x 32 grids (0.5 / 2 / 8 m cells) in a rain-sheared space, filled lazily by
//   Physics::SphereTrace (fine) and Physics::ShapeTrace with a box (coarse, conservative) under a per-frame microsecond budget.
//   Every cell stores the coordinates it belongs to, so a lookup can never return data for the wrong place.
//
// ONE OPTIONAL ENGINE EDIT (thin streaks; without it define RAIN_USE_ASPECT 0 below: square quads, more overdraw)
//   ParticleEmitter.h, struct Particle:     float Aspect = 1.0f;      // width / height, default changes nothing else
//   ParticleEmitter.cpp, BuildInstances:    vec3(particle.Size)  ->  vec3(particle.Size * particle.Aspect, particle.Size, particle.Size)
//
// TEXTURES (paths are set in the emitter constructors). Both atlases are 8 x 4 tiles; assumes uv = uv * scale + offset.
//   drops atlas   tile 0 = streak (head at the bottom, fading toward the top, drawn vertically).
//                 tiles 1-24 = splash frames, 6 per class: dry 1-6, ping (metal/glass/ice) 7-12, soft (dirt/grass/wood) 13-18,
//                 water ripples 19-24 (drawn flat on the surface).
//   patch atlas   row r = the 8 frames of one class (dry, ping, soft, water); each frame is a cluster of 5-8 splashes at
//                 different stages.
//
// SETUP
//   SetLevelBounds(yMin, yMax)  lowest floor and highest RAIN blocker (not the sky shell). Default -100..300; keep it tight
//                               (height is 16 bit over this range: 400 m gives 0.6 cm).
//   Dirty(min, max)             doors, destruction, streaming. OnTeleport() on camera cuts (jumps over 4 m are detected anyway).
//   Prime()                     loading screens, once camera and physics are valid.
//   IndoorFactor()              0 outdoors .. 1 covered: audio and fog. Geometry does not need it, it culls itself.
//
// CHECK ON FIRST RUN (could not be verified from headers alone)
//   Splashes float ~10 cm        HitResult::position is assumed to be the surface contact point (as UpdateParticle assumes).
//   Coarse cells wrong in 1 axis ToPhysics must not permute axes: the cast box is (cell, 0.1, cell).
//   Rain jumps during turns      position comes from Camera::position (as in Fog.cpp), rotation from Camera::finalizedRotation.
//   Streaks lean the wrong way   cfg.rollSign = -1 (roll is in degrees, like Particle::rotation).
//   Rain falls sideways          Y is up. Otherwise change ToRainSpace / FromRainSpace / RainVelocity.
//   Needs emitters updated in order by the base ParticleSystem::AsyncUpdate: the first emitter advances the world.
//
// TUNING (RainConfig): slotCount 800 / 1600 / 2400 (density), patchCount 32 / 64 / 96, dropAlpha / splashAlpha / patchAlpha,
//   fallSpeed, streakShutter. Keep (slabAbove + slabBelow) / fallSpeed + splashTime <= 0.9 * slotCycle. If
//   RainWorld::GetStats().emaCastUs is above ~8 us, raise baseBudgetUs or set cellSize[0] = 0.75.
//
// NOT INCLUDED: splashes on the player and vehicles, far curtains, per-object wetness, casts on a job.

#include <Particle/GlobalParticleSystem.hpp>

#include <algorithm>
#include <bitset>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

// 1: streak quads are thin (needs the Aspect edit above). 0: square quads, no engine change.
#ifndef RAIN_USE_ASPECT
#define RAIN_USE_ASPECT 1
#endif

// ===============================================================================================================
// RainWorld: configuration, cell types and the shared occlusion cache (declarations)
// ===============================================================================================================

static constexpr float kRainPi = 3.14159265358979f;

// ---------------------------------------------------------------------------------------------------------------
// Configuration (all defaults are starting points; tune by eye and profiler)
// ---------------------------------------------------------------------------------------------------------------
struct RainConfig
{
    float fallSpeed = 12.0f;              // m/s, stylised (real rain is ~9)

    // ---- cascades ----
    float cellSize[3]     = { 0.5f, 2.0f, 8.0f };
    float fineRadius      = 0.10f;        // C0 sphere radius
    float coarseThickness = 0.10f;        // C1/C2 box thickness (full size)
    bool  useBoxForCoarse = true;         // false = sphere of radius cell/2 (NOT conservative, see notes)
    float edgeThreshold   = 0.20f;        // C0 neighbour height difference that marks an edge cell
    float levelYMin       = -100.0f;      // cast range, set per level with SetLevelBounds()
    float levelYMax       = 300.0f;
    bool  includeLiquids  = true;         // BodyType::Liquid hits become water ripples
    float foliagePorosity = 0.5f;         // fraction of drops that pass through foliage
    float gratePorosity   = 0.7f;         // ... through metal grates

    // ---- scheduler ----
    int   maxCastsPerFrame   = 96;
    int   boostCastsPerFrame = 128;       // for boostSeconds after a teleport
    float baseBudgetUs       = 100.0f;    // budget = base + perMps * speed, doubled in boost
    float budgetUsPerMps     = 12.0f;
    float boostSeconds       = 0.5f;
    float jumpDistance       = 4.0f;      // camera moved further than this in one frame = teleport
    float windRebaseSlant    = 0.07f;     // tan(4 degrees): re-base the grid when the rain direction drifts this far

    // ---- view cone used for spawning and cast priority ----
    float coneHalfAngle = 1.0472f;        // 60 degrees each side of the view direction

    // ---- drops (RainEmitter): stateless slots, each a pure function of (slot, time) ----
    int   slotCount           = 1600;     // full 360 degree ring; roughly a quarter of it is in view at any time
    float slotCycle           = 1.6f;     // P: seconds per streak + splash + idle cycle
    float slotWindow          = 16.0f;    // torus the slots live in (matches the C0 window)
                                          // constraint: (slabAbove + slabBelow) / fallSpeed + splashTime <= 0.9 * slotCycle
    float slabAbove           = 4.0f;     // drops start this far above the camera
    float slabBelow           = 10.0f;    // ... and are removed this far below it
    float minFall             = 1.5f;     // minimum fall height above a landing
    float maxLandingAboveEye  = 2.0f;     // surfaces higher than eye + this are covered or unseen
    float streakShutter       = 0.08f;    // streak length = relative speed * shutter
    float streakMinLen        = 0.6f;
    float streakMaxLen        = 2.2f;
    float streakWidth         = 0.02f;
    float minWidthPerMeter    = 0.0042f;  // width >= this * distance (about 1 px at 640x480, 90 degree fov)
    float rollSign            = 1.0f;     // roll is in DEGREES (like Particle::rotation); flip to -1 if streaks lean the wrong way
    float dropAlpha           = 0.45f;
    float fadeStart           = 5.5f;     // distance fade-out (metres, horizontal)
    float fadeEnd             = 7.5f;
    float nearFadeStart       = 0.3f;
    float nearFadeEnd         = 0.8f;
    float splashTime          = 0.25f;
    int   splashFrames        = 6;
    float splashSize          = 0.25f;
    float splashAlpha         = 0.6f;

    // ---- patches (RainPatchEmitter) ----
    int   patchCount          = 64;
    int   patchSpawnPerFrame  = 16;
    float patchRadiusMin      = 1.5f;
    float patchRadiusMax      = 28.0f;
    float patchNearRadius     = 5.5f;     // below this the patch reads C0, beyond it C1
    float patchSizeMin        = 0.6f;
    float patchSizeMax        = 1.2f;
    float patchLifeMin        = 2.0f;
    float patchLifeMax        = 4.0f;
    float patchFade           = 0.3f;
    float patchFps            = 12.0f;
    int   patchFrames         = 8;
    float patchPlaneTolC0     = 0.03f;
    float patchPlaneTolC1     = 0.05f;
    float patchMinNormalY     = 0.9f;
    float patchLift           = 0.02f;
    float patchAlpha          = 0.5f;
    float patchFarStart       = 22.0f;
    float patchFarEnd         = 28.0f;

    // ---- indoor factor ----
    float indoorRadius0       = 1.0f;
    float indoorRadius1       = 3.0f;
    float indoorMargin        = 0.3f;     // surface must be this far above the listener to count as cover
    float indoorSmoothing     = 0.3f;     // seconds
};

// ---------------------------------------------------------------------------------------------------------------
// Surface classes (stored per cell) and cell data
// ---------------------------------------------------------------------------------------------------------------
enum RainSurface : uint8_t
{
    RS_DRY = 0,     // stone family, tile, plastic, unknown...
    RS_PING,        // metal, glass, ice
    RS_WATER,       // water, slime, Liquid bodies
    RS_SOFT,        // dirt, grass, sand, gravel, snow, wood
    RS_NONE,        // cloth, paper, flesh, blood, lava: no splash
    RS_FOLIAGE,     // porous, soft splash
    RS_GRATE        // porous, ping splash
};

// Splash art classes. The order matches the atlas layout documented at the top of this file.
enum RainSplashClass : int
{
    SC_DRY = 0,
    SC_PING = 1,
    SC_SOFT = 2,
    SC_WATER = 3,
    SC_NONE = 4
};

enum RainCellFlags : uint8_t
{
    CF_VALID  = 1,
    CF_POROUS = 2,
    CF_NOHIT  = 4,      // cast found nothing: draw no rain in this column
    CF_STEEP  = 8,      // C0 only: contact normal.y < 0.35, drops end here without a splash
    CF_EDGE   = 16      // C0 only: a neighbour differs in height by more than edgeThreshold
};

struct RainCell                     // 12 bytes
{
    int16_t  ax = INT16_MIN, az = INT16_MIN;    // absolute cell coordinates this data belongs to
    uint16_t h = 0, h2 = 0;                     // landing height / under-canopy height (quantised over the level range)
    uint8_t  surface = 0;
    uint8_t  nrmY = 255;
    uint8_t  flags = 0;
    uint8_t  stamp = 0;                         // wind epoch the cell was cast under
};

struct RainLanding
{
    float   h = 0.0f, h2 = 0.0f;
    float   nrmY = 1.0f;
    float   porosity = 0.0f;
    uint8_t surface = 0, flags = 0, level = 0;
    vec2    uv = vec2(0.0f);                    // query position, compressed to the cell centre for edge cells
};

struct RainPlane
{
    vec3    pos = vec3(0.0f);
    vec3    normal = vec3(0.0f, 1.0f, 0.0f);
    float   residual = 0.0f;
    uint8_t surface = 0;
};

struct RainFrame                    // per-frame camera state, written by RainWorld::Update, read by the emitters
{
    vec3  camPos = vec3(0.0f);
    vec3  camFwd = vec3(0.0f, 0.0f, 1.0f);
    vec3  camRight = vec3(1.0f, 0.0f, 0.0f);
    vec3  camUp = vec3(0.0f, 1.0f, 0.0f);
    vec3  camVel = vec3(0.0f);
    vec2  camUV = vec2(0.0f);
    vec2  fwdXZ = vec2(0.0f, 1.0f);
    vec2  velDirXZ = vec2(0.0f, 1.0f);
    bool  velCone = false;
    float velBias = 0.0f;           // 0..1: how much spawning favours the direction of travel
    float speed = 0.0f;
    float eyeY = 0.0f;
    float viewHalfAngle = 1.0472f;  // placement cone, widened while the camera turns fast
    float cosViewHalf = 0.5f;
    float cosViewKeep = 0.4f;       // wider cone used to decide whether an existing patch is still worth keeping
    float cosVelHalf = 0.7f;
    float intensity = 0.0f;         // effective intensity (ramp and post-teleport ramp applied)
    bool  jumped = false;
    double time = 0.0;              // world rain time (seconds), drives every slot
    bool   coneCull = true;         // false when looking steeply up or down: the horizontal cone no longer describes what is visible
};

struct RainRng
{
    uint32_t s = 0x9E3779B9u;
    uint32_t NextU32() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float    Next01() { return static_cast<float>(NextU32() >> 8) * (1.0f / 16777216.0f); }
    float    Range(float a, float b) { return a + (b - a) * Next01(); }
};

struct RainCascade
{
    float          cell = 1.0f;
    glm::ivec2     origin = glm::ivec2(0);
    bool           needsFullScan = true;
    RainCell       cells[1024];
    std::bitset<1024> pending;

    bool InWindow(int ax, int az) const
    {
        return static_cast<unsigned>(ax - origin.x) < 32u && static_cast<unsigned>(az - origin.y) < 32u;
    }
};

struct RainCand { float score; uint16_t idx; uint8_t level; };

// ---------------------------------------------------------------------------------------------------------------
class RainWorld
{
public:
    RainConfig cfg;     // change before the first Update()/Prime(); not reapplied afterwards

    // ---- control ----
    void SetLevelBounds(float yMin, float yMax);                // lowest floor and highest rain blocker (sky shell excluded)
    void SetWind(vec2 windMetersPerSecond);                     // horizontal drift of the rain
    void SetIntensity(float target, float rampSeconds = 3.0f);
    void OnTeleport();                                          // call on camera cuts / teleports (auto-detected too)
    void Dirty(const vec3& boundsMin, const vec3& boundsMax);   // doors, destruction, streaming: re-cast the affected cells
    void Prime();                                               // synchronous full fill around the current camera (loading screens)
    void Update(float dt);                                      // once per frame, BEFORE the emitters

    // ---- queries (no physics) ----
    bool  Lookup(vec2 uv, RainLanding& out) const;                          // finest valid cascade, self-validating
    bool  FitPlane(int level, vec2 uv, RainPlane& out) const;               // 3x3 plane fit for patches
    float IndoorFactor() const { return indoor_; }                          // 0 outdoors .. 1 fully covered (audio, fog)
    bool  IsSheltered(const vec3& worldPos) const;                          // gameplay: is this point covered?

    // Picks a world point at camera height inside the view / velocity cone (or anywhere, with rearFraction).
    vec3  PickPoint(RainRng& rng, float rMin, float rMax, bool logRadial, float rearFraction) const;

    // ---- rain space ----
    vec2 ToRainSpace(const vec3& p) const { return vec2(p.x, p.z) + slantGrid_ * p.y; }
    vec3 FromRainSpace(vec2 uv, float y) const { return vec3(uv.x - slantGrid_.x * y, y, uv.y - slantGrid_.y * y); }
    vec3 RainVelocity() const { return vec3(wind_.x, -cfg.fallSpeed, wind_.y); }
    // Start position of a drop that must land exactly at the cell column (uv, landingY) under the CURRENT wind.
    vec3 DropStart(vec2 uv, float landingY, float startY) const;

    const RainFrame& Frame() const { return frame_; }
    float Intensity() const { return intensity_; }
    double Time() const { return time_; }
    float  CamYAt(double t) const;              // camera height at a past time (up to ~2 s back): keeps falling drops world-stable

    static int SplashClassOf(uint8_t surface);

    struct Stats { int castsLastFrame = 0; float castUsLastFrame = 0.0f; float emaCastUs = 5.0f; int pending[3] = { 0, 0, 0 }; };
    const Stats& GetStats() const { return stats_; }

private:
    void     EnsureInit();
    void     UpdateFrameState(float dt);
    void     ScrollAll();
    void     StaleSweep();
    void     Schedule(bool unlimited);
    void     UpdateIndoor(float dt);
    void     UpdateHistory(float y, bool reset);
    float    Score(int level, int idx) const;
    void     AbsFromIndex(const RainCascade& c, int idx, int& ax, int& az) const;

    void     CastInto(int level, int ax, int az);
    Physics::HitResult Trace(int level, const vec3& a, const vec3& b);
    bool     IsSkipSurface(const Physics::HitResult& hit) const;
    uint8_t  SurfaceOf(const Physics::HitResult& hit) const;
    void     RecomputeEdgeAt(int ax, int az);
    const RainCell* ValidCell(int level, int ax, int az) const;

    uint16_t Quantize(float y) const;
    float    Dequantize(uint16_t q) const;
    RainLanding Decode(const RainCell& c, int level) const;

    RainCascade cas_[3];
    bool        initialized_ = false;
    BodyType    castMask_ = BodyType::World;
    JPH::RefConst<JPH::Shape> boxShape_[3];

    RainFrame   frame_;
    bool        haveCamera_ = false;
    bool        teleportQueued_ = false;
    double      time_ = 0.0;
    double      boostUntil_ = 0.0;
    double      jumpTime_ = -1.0e9;

    static constexpr int    kHistSize = 128;    // 127 steps at 60 Hz = 2.1 s, longer than one slot cycle
    static constexpr double kHistRate = 60.0;
    float       histY_[kHistSize] = {};
    int64_t     histLast_ = INT64_MIN;

    vec2        wind_ = vec2(0.0f);
    vec2        slantNow_ = vec2(0.0f);     // current rain direction
    vec2        slantGrid_ = vec2(0.0f);    // direction the grids were cast with
    uint8_t     epoch_ = 0;

    float       intensity_ = 0.0f, intensityTarget_ = 0.0f, intensityRate_ = 1.0f;
    float       indoor_ = 0.0f;
    bool        indoorSnap_ = true;

    int         sweepCursor_ = 0;
    uint32_t    frameCounter_ = 0;
    float       emaCastUs_ = 5.0f;
    std::vector<RainCand> cand_, order_;
    Stats       stats_;
};

// ===============================================================================================================
// Emitters (declarations)
// ===============================================================================================================

// Tile (cols x rows grid) -> (offset.xy, scale.xy). Negative scale flips; the offset is moved to the far edge.
inline vec4 RainTileUV(int tile, int cols, int rows, bool flipU = false, bool flipV = false)
{
    float su = 1.0f / static_cast<float>(cols), sv = 1.0f / static_cast<float>(rows);
    float u0 = static_cast<float>(tile % cols) * su, v0 = static_cast<float>(tile / cols) * sv;
    if (flipU) { u0 += su; su = -su; }
    if (flipV) { v0 += sv; sv = -sv; }
    return vec4(u0, v0, su, sv);
}

// ---------------------------------------------------------------------------------------------------------------
class RainEmitter : public ParticleEmitter
{
public:
    // drivesWorld: this emitter advances the shared RainWorld once per frame. Exactly one emitter per system should
    // do it, and it must be the first in ParticleSystem::emitters (they are updated in order).
    RainEmitter(RainWorld* world, bool drivesWorld);

    void Update(float dt) override;

    // Never called: the array is rebuilt every frame. Overridden so the base collision code can never run.
    Particle UpdateParticle(Particle p, float) override { return p; }

    // Atlas: 8 x 4 tiles. Tile 0 = streak. Tiles 1..24 = splash frames, 6 per class in this order:
    // dry (1-6), ping (7-12), soft (13-18), water ripples (19-24).
    int atlasCols = 8;
    int atlasRows = 4;

private:
    bool EvalSlot(uint32_t slot, const RainFrame& f, Particle& out);
    bool BuildStreak(Particle& out, const RainFrame& f, vec2 uv, float landingY, float y, float tc,
                     float floorY, bool lands, float fade);
    bool BuildSplash(Particle& out, const RainFrame& f, vec2 uv, float landingY, uint8_t surface,
                     float t, float fade, uint32_t seed);

    RainWorld*             world_;
    bool                   drives_;
    float                  emitFade_ = 1.0f;     // Emitting = false fades the rain out, then the emitter is destroyed
    std::vector<Particle>  scratch_;
    vec3                   faceUp_ = vec3(0.0f);
    bool                   faceUpReady_ = false;
};

// ---------------------------------------------------------------------------------------------------------------
class RainPatchEmitter : public ParticleEmitter
{
public:
    explicit RainPatchEmitter(RainWorld* world);

    void Update(float dt) override;
    Particle UpdateParticle(Particle p, float) override { return p; }

    // Atlas: 8 x 4 tiles. Row r holds the 8 cluster frames of one class: dry, ping, soft, water.
    int atlasCols = 8;
    int atlasRows = 4;

private:
    struct Patch
    {
        bool    alive = false;
        vec3    pos = vec3(0.0f);
        vec3    rot = vec3(0.0f);     // Euler, same convention as Particle::globalRotation
        float   size = 1.0f;
        double  t0 = 0.0;
        float   life = 0.0f;
        float   phase = 0.0f;
        double  nextTry = 0.0;
        uint8_t cls = 0;
        uint8_t flip = 0;
    };

    bool TryPlace(Patch& p, const RainFrame& f);
    void Build(const Patch& p, const RainFrame& f, float age, Particle& out) const;

    RainWorld*             world_;
    RainRng                rng_;
    std::vector<Patch>     pool_;
    std::vector<Particle>  scratch_;
    float                  emitFade_ = 1.0f;
};

// ---------------------------------------------------------------------------------------------------------------
// Small helpers shared by RainWorld and the emitters
// ---------------------------------------------------------------------------------------------------------------
namespace
{
    inline int   FloorInt(float x)          { return static_cast<int>(std::floor(x)); }
    inline int   CellIndex(int ax, int az)  { return (ax & 31) | ((az & 31) << 5); }
    inline float Sat(float x)               { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
    inline float Smooth(float a, float b, float x)
    {
        const float t = Sat((x - a) / (b - a));
        return t * t * (3.0f - 2.0f * t);
    }

    inline uint32_t Hash32(uint32_t x)
    {
        x ^= x >> 16; x *= 0x7FEB352Du;
        x ^= x >> 15; x *= 0x846CA68Bu;
        x ^= x >> 16;
        return x;
    }
    inline float H01(uint32_t x) { return static_cast<float>(Hash32(x) >> 8) * (1.0f / 16777216.0f); }

    // C0 gets the best score, then C1, then C2 (C1 and C2 are also guaranteed a share, see RainWorld::Schedule()).
    const float kLevelWeight[3] = { 1.0f, 0.5f, 0.25f };

    vec2 CompressToCentre(vec2 uv, float cell)
    {
        // Edge cells were sampled only at their centre (sphere r = 0.1 on 0.5 cells), so a drop landing there is
        // squeezed into the central 40% of the cell: the part that was actually sampled.
        const float fx = uv.x / cell, fz = uv.y / cell;
        const float ix = std::floor(fx), iz = std::floor(fz);
        return vec2((ix + 0.3f + 0.4f * (fx - ix)) * cell, (iz + 0.3f + 0.4f * (fz - iz)) * cell);
    }
}

// ===============================================================================================================
// RainWorld (definitions)
// ===============================================================================================================

// ---------------------------------------------------------------------------------------------------------------
// Control
// ---------------------------------------------------------------------------------------------------------------
void RainWorld::SetLevelBounds(float yMin, float yMax)
{
    cfg.levelYMin = yMin;
    cfg.levelYMax = yMax;
}

void RainWorld::SetWind(vec2 w) { wind_ = w; }

void RainWorld::SetIntensity(float target, float rampSeconds)
{
    intensityTarget_ = Sat(target);
    intensityRate_ = (rampSeconds > 0.001f) ? 1.0f / rampSeconds : 1000.0f;
}

void RainWorld::OnTeleport() { teleportQueued_ = true; }

int RainWorld::SplashClassOf(uint8_t surface)
{
    switch (surface)
    {
    case RS_PING:
    case RS_GRATE:   return SC_PING;
    case RS_WATER:   return SC_WATER;
    case RS_SOFT:
    case RS_FOLIAGE: return SC_SOFT;
    case RS_NONE:    return SC_NONE;
    default:         return SC_DRY;
    }
}

void RainWorld::EnsureInit()
{
    if (initialized_)
        return;
    initialized_ = true;

    for (int k = 0; k < 3; ++k)
    {
        cas_[k].cell = cfg.cellSize[k];
        cas_[k].needsFullScan = true;
    }

    castMask_ = cfg.includeLiquids ? (BodyType::World | BodyType::Liquid) : BodyType::World;

    if (cfg.useBoxForCoarse)
    {
        for (int k = 1; k < 3; ++k)
            boxShape_[k] = Physics::CreateBoxShape(vec3(cfg.cellSize[k], cfg.coarseThickness, cfg.cellSize[k]));
    }

    slantNow_ = slantGrid_ = wind_ / cfg.fallSpeed;
}

uint16_t RainWorld::Quantize(float y) const
{
    const float range = std::max(cfg.levelYMax - cfg.levelYMin, 1.0f);
    return static_cast<uint16_t>(Sat((y - cfg.levelYMin) / range) * 65535.0f + 0.5f);
}

float RainWorld::Dequantize(uint16_t q) const
{
    const float range = std::max(cfg.levelYMax - cfg.levelYMin, 1.0f);
    return cfg.levelYMin + (static_cast<float>(q) / 65535.0f) * range;
}

vec3 RainWorld::DropStart(vec2 uv, float landingY, float startY) const
{
    const vec3 land = FromRainSpace(uv, landingY);
    const vec2 xz = vec2(land.x, land.z) - slantNow_ * (startY - landingY);
    return vec3(xz.x, startY, xz.y);
}

// ---------------------------------------------------------------------------------------------------------------
// Per-frame state
// ---------------------------------------------------------------------------------------------------------------
// Camera height history on a fixed 60 Hz grid, so CamYAt() is O(1). A drop that started t seconds ago uses the camera
// height from THEN as its slab top, so it does not slide up and down with the camera.
void RainWorld::UpdateHistory(float y, bool reset)
{
    const int64_t stepNow = static_cast<int64_t>(std::floor(time_ * kHistRate));
    if (reset || histLast_ == INT64_MIN || stepNow - histLast_ >= kHistSize - 1)
    {
        for (int i = 0; i < kHistSize; ++i)
            histY_[i] = y;
        histLast_ = stepNow;
        return;
    }

    if (stepNow > histLast_)
    {
        const float y0 = histY_[histLast_ & (kHistSize - 1)];
        const int64_t span = stepNow - histLast_;
        for (int64_t s = histLast_ + 1; s <= stepNow; ++s)
            histY_[s & (kHistSize - 1)] = y0 + (y - y0) * static_cast<float>(s - histLast_) / static_cast<float>(span);
        histLast_ = stepNow;
    }
    else
    {
        histY_[histLast_ & (kHistSize - 1)] = y;
    }
}

float RainWorld::CamYAt(double t) const
{
    if (histLast_ == INT64_MIN)
        return frame_.camPos.y;

    const double s = t * kHistRate;
    const int64_t i0 = static_cast<int64_t>(std::floor(s));
    if (i0 >= histLast_)
        return histY_[histLast_ & (kHistSize - 1)];
    if (i0 < histLast_ - (kHistSize - 2))
        return histY_[(histLast_ - (kHistSize - 2)) & (kHistSize - 1)];

    const float f = static_cast<float>(s - static_cast<double>(i0));
    const float a = histY_[i0 & (kHistSize - 1)];
    const float b = histY_[(i0 + 1) & (kHistSize - 1)];
    return a + (b - a) * f;
}

void RainWorld::UpdateFrameState(float dt)
{
    RainFrame& f = frame_;
    const vec3 prevPos = f.camPos;
    const vec2 prevFwd = f.fwdXZ;

    f.camPos = Camera::position;                // same source the fog emitter reads from the async update
    const vec3 rot = Camera::finalizedRotation;
    f.camFwd = MathHelper::GetForwardVector(rot);
    f.camRight = MathHelper::GetRightVector(rot);
    f.camUp = MathHelper::GetUpVector(rot);
    f.eyeY = f.camPos.y;

    const vec2 fx(f.camFwd.x, f.camFwd.z);
    const float fl = glm::length(fx);
    if (fl > 0.05f)
        f.fwdXZ = fx / fl;              // near the poles keep the previous heading

    bool jumped = teleportQueued_ || !haveCamera_;
    teleportQueued_ = false;

    float omega = 0.0f;
    if (haveCamera_)
    {
        const vec3 delta = f.camPos - prevPos;
        if (glm::length(delta) > cfg.jumpDistance)
            jumped = true;

        if (jumped)
        {
            f.camVel = vec3(0.0f);
        }
        else
        {
            f.camVel = glm::mix(f.camVel, delta / dt, 0.5f);
            const float c = std::max(-1.0f, std::min(1.0f, glm::dot(prevFwd, f.fwdXZ)));
            omega = std::acos(c) / dt;
        }
    }
    haveCamera_ = true;
    f.jumped = jumped;

    if (jumped)
    {
        boostUntil_ = time_ + cfg.boostSeconds;
        jumpTime_ = time_;
        indoorSnap_ = true;
    }

    f.speed = std::min(glm::length(f.camVel), 40.0f);
    const vec2 vxz(f.camVel.x, f.camVel.z);
    const float vl = glm::length(vxz);
    f.velCone = vl > 1.0f;
    if (f.velCone)
        f.velDirXZ = vxz / vl;
    f.velBias = Sat((f.speed - 2.0f) / 6.0f);

    // view cone, widened while turning fast so the scheduler and spawner look where the camera is about to look
    const float margin = std::min(0.25f * omega, 1.05f);
    f.viewHalfAngle = std::min(cfg.coneHalfAngle + margin, kRainPi);
    f.cosViewHalf = std::cos(f.viewHalfAngle);
    f.cosViewKeep = std::cos(std::min(f.viewHalfAngle + 0.26f, kRainPi));
    f.cosVelHalf = std::cos(0.785f);

    // intensity
    const float step = intensityRate_ * dt;
    intensity_ += std::max(-step, std::min(step, intensityTarget_ - intensity_));
    const float jumpRamp = 0.4f + 0.6f * Sat(static_cast<float>(time_ - jumpTime_) / 0.3f);
    f.intensity = intensity_ * jumpRamp;

    // wind: the grid direction only changes in coarse steps, the drops follow the current wind exactly
    slantNow_ = wind_ / cfg.fallSpeed;
    if (glm::length(slantNow_ - slantGrid_) > cfg.windRebaseSlant)
    {
        slantGrid_ = slantNow_;
        ++epoch_;
        for (int k = 0; k < 3; ++k)
            cas_[k].needsFullScan = true;       // the window position is re-derived from the new camUV
    }

    f.time = time_;
    f.coneCull = std::fabs(f.camFwd.y) < 0.5f;
    UpdateHistory(f.camPos.y, jumped);

    f.camUV = ToRainSpace(f.camPos);
}

// ---------------------------------------------------------------------------------------------------------------
// Scrolling and pending sets
// ---------------------------------------------------------------------------------------------------------------
void RainWorld::AbsFromIndex(const RainCascade& c, int idx, int& ax, int& az) const
{
    const int ix = idx & 31, iz = idx >> 5;
    ax = c.origin.x + ((ix - c.origin.x) & 31);
    az = c.origin.y + ((iz - c.origin.y) & 31);
}

void RainWorld::ScrollAll()
{
    for (int k = 0; k < 3; ++k)
    {
        RainCascade& c = cas_[k];
        const glm::ivec2 newOrigin(FloorInt(frame_.camUV.x / c.cell) - 16, FloorInt(frame_.camUV.y / c.cell) - 16);
        if (newOrigin == c.origin && !c.needsFullScan)
            continue;

        c.origin = newOrigin;
        c.needsFullScan = false;

        // Any torus slot whose stored coordinates differ from what the new window expects needs a cast.
        for (int i = 0; i < 1024; ++i)
        {
            int ax, az;
            AbsFromIndex(c, i, ax, az);
            const RainCell& cell = c.cells[i];
            if (cell.ax != ax || cell.az != az || !(cell.flags & CF_VALID))
                c.pending.set(i);
        }
    }
}

void RainWorld::StaleSweep()
{
    // After a wind re-base, cells cast under the old direction are still valid and drawn, but get refreshed
    // (nearest first, via the normal scores) a few at a time.
    for (int n = 0; n < 48; ++n)
    {
        sweepCursor_ = (sweepCursor_ + 1) % (3 * 1024);
        RainCascade& c = cas_[sweepCursor_ >> 10];
        const int i = sweepCursor_ & 1023;
        const RainCell& cell = c.cells[i];
        if ((cell.flags & CF_VALID) && cell.stamp != epoch_)
            c.pending.set(i);
    }
}

void RainWorld::Dirty(const vec3& mn, const vec3& mx)
{
    EnsureInit();

    vec2 lo(FLT_MAX), hi(-FLT_MAX);
    for (int i = 0; i < 8; ++i)
    {
        const vec3 p((i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z);
        const vec2 uv = ToRainSpace(p);
        lo = glm::min(lo, uv);
        hi = glm::max(hi, uv);
    }

    for (int k = 0; k < 3; ++k)
    {
        RainCascade& c = cas_[k];
        const int ax0 = std::max(FloorInt(lo.x / c.cell), c.origin.x);
        const int ax1 = std::min(FloorInt(hi.x / c.cell), c.origin.x + 31);
        const int az0 = std::max(FloorInt(lo.y / c.cell), c.origin.y);
        const int az1 = std::min(FloorInt(hi.y / c.cell), c.origin.y + 31);
        for (int az = az0; az <= az1; ++az)
            for (int ax = ax0; ax <= ax1; ++ax)
                c.pending.set(CellIndex(ax, az));       // stays VALID: the old value shows until the recast lands
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Scheduler: the only place physics is touched
// ---------------------------------------------------------------------------------------------------------------
float RainWorld::Score(int k, int idx) const
{
    const RainCascade& c = cas_[k];
    int ax, az;
    AbsFromIndex(c, idx, ax, az);

    const vec2 uvc((ax + 0.5f) * c.cell, (az + 0.5f) * c.cell);
    const vec2 xz = uvc - slantGrid_ * frame_.camPos.y;
    const vec2 d = xz - vec2(frame_.camPos.x, frame_.camPos.z);
    const float dist = glm::length(d);

    const int camAx = FloorInt(frame_.camUV.x / c.cell), camAz = FloorInt(frame_.camUV.y / c.cell);
    const float distCells = static_cast<float>(std::max(std::abs(ax - camAx), std::abs(az - camAz)));

    float cone = 0.25f;                                         // still non-zero: everything eventually fills
    if (k == 0 && dist <= 3.0f)
        cone = 10.0f;                                           // listener ring first: the indoor factor must be right
    else if (dist < 1.5f * c.cell)
        cone = 1.0f;
    else
    {
        const vec2 dir = d / dist;
        if (glm::dot(dir, frame_.fwdXZ) >= frame_.cosViewHalf)
            cone = 1.0f;
        else if (frame_.velCone && glm::dot(dir, frame_.velDirXZ) >= frame_.cosVelHalf)
            cone = 0.7f;
    }

    float s = kLevelWeight[k] * cone / (1.0f + distCells);

    const RainCell& cell = c.cells[idx];
    if ((cell.flags & CF_VALID) && cell.ax == ax && cell.az == az)
        s *= 0.5f;                                              // stale or dirty: already drawable, so less urgent
    return s;
}

void RainWorld::Schedule(bool unlimited)
{
    cand_.clear();
    int pendingCount[3] = { 0, 0, 0 };
    for (int k = 0; k < 3; ++k)
    {
        const RainCascade& c = cas_[k];
        for (int i = 0; i < 1024; ++i)
        {
            if (!c.pending.test(i))
                continue;
            ++pendingCount[k];
            cand_.push_back({ Score(k, i), static_cast<uint16_t>(i), static_cast<uint8_t>(k) });
        }
    }
    for (int k = 0; k < 3; ++k)
        stats_.pending[k] = pendingCount[k];
    stats_.castsLastFrame = 0;
    stats_.castUsLastFrame = 0.0f;
    ++frameCounter_;

    if (cand_.empty())
        return;

    const bool boost = time_ < boostUntil_;
    int cap = unlimited ? static_cast<int>(cand_.size()) : (boost ? cfg.boostCastsPerFrame : cfg.maxCastsPerFrame);
    const float capUs = unlimited ? FLT_MAX : (cfg.baseBudgetUs + cfg.budgetUsPerMps * frame_.speed) * (boost ? 2.0f : 1.0f);
    cap = std::min(cap, static_cast<int>(cand_.size()));

    const auto byScore = [](const RainCand& a, const RainCand& b) { return a.score > b.score; };
    if (cap < static_cast<int>(cand_.size()))
        std::nth_element(cand_.begin(), cand_.begin() + cap, cand_.end(), byScore);
    std::sort(cand_.begin(), cand_.begin() + cap, byScore);

    // Starvation floors: C1 gets at least one cast per frame it has work, C2 one every 4th frame.
    order_.clear();
    const auto bestOf = [&](int level, RainCand& out)
    {
        bool found = false;
        for (const RainCand& cd : cand_)
            if (cd.level == level && (!found || cd.score > out.score)) { out = cd; found = true; }
        return found;
    };
    RainCand fl;
    if (pendingCount[1] > 0 && bestOf(1, fl)) order_.push_back(fl);
    if (pendingCount[2] > 0 && (frameCounter_ & 3u) == 0 && bestOf(2, fl)) order_.push_back(fl);

    const size_t floorCount = order_.size();
    for (int i = 0; i < cap; ++i)
    {
        bool dup = false;
        for (size_t j = 0; j < floorCount; ++j)
            dup |= (order_[j].level == cand_[i].level && order_[j].idx == cand_[i].idx);
        if (!dup)
            order_.push_back(cand_[i]);
    }

    float used = 0.0f;
    int done = 0;
    for (const RainCand& cd : order_)
    {
        if (!unlimited && done >= 3 && used + emaCastUs_ > capUs)
            break;                                              // out of budget: the rest waits, coarser data covers it

        int ax, az;
        AbsFromIndex(cas_[cd.level], cd.idx, ax, az);

        const auto t0 = std::chrono::steady_clock::now();
        CastInto(cd.level, ax, az);
        const float us = std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - t0).count();

        used += us;
        ++done;
        emaCastUs_ += (us - emaCastUs_) * 0.05f;
    }

    stats_.castsLastFrame = done;
    stats_.castUsLastFrame = used;
    stats_.emaCastUs = emaCastUs_;
}

void RainWorld::Prime()
{
    EnsureInit();
    UpdateFrameState(1.0f / 60.0f);
    ScrollAll();
    Schedule(true);
    UpdateIndoor(0.0f);
}

void RainWorld::Update(float dt)
{
    EnsureInit();
    dt = std::max(dt, 0.001f);
    time_ += dt;

    UpdateFrameState(dt);
    ScrollAll();
    StaleSweep();
    Schedule(false);
    UpdateIndoor(dt);
}

// ---------------------------------------------------------------------------------------------------------------
// Casting
// ---------------------------------------------------------------------------------------------------------------
Physics::HitResult RainWorld::Trace(int level, const vec3& a, const vec3& b)
{
    if (level == 0)
        return Physics::SphereTrace(a, b, cfg.fineRadius, castMask_);

    // Coarse cells: the first contact of a box covering the whole footprint is the highest geometry anywhere in it.
    if (boxShape_[level])
        return Physics::ShapeTrace(boxShape_[level].GetPtr(), a, b, vec3(1.0f), castMask_);

    return Physics::SphereTrace(a, b, cfg.cellSize[level] * 0.5f, castMask_);   // fallback: misses low rim features
}

bool RainWorld::IsSkipSurface(const Physics::HitResult& hit) const
{
    switch (hit.surfaceMaterialType)
    {
    case PhysicsMaterialType::Sky:
    case PhysicsMaterialType::Rope:                 // wires never stop rain
        return true;
    case PhysicsMaterialType::Utility:              // clip / nodraw faces: ignore the ones rain could "land" on
        return hit.normal.y > 0.35f;
    default:
        return false;                               // note: Null (UINT64_MAX) is treated as solid and dry
    }
}

uint8_t RainWorld::SurfaceOf(const Physics::HitResult& hit) const
{
    const uint32_t bodyType = static_cast<uint32_t>(Physics::GetBodyType(hit.hitbody));
    if (bodyType & static_cast<uint32_t>(BodyType::Liquid))
        return RS_WATER;

    switch (hit.surfaceMaterialType)
    {
    case PhysicsMaterialType::Metal:
    case PhysicsMaterialType::Glass:
    case PhysicsMaterialType::Mirror:
    case PhysicsMaterialType::Ice:
        return RS_PING;
    case PhysicsMaterialType::MetalGrate:
        return RS_GRATE;
    case PhysicsMaterialType::Water:
    case PhysicsMaterialType::Slime:
        return RS_WATER;
    case PhysicsMaterialType::Foliage:
        return RS_FOLIAGE;
    case PhysicsMaterialType::Dirt:
    case PhysicsMaterialType::Grass:
    case PhysicsMaterialType::Sand:
    case PhysicsMaterialType::Gravel:
    case PhysicsMaterialType::Snow:
    case PhysicsMaterialType::Wood:
        return RS_SOFT;
    case PhysicsMaterialType::Fabric:
    case PhysicsMaterialType::Carpet:
    case PhysicsMaterialType::Paper:
    case PhysicsMaterialType::Cardboard:
    case PhysicsMaterialType::Blood:
    case PhysicsMaterialType::Flesh:
    case PhysicsMaterialType::Lava:
        return RS_NONE;
    default:
        return RS_DRY;      // stone family, tile, plastic, Bone, Unknown, Null...
    }
}

void RainWorld::CastInto(int level, int ax, int az)
{
    RainCascade& c = cas_[level];
    const vec2 uv((ax + 0.5f) * c.cell, (az + 0.5f) * c.cell);
    const vec3 from = FromRainSpace(uv, cfg.levelYMax);
    const vec3 to = FromRainSpace(uv, cfg.levelYMin);
    const vec3 dir = glm::normalize(to - from);
    const float halfThickness = (level == 0) ? cfg.fineRadius : cfg.coarseThickness * 0.5f;
    const float skipOffset = halfThickness + 0.05f;

    RainCell cell;
    cell.ax = static_cast<int16_t>(ax);
    cell.az = static_cast<int16_t>(az);
    cell.stamp = epoch_;

    // Re-trace past surfaces rain ignores (sky, wires, up-facing clip). A few attempts at most.
    Physics::HitResult hit;
    vec3 start = from;
    bool found = false;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        hit = Trace(level, start, to);
        if (!hit.hasHit)
            break;
        if (!IsSkipSurface(hit))
        {
            found = true;
            break;
        }
        start = hit.position + dir * skipOffset;
        if (start.y <= cfg.levelYMin)
            break;
    }

    if (!found)
    {
        cell.flags = CF_VALID | CF_NOHIT;
        cell.h = cell.h2 = Quantize(cfg.levelYMin);
    }
    else
    {
        cell.surface = SurfaceOf(hit);
        cell.h = cell.h2 = Quantize(hit.position.y);
        cell.nrmY = static_cast<uint8_t>(Sat(hit.normal.y) * 255.0f + 0.5f);
        cell.flags = CF_VALID;
        if (level == 0 && hit.normal.y < 0.35f)
            cell.flags |= CF_STEEP;

        if (cell.surface == RS_FOLIAGE || cell.surface == RS_GRATE)
        {
            cell.flags |= CF_POROUS;
            const Physics::HitResult under = Trace(level, hit.position + dir * skipOffset, to);
            cell.h2 = Quantize(under.hasHit ? under.position.y : cfg.levelYMin);
        }
    }

    const int idx = CellIndex(ax, az);
    c.cells[idx] = cell;
    c.pending.reset(idx);

    if (level == 0)
    {
        RecomputeEdgeAt(ax, az);
        RecomputeEdgeAt(ax + 1, az);
        RecomputeEdgeAt(ax - 1, az);
        RecomputeEdgeAt(ax, az + 1);
        RecomputeEdgeAt(ax, az - 1);
    }
}

const RainCell* RainWorld::ValidCell(int level, int ax, int az) const
{
    const RainCascade& c = cas_[level];
    if (!c.InWindow(ax, az))
        return nullptr;
    const RainCell& cell = c.cells[CellIndex(ax, az)];
    if (cell.ax != ax || cell.az != az || !(cell.flags & CF_VALID))
        return nullptr;
    return &cell;
}

void RainWorld::RecomputeEdgeAt(int ax, int az)
{
    RainCascade& c = cas_[0];
    if (!c.InWindow(ax, az))
        return;
    RainCell& cell = c.cells[CellIndex(ax, az)];
    if (cell.ax != ax || cell.az != az || !(cell.flags & CF_VALID))
        return;

    static const int off[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    const float h = Dequantize(cell.h);
    bool edge = false;
    for (const auto& o : off)
    {
        const RainCell* n = ValidCell(0, ax + o[0], az + o[1]);
        if (n && std::fabs(Dequantize(n->h) - h) > cfg.edgeThreshold)
        {
            edge = true;
            break;
        }
    }

    if (edge)
        cell.flags |= CF_EDGE;
    else
        cell.flags &= static_cast<uint8_t>(~CF_EDGE);
}

// ---------------------------------------------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------------------------------------------
RainLanding RainWorld::Decode(const RainCell& c, int level) const
{
    RainLanding L;
    L.h = Dequantize(c.h);
    L.h2 = Dequantize(c.h2);
    L.nrmY = static_cast<float>(c.nrmY) / 255.0f;
    L.surface = c.surface;
    L.flags = c.flags;
    L.level = static_cast<uint8_t>(level);
    L.porosity = (c.flags & CF_POROUS) ? (c.surface == RS_GRATE ? cfg.gratePorosity : cfg.foliagePorosity) : 0.0f;
    return L;
}

bool RainWorld::Lookup(vec2 uv, RainLanding& out) const
{
    for (int k = 0; k < 3; ++k)                                     // finest first
    {
        const RainCascade& c = cas_[k];
        const int ax = FloorInt(uv.x / c.cell), az = FloorInt(uv.y / c.cell);
        if (!c.InWindow(ax, az))
            continue;
        const RainCell& cell = c.cells[CellIndex(ax, az)];
        if (cell.ax != ax || cell.az != az || !(cell.flags & CF_VALID))
            continue;

        out = Decode(cell, k);
        out.uv = (k == 0 && (cell.flags & CF_EDGE)) ? CompressToCentre(uv, c.cell) : uv;
        return true;
    }
    return false;                                                   // unknown: callers draw nothing
}

bool RainWorld::FitPlane(int level, vec2 uv, RainPlane& out) const
{
    const RainCascade& c = cas_[level];
    const int cx = FloorInt(uv.x / c.cell), cz = FloorInt(uv.y / c.cell);

    float h[9];
    uint8_t s[9];
    int n = 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx, ++n)
        {
            const RainCell* cell = ValidCell(level, cx + dx, cz + dz);
            if (!cell)
                return false;
            if (cell->flags & (CF_NOHIT | CF_POROUS))
                return false;
            if (level == 0 && (cell->flags & CF_STEEP))
                return false;
            h[n] = Dequantize(cell->h);
            s[n] = cell->surface;
        }

    const int centreClass = SplashClassOf(s[4]);
    for (int i = 0; i < 9; ++i)
        if (SplashClassOf(s[i]) != centreClass)
            return false;                                           // do not straddle two materials

    // Least squares plane h = mean + a*u + b*v over a regular 3x3 grid (sum of dx^2 over the grid is 6).
    float mean = 0.0f, sx = 0.0f, sz = 0.0f;
    for (int i = 0; i < 9; ++i)
    {
        const float dx = static_cast<float>(i % 3 - 1), dz = static_cast<float>(i / 3 - 1);
        mean += h[i];
        sx += dx * h[i];
        sz += dz * h[i];
    }
    mean /= 9.0f;
    const float a = sx / (6.0f * c.cell);
    const float b = sz / (6.0f * c.cell);

    float residual = 0.0f;
    for (int i = 0; i < 9; ++i)
    {
        const float dx = static_cast<float>(i % 3 - 1), dz = static_cast<float>(i / 3 - 1);
        residual = std::max(residual, std::fabs(h[i] - (mean + a * dx * c.cell + b * dz * c.cell)));
    }

    const float du = uv.x - (cx + 0.5f) * c.cell, dv = uv.y - (cz + 0.5f) * c.cell;
    const float hAt = mean + a * du + b * dv;

    // The surface in world space is p(u,v) = (u - sx*f, f, v - sz*f) with f = plane height: tangents below.
    const vec3 pu(1.0f - slantGrid_.x * a, a, -slantGrid_.y * a);
    const vec3 pv(-slantGrid_.x * b, b, 1.0f - slantGrid_.y * b);
    vec3 nrm = glm::normalize(glm::cross(pv, pu));
    if (nrm.y < 0.0f)
        nrm = -nrm;

    out.pos = FromRainSpace(uv, hAt);
    out.normal = nrm;
    out.residual = residual;
    out.surface = s[4];
    return true;
}

bool RainWorld::IsSheltered(const vec3& p) const
{
    RainLanding L;
    if (!Lookup(ToRainSpace(p), L))
        return false;
    return !(L.flags & CF_NOHIT) && L.h > p.y + cfg.indoorMargin;
}

vec3 RainWorld::PickPoint(RainRng& rng, float rMin, float rMax, bool logRadial, float rearFraction) const
{
    const RainFrame& f = frame_;

    const vec2 base = (f.velCone && rng.Next01() < f.velBias) ? f.velDirXZ : f.fwdXZ;
    const float ang = (rng.Next01() < rearFraction) ? rng.Range(-kRainPi, kRainPi)
                                                     : rng.Range(-f.viewHalfAngle, f.viewHalfAngle);
    const float cs = std::cos(ang), sn = std::sin(ang);
    const vec2 dir(base.x * cs - base.y * sn, base.x * sn + base.y * cs);

    const float u = rng.Next01();
    const float r = logRadial ? rMin * std::pow(rMax / rMin, u)
                              : std::sqrt(rMin * rMin + (rMax * rMax - rMin * rMin) * u);   // area-uniform

    return vec3(f.camPos.x + dir.x * r, f.camPos.y, f.camPos.z + dir.y * r);
}

void RainWorld::UpdateIndoor(float dt)
{
    // 16 reads of C0 around the listener: 8 at 1 m, 8 at 3 m. Covered = something above head height in that column.
    float num = 0.0f, den = 0.0f;
    for (int i = 0; i < 16; ++i)
    {
        const bool inner = i < 8;
        const float ring = inner ? cfg.indoorRadius0 : cfg.indoorRadius1;
        const float ang = static_cast<float>(i & 7) * (kRainPi * 0.25f) + (inner ? 0.0f : kRainPi * 0.125f);
        const vec3 p = frame_.camPos + vec3(std::cos(ang) * ring, 0.0f, std::sin(ang) * ring);

        RainLanding L;
        if (!Lookup(ToRainSpace(p), L))
            continue;                                               // unknown samples are skipped

        float covered = 0.0f;
        if (!(L.flags & CF_NOHIT) && L.h > frame_.camPos.y + cfg.indoorMargin)
            covered = (L.flags & CF_POROUS) ? 0.5f : 1.0f;

        const float w = inner ? 1.5f : 1.0f;
        num += w * covered;
        den += w;
    }

    if (den <= 0.0f)
        return;                                                     // nothing known yet: hold the last value

    const float target = num / den;
    if (indoorSnap_)
    {
        indoor_ = target;
        indoorSnap_ = false;
    }
    else
    {
        indoor_ += (target - indoor_) * (1.0f - std::exp(-dt / std::max(cfg.indoorSmoothing, 0.001f)));
    }
}

// ===============================================================================================================
// Emitters (definitions)
// ===============================================================================================================

// ===============================================================================================================
// RainEmitter
// ===============================================================================================================
RainEmitter::RainEmitter(RainWorld* world, bool drivesWorld)
    : world_(world), drives_(drivesWorld)
{
    texture = "GameData/textures/particles/rain_drops.png";

    SpawnRate = 0;                  // nothing spawns: the array is built by Update()
    InitialSpawnCount = 0;
    Emitting = true;
    Duration = 1.0e30f;
    MaxParticles = 0;

    BlendMode = BgfxStateManager::Blend::Alpha;
    DepthSorting = false;           // thin low-alpha streaks do not need ordering; also keeps the unsorted path
    ParticleCulling = false;        // ... which skips the per-particle BSP cluster test: the cascades already encode occlusion
    ParticleLighting = true;        // lightvol tint per particle, same path as every other emitter

    scratch_.reserve(512);
}

void RainEmitter::Update(float dt)
{
    if (destroyed)
        return;

    if (drives_)
        world_->Update(dt);

    const RainFrame& f = world_->Frame();
    const RainConfig& cfg = world_->cfg;

    // Emitting = false (StopAll) fades the rain out over ~2 s, then this emitter reports destroyed like any other.
    emitFade_ = Emitting ? std::min(1.0f, emitFade_ + dt) : std::max(0.0f, emitFade_ - dt * 0.5f);
    if (!Emitting && emitFade_ <= 0.0f)
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        Particles.clear();
        destroyed = true;
        return;
    }

    if (!faceUpReady_)
    {
        faceUp_ = MathHelper::FindLookAtRotation(vec3(0.0f), vec3(0.0f, 1.0f, 0.0f));
        faceUpReady_ = true;
    }

    scratch_.clear();
    Particle p;
    for (int i = 0; i < cfg.slotCount; ++i)
    {
        if (EvalSlot(static_cast<uint32_t>(i), f, p))
            scratch_.push_back(p);
    }

    std::lock_guard<std::recursive_mutex> lock(particlesMutex);
    Particles.swap(scratch_);       // the snapshot stage copies Particles under the same mutex
}

// One slot = one drop per cycle: a streak falling to a landing point, then a splash, then idle. The position is
// re-rolled every cycle (it changes only while the slot is idle) and is world-stable inside the cycle. Everything is
// a pure function of (slot, time, cascades), so culling, rotation, intensity changes and hitches cannot desync.
bool RainEmitter::EvalSlot(uint32_t i, const RainFrame& f, Particle& out)
{
    const RainConfig& cfg = world_->cfg;

    // intensity = hash threshold, with a soft edge so a changing intensity does not pop
    const float rank = H01(i * 4u + 0u);
    const float fade = Sat((f.intensity * emitFade_ - rank) * 32.0f);
    if (fade <= 0.0f)
        return false;

    const double ph = f.time / cfg.slotCycle + H01(i * 4u + 1u);
    const double phFloor = std::floor(ph);
    const uint32_t cyc = static_cast<uint32_t>(static_cast<uint64_t>(phFloor));
    const float tc = static_cast<float>(ph - phFloor) * cfg.slotCycle;       // seconds into this cycle

    // position: hashed per cycle inside a torus that follows the camera (wraps happen at 8+ m, where the fade is 0)
    const uint32_t seed = Hash32(i * 2654435761u) + cyc * 0x9E3779B1u;
    const float W = cfg.slotWindow;
    const vec2 base(H01(seed + 1u) * W, H01(seed + 2u) * W);
    vec2 d = base - f.camUV;
    d -= W * glm::round(d / W);

    // cheap rejections first: distance, then view cone, only then the cascades
    const float dist2 = glm::dot(d, d);
    if (dist2 >= cfg.fadeEnd * cfg.fadeEnd)
        return false;
    const float dist = std::sqrt(dist2);
    if (f.coneCull && dist > 1.5f)
    {
        const vec2 dir = d / dist;
        const bool inView = glm::dot(dir, f.fwdXZ) >= f.cosViewHalf;
        const bool inVel = f.velCone && glm::dot(dir, f.velDirXZ) >= f.cosVelHalf;
        if (!inView && !inVel)
            return false;
    }
    vec2 uv = f.camUV + d;

    // landing, from the cascades (self-validating; unknown = no rain)
    RainLanding L;
    if (!world_->Lookup(uv, L))
        return false;
    if (L.flags & (CF_NOHIT | CF_STEEP))
        return false;

    float h = L.h;
    uint8_t surface = L.surface;
    if ((L.flags & CF_POROUS) && H01(seed + 3u) < L.porosity)
    {
        h = L.h2;                                   // this drop passes through the foliage / grate
        surface = RS_SOFT;
    }
    if (h > f.eyeY + cfg.maxLandingAboveEye)
        return false;                               // covered, or a surface above eye level that cannot be seen
    uv = L.uv;                                      // edge cells squeeze the drop onto the sampled part of the cell

    // vertical extent: a slab around the camera height at the START of this cycle, so drops do not follow the camera
    const float camY0 = world_->CamYAt(f.time - tc);
    const float ceilY = camY0 + cfg.slabAbove;
    const float floorY = camY0 - cfg.slabBelow;
    const float top = std::max(h + cfg.minFall, ceilY);
    const float bottom = std::max(h, floorY);
    const bool lands = h >= floorY;                 // a landing below the slab just fades out at its floor
    const float tFall = (top - bottom) / cfg.fallSpeed;

    if (tc < tFall)
        return BuildStreak(out, f, uv, h, top - cfg.fallSpeed * tc, tc, floorY, lands, fade);
    if (lands && tc < tFall + cfg.splashTime)
        return BuildSplash(out, f, uv, h, surface, (tc - tFall) / cfg.splashTime, fade, seed);
    return false;                                   // idle gap: flux per m2 stays constant, short falls simply idle longer
}

bool RainEmitter::BuildStreak(Particle& out, const RainFrame& f, vec2 uv, float h, float y, float tc,
                              float floorY, bool lands, float fade)
{
    const RainConfig& cfg = world_->cfg;

    // The head of the streak is the drop. DropStart() makes it land exactly on the validated cell column under the
    // CURRENT wind, so a gust only leans the upper part of the trajectory.
    const vec3 head = world_->DropStart(uv, h, y);

    const float hx = head.x - f.camPos.x, hz = head.z - f.camPos.z;
    float a = 1.0f - Smooth(cfg.fadeStart, cfg.fadeEnd, std::sqrt(hx * hx + hz * hz));
    if (a <= 0.0f)
        return false;
    const float dist = glm::length(head - f.camPos);
    a *= Smooth(cfg.nearFadeStart, cfg.nearFadeEnd, dist);
    a *= Sat(tc / 0.1f);                                    // new drops fade in at the top of the slab
    if (!lands)
        a *= Sat((y - floorY) / 1.0f);                      // ... and fade out at its floor
    if (a <= 0.001f)
        return false;

    // Orientation: along the velocity of the rain RELATIVE to the camera, so driving gives speed lines for free.
    const vec3 vRel = world_->RainVelocity() - f.camVel;
    const float vLen = glm::length(vRel);
    const vec3 tail = (vLen > 1e-3f) ? (-vRel / vLen) : vec3(0.0f, 1.0f, 0.0f);   // from the head back up the trail
    const float len = std::max(cfg.streakMinLen, std::min(cfg.streakMaxLen, vLen * cfg.streakShutter));

    const float sx = glm::dot(tail, f.camRight), sy = glm::dot(tail, f.camUp);
    const float perp = std::sqrt(sx * sx + sy * sy);                      // foreshortening: 0 when the streak points at the camera
    const float lenProj = std::max(len * perp, cfg.streakMinLen * 0.25f);
    const float width = std::max(cfg.streakWidth, cfg.minWidthPerMeter * dist);   // at least ~1 px

    out = Particle();
    out.position = head + tail * (len * 0.5f);              // quad centre; the head sits at the bottom end
    out.Size = lenProj;
#if RAIN_USE_ASPECT
    out.Aspect = std::min(1.0f, width / lenProj);
#endif
    out.rotation = cfg.rollSign * glm::degrees(std::atan2(-sx, sy));    // quad +Y toward the tail; degrees, like the fog emitter
    out.UvPositionAndScale = RainTileUV(0, atlasCols, atlasRows);
    out.Transparency = cfg.dropAlpha * a * fade * std::min(1.0f, cfg.streakWidth / width);   // constant energy when widened
    return true;
}

bool RainEmitter::BuildSplash(Particle& out, const RainFrame& f, vec2 uv, float h, uint8_t surface,
                              float t, float fade, uint32_t seed)
{
    const RainConfig& cfg = world_->cfg;

    const int cls = RainWorld::SplashClassOf(surface);
    if (cls == SC_NONE)
        return false;

    const vec3 land = world_->FromRainSpace(uv, h);
    const float hx = land.x - f.camPos.x, hz = land.z - f.camPos.z;
    float a = 1.0f - Smooth(cfg.fadeStart, cfg.fadeEnd, std::sqrt(hx * hx + hz * hz));
    a *= Smooth(cfg.nearFadeStart, cfg.nearFadeEnd, glm::length(land - f.camPos));
    if (a <= 0.001f)
        return false;

    const int frame = std::min(cfg.splashFrames - 1, static_cast<int>(t * static_cast<float>(cfg.splashFrames)));
    const int tile = 1 + cls * cfg.splashFrames + frame;                // stepped, not interpolated: choppy and cheap
    const float size = cfg.splashSize * (0.8f + 0.45f * H01(seed + 4u));
    const bool flip = H01(seed + 5u) < 0.5f;

    out = Particle();
    out.Size = size;
    out.UvPositionAndScale = RainTileUV(tile, atlasCols, atlasRows, flip);
    out.Transparency = cfg.splashAlpha * a * fade;

    if (cls == SC_WATER)
    {
        out.UseWorldRotation = true;                                    // ripples lie flat on the surface
        out.globalRotation = faceUp_;
        out.position = land + vec3(0.0f, 0.02f, 0.0f);
    }
    else
    {
        out.position = land + vec3(0.0f, size * 0.5f, 0.0f);            // camera-facing crown, bottom edge on the surface
    }
    return true;
}

// ===============================================================================================================
// RainPatchEmitter
// ===============================================================================================================
RainPatchEmitter::RainPatchEmitter(RainWorld* world)
    : world_(world)
{
    texture = "GameData/textures/particles/rain_patches.png";

    SpawnRate = 0;
    InitialSpawnCount = 0;
    Emitting = true;
    Duration = 1.0e30f;
    MaxParticles = 0;

    BlendMode = BgfxStateManager::Blend::Alpha;
    isDecal = true;                 // lies on surfaces: let the draw command treat it like the other decals
    DepthSorting = false;
    ParticleCulling = false;
    ParticleLighting = true;

    rng_.s = 0xA341316Cu;
    scratch_.reserve(128);
}

void RainPatchEmitter::Update(float dt)
{
    if (destroyed)
        return;

    const RainFrame& f = world_->Frame();
    const RainConfig& cfg = world_->cfg;

    emitFade_ = Emitting ? std::min(1.0f, emitFade_ + dt) : std::max(0.0f, emitFade_ - dt * 0.5f);
    if (!Emitting && emitFade_ <= 0.0f)
    {
        std::lock_guard<std::recursive_mutex> lock(particlesMutex);
        Particles.clear();
        destroyed = true;
        return;
    }

    if (static_cast<int>(pool_.size()) != cfg.patchCount)
        pool_.assign(static_cast<size_t>(cfg.patchCount), Patch());

    // Intensity thins the pool from the top: patches with index >= target are not re-placed and fade out.
    const int target = static_cast<int>(std::lround(static_cast<float>(cfg.patchCount) * f.intensity * emitFade_));
    int placementsLeft = cfg.patchSpawnPerFrame;

    scratch_.clear();
    Particle p;
    for (int i = 0; i < static_cast<int>(pool_.size()); ++i)
    {
        Patch& s = pool_[i];

        if (s.alive)
        {
            float age = static_cast<float>(f.time - s.t0);

            // Leave quickly (a short fade, not a pop) when thinned out, out of range or no longer near the view. This is
            // also what re-places the patches after a fast turn: the freed slots are refilled inside the new cone.
            if (age < s.life - cfg.patchFade)
            {
                const vec2 dv(s.pos.x - f.camPos.x, s.pos.z - f.camPos.z);
                const float hdist = glm::length(dv);

                bool keep = (i < target) && (hdist <= cfg.patchRadiusMax + 2.0f);
                if (keep && f.coneCull && hdist > 2.0f)
                {
                    const vec2 dir = dv / hdist;
                    keep = glm::dot(dir, f.fwdXZ) >= f.cosViewKeep || (f.velCone && glm::dot(dir, f.velDirXZ) >= f.cosVelHalf);
                }
                if (!keep)
                    s.life = age + cfg.patchFade;
            }

            if (age >= s.life)
                s.alive = false;
        }

        if (!s.alive && i < target && placementsLeft > 0 && f.time >= s.nextTry)
        {
            --placementsLeft;
            if (!TryPlace(s, f))
                s.nextTry = f.time + 0.1;               // cells not filled yet, or nothing flat in reach: try again shortly
        }

        if (s.alive)
        {
            Build(s, f, static_cast<float>(f.time - s.t0), p);
            if (p.Transparency > 0.001f)
                scratch_.push_back(p);
        }
    }

    std::lock_guard<std::recursive_mutex> lock(particlesMutex);
    Particles.swap(scratch_);
}

bool RainPatchEmitter::TryPlace(Patch& s, const RainFrame& f)
{
    const RainConfig& cfg = world_->cfg;

    for (int k = 0; k < 3; ++k)                         // up to 3 hashed attempts per placement
    {
        // log-radial: roughly constant patch density on screen
        const vec3 pt = world_->PickPoint(rng_, cfg.patchRadiusMin, cfg.patchRadiusMax, true, 0.0f);
        const float r = std::hypot(pt.x - f.camPos.x, pt.z - f.camPos.z);
        const int level = (r < cfg.patchNearRadius) ? 0 : 1;           // C0 near, C1 beyond

        RainPlane fit;
        if (!world_->FitPlane(level, world_->ToRainSpace(pt), fit))
            continue;                                                  // needs 9 valid, non-porous, same-material cells
        if (fit.residual > (level == 0 ? cfg.patchPlaneTolC0 : cfg.patchPlaneTolC1))
            continue;                                                  // flat enough: no patches hanging over curbs
        if (fit.normal.y < cfg.patchMinNormalY)
            continue;
        if (fit.pos.y > f.eyeY + cfg.maxLandingAboveEye)
            continue;

        const int cls = RainWorld::SplashClassOf(fit.surface);
        if (cls == SC_NONE)
            continue;

        s.alive = true;
        s.pos = fit.pos + fit.normal * cfg.patchLift;
        s.rot = MathHelper::FindLookAtRotation(vec3(0.0f), fit.normal);   // quad forward = surface normal
        s.size = cfg.patchSizeMin + (cfg.patchSizeMax - cfg.patchSizeMin) *
                 std::max(0.0f, std::min(1.0f, (r - cfg.patchRadiusMin) / (cfg.patchRadiusMax - cfg.patchRadiusMin)));
        s.t0 = f.time;
        s.life = rng_.Range(cfg.patchLifeMin, cfg.patchLifeMax);
        s.phase = rng_.Range(0.0f, 8.0f);
        s.cls = static_cast<uint8_t>(cls);
        s.flip = static_cast<uint8_t>(rng_.NextU32() & 3u);
        return true;
    }
    return false;
}

void RainPatchEmitter::Build(const Patch& s, const RainFrame& f, float age, Particle& out) const
{
    const RainConfig& cfg = world_->cfg;

    const float hdist = std::hypot(s.pos.x - f.camPos.x, s.pos.z - f.camPos.z);
    float a = cfg.patchAlpha;
    a *= Sat(age / cfg.patchFade) * Sat((s.life - age) / cfg.patchFade);          // fade in and out
    a *= 1.0f - Smooth(cfg.patchFarStart, cfg.patchFarEnd, hdist);
    a *= Smooth(0.8f, 1.5f, hdist);

    const int frame = static_cast<int>((age + s.phase) * cfg.patchFps) % cfg.patchFrames;   // stepped flipbook, random phase

    out = Particle();
    out.UseWorldRotation = true;                    // lit by the lightvol at position + normal, like any world-rotated particle
    out.globalRotation = s.rot;
    out.position = s.pos;
    out.Size = s.size;
    out.UvPositionAndScale = RainTileUV(s.cls * cfg.patchFrames + frame, atlasCols, atlasRows, (s.flip & 1) != 0, (s.flip & 2) != 0);
    out.Transparency = a;
}

// ===============================================================================================================
// RainSystem
// ===============================================================================================================

// Same shape as VolumetricFogSystem: a GlobalParticleSystem that builds its emitters in the constructor.
// Spawn it by name ("rain") like the fog system. All control goes through the public members / helpers below.
class RainSystem : public GlobalParticleSystem
{
public:

    RainWorld          world;
    RainEmitter*       drops = nullptr;
    RainPatchEmitter*  patches = nullptr;

    RainSystem()
    {
        world.SetIntensity(1.0f, 0.0f);             // on by default; use SetIntensity() to fade it in or out

        drops = new RainEmitter(&world, true);      // FIRST: advances the world once per frame, before the patches read it
        patches = new RainPatchEmitter(&world);

        emitters.push_back(drops);
        emitters.push_back(patches);
    }

    // ---- control (call from game code or scripting) ----
    void SetIntensity(float target, float rampSeconds = 3.0f) { world.SetIntensity(target, rampSeconds); }
    void SetWind(vec2 metersPerSecond)                        { world.SetWind(metersPerSecond); }
    void SetLevelBounds(float yMin, float yMax)               { world.SetLevelBounds(yMin, yMax); }
    void OnTeleport()                                         { world.OnTeleport(); }
    void Prime()                                              { world.Prime(); }                       // loading screens
    void Dirty(const vec3& mn, const vec3& mx)                { world.Dirty(mn, mx); }                 // doors, destruction, streaming
    float IndoorFactor() const                                { return world.IndoorFactor(); }         // 0 outdoors .. 1 covered
    bool IsSheltered(const vec3& p) const                     { return world.IsSheltered(p); }
};

REGISTER_ENTITY(RainSystem, "rain")
