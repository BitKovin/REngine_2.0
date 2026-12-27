// RainDropEmitter - bands D (near streaks) and B (bokeh drops), RAIN_DESIGN.md 6.1.
// Builds its own instances and owns its own draw command, like RibbonEmitter does, so the generic
// per-particle path (forced lighting / BSP cull) never runs for rain.

#pragma once

#include <Particle/ParticleEmitter.h>
#include "RainDrawCommand.h"

#include "RainCover.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <vector>
#include <chrono>
#include <string>

class RainSystem;

struct RainLanding            // one near drop that has landed and is still within its splash life
{
    glm::vec3 point;          // splash position on the surface (spread within the cell's free radius)
    glm::vec3 normal;         // surface normal of the sample
    float age;                // s since landing
    float diameter;           // drop diameter, mm
    uint32_t seed;            // the drop's per-cycle seed (cs), for variant / rotation picks
    uint8_t surface;          // RainSurface of the sample
    float fade = 1.0f;        // distance cross-fade; the mid ring fades at both ring edges, near landings do not
    float cellFade = 1.0f;    // Part D: fade in over 0.6 s from the cell's knownAt, so a late cell never pops
    bool mid = false;         // true = a mid-ring slot (RAIN_DESIGN.md 8.2 "Mid"), not a landed drop
    float freeRadius = 0.0f;  // m, how far the surface around the sample is verified flat (near landings only)
};

struct RainDrop            // one drop, shaped for the camera of its block's turn
{
    glm::vec3 head;        // leading end (the drop), world
    glm::vec3 centre;      // middle of the streak
    glm::vec3 axis;        // unit motion direction
    float length = 0.0f;   // m
    float coreWidth = 0.0f;    // m, never under the minimum on-screen width
    float quadWidth = 0.0f;    // m, the tile's full width around the core
    float alpha = 0.0f;
    glm::vec3 radiance;    // lit, before fog
    glm::vec3 velocity;    // m per s of rain time
    float end = 0.0f;      // s of rain time until its head lands
    uint8_t band = 0;      // 0 = near (D), 1 = bokeh (B)
};

class RainDropEmitter : public ParticleEmitter
{
public:
    explicit RainDropEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: picks the blocks whose turn it is
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>& jobs) override;   // simulates those, moves all drops on
    void PreFinalize() override;                           // adds up what the jobs did; the cover for the next frame
    void FinalizeFrameData() override;                     // texture + commit to rainCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&rainCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's rain_streaks.png
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

    // All splashing now, of the blocks' last turns: this frame's come later. After Update, same thread.
    void CollectLandings(std::vector<RainLanding>& out) const;

    // The splashes to draw, built at their block's turn (RainSplashEmitter::Build). Valid from PreFinalize on.
    template <typename Visit>
    void ForEachSplashes(Visit visit) const
    {
        visit(ringSplashes);
        for (const Quarter* quarter : visible)
            visit(quarter->splashes);
    }

    // The near band's expected landings per second per cover cell at density sheet `sheet`.
    static float NearLandingRate(const RainWeather& weather, const RainProfile& p, float sheet);
    // Share of the near band's landing rate that single splashes (near drops and mid ring) still show at this
    // horizontal distance. The far splash patches make up the rest (RAIN_DESIGN.md 8).
    static float SingleSplashShare(const RainProfile& p, float distance);

private:
    struct BandFrame;   // defined in the .cpp: per-band values of one frame
    struct Column;      // one wrap column of the window this frame
    struct DropEnd;     // where one drop of a column ends

    // One drop as it is drawn: its quad at the time of its block's turn, and how it falls on from there.
    struct FallingQuad
    {
        InstanceData quad;
        glm::vec3 velocity;   // m per s of rain time
        float end;            // s of rain time until it lands
    };
    // A square of columns simulated by one job, all bands of it.
    struct Quarter
    {
        bool partial = false;                  // columns or drops out of view were left out
        bool late = false;                     // there was no time left for it
        double time = 0.0;                     // rain time its drops stand at
        float lumMax = 0.0f;                   // the brightest drop's radiance
        std::vector<FallingQuad> drops;
        std::vector<RainLanding> landings;
        std::vector<InstanceData> splashes;
    };
    static constexpr int kQuarters = 4;         // 2 x 2
    // The quarters that take their turns together (RAIN_DESIGN.md 6.1 "Blocks").
    struct Block
    {
        int32_t x = 0, z = 0;
        bool valid = false;
        double builtAt = 0.0;                  // emitter clock, s
        glm::vec3 forward = glm::vec3(0.0f);   // the view direction it was built for
        std::array<Quarter, kQuarters> quarters;

        bool Partial() const { return std::any_of(quarters.begin(), quarters.end(), [](const Quarter& p) { return p.partial; }); }
    };
    struct Turn
    {
        Block* block;
        int32_t x, z;
        float period;      // s between its turns
        float urgency;     // 1 = due now
        bool fresh;        // holds this block's drops, not long out of date
    };
    // Some of the visible quarters, moved by one job.
    struct Share
    {
        size_t first, last;   // in `visible`
        size_t at;            // where its quads go in `instances`
        float alphaSum = 0.0f;
    };

    void PickTurns(float dt, bool probe);
    void EarlyJob(int job);
    bool SimulateTurns();   // takes quarters until none are left; true for the caller that finished the last one
    void EndTurns();        // the blocks that had their turn are up to date
    void LayOutQuads();     // what is drawn and where its quads go
    static bool BlockInView(const BandFrame& frame, const glm::vec2& mid, float distance);
    void SimulateQuarter(BandFrame& nearFrame, BandFrame& closeFrame, const Turn& turn, int index);
    void SimulateBokeh();   // blurred drops right in front of the camera
    void MoveQuads(Share& share);
    static FallingQuad ToQuad(const BandFrame& frame, const RainDrop& drop, float dist, uint32_t seed);

    // One band's columns (RAIN_DESIGN.md 6.1 / spec 7.2), in steps. The bands' tables: 0 = near drops, 1 = blurred drops
    // right in front of the camera, 2 = more near drops close by.
    void SimulateColumns(BandFrame& frame, int32_t firstX, int32_t firstZ, int cells);
    void SimulateMidRing();   // stateless splash slots of the mid ring (RAIN_DESIGN.md 8.2 "Mid")
    void CheckFloatingEnd(const RainCoverSample& smp, const glm::vec3& end, float yBot);   // look test: ground under a drop's end?
    void ProbeFloatingEnds();   // look test: trace the drop ends collected this frame back to the ground

    // One drop end to probe: the sample is copied, because the cover slots are reused as the camera moves.
    struct FloatEnd
    {
        RainCoverSample sample;
        glm::vec3 end;
        float yBot;   // window bottom of this drop: a steep sample below it ends the drop by design, not on a wall
    };

    RainSystem* owner = nullptr;

    // A slot is an endless train of drops, `spacing` apart, falling through world height: member n is at
    // y = offset + n * spacing - fallSpeed * t. A slot keeps what all its members share; position depends on the
    // rain time and the world only, never on the camera.
    struct DropSlot
    {
        uint32_t seed = 0;
        float rank = 0.0f;
        float handOver = 0.0f;     // m, where past the near range this slot hands over to the distant sheets
        float handPick = 0.0f;     // its rank in the hand-over zone
        float thinPick = 0.0f;     // its rank in the far thinning
        float diameter = 0.0f;     // mm
        float fallSpeed = 0.0f;    // m/s
        float accept = 0.0f;       // share of this drop size the current rain rate keeps
        double offset = 0.0;       // m, where the train's members stand at t = 0
        double spacing = 0.0;      // m between two members
        double perMetre = 0.0;     // 1 / spacing
        glm::vec2 turbulence;      // this slot's own lean, sideways metres per metre fallen
        float lean = 0.0f;         // the most a member's slant can differ from the cover's slant, gusts included (FillLeans)
    };
    struct SlotColumn
    {
        int32_t ix = 0, iz = 0;
        uint32_t generation = 0;   // 0 = never filled
        uint32_t leanGeneration = 0;
        float lambda = -1.0f;      // the rain rate the slots' accept values were computed for
        float lean = 0.0f;         // the largest slot lean of the column
        float thinPick = 0.0f;     // the lowest thinPick of its slots: the last one the thinning removes
    };
    struct BandSlots
    {
        std::vector<SlotColumn> columns;   // wrap size x wrap size
        std::vector<DropSlot> slots;       // layers per column
        std::array<float, 2> slabs{};      // the slab heights the trains were computed with
        std::array<float, 5> leanInputs{};     // wind and cover slant values the leans were computed with
        uint32_t generation = 0;           // bumped when `slabs` changes
        uint32_t leanGeneration = 0;       // bumped when `leanInputs` changes
    };
    // One drop of a train this frame.
    struct TrainMember
    {
        uint32_t seed;     // for variant picks, its own per member
        float y;           // world height of the drop
        glm::vec2 h;       // rain-space position of its path
        glm::vec2 slant;   // sideways metres per metre fallen (wind + turbulence)
    };

    BandSlots& PrepareSlots(const BandFrame& frame);   // the band's slot table, invalidated when its inputs change
    bool CullColumn(const BandFrame& frame, Column& column) const;   // window, thinning, view, cover: any work here?
    void RefreshAccept(const BandFrame& frame, Column& column) const;   // the slots' accept after a rain rate change
    void ResolveColumn(BandFrame& frame, Column& column);    // density sheet, edge samples, cell fade, landing range
    void SimulateSlot(BandFrame& frame, Column& column, const DropSlot& slot);
    static DropEnd EndOf(const BandFrame& frame, const Column& column, const glm::vec2& h);
    void LandSplashes(const BandFrame& frame, const Column& column, const DropSlot& slot);
    void DrawTrain(BandFrame& frame, const Column& column, const DropSlot& slot, float slotFade, float thinShare);
    static float ShapeNearDrop(const BandFrame& frame, const Column& column, const DropSlot& slot, float slotFade,
                               RainDrop& drop);
    static void ShapeBokehDrop(const BandFrame& frame, const DropSlot& slot, float slotFade, RainDrop& drop);
    void FinishDrop(BandFrame& frame, const Column& column, uint32_t seed, float thinShare, float gain, RainDrop& drop);

    // Starts over a column's slots: the cell's hashes when the wrap slot holds a new cell, the train values always.
    void FillColumn(SlotColumn& column, DropSlot* slots, const BandFrame& frame, bool newCell) const;
    // How far the wind takes each slot off the cover's slant: apart, the wind changes often and trains do not.
    static void FillLeans(SlotColumn& column, DropSlot* slots, const BandFrame& frame);
    TrainMember MemberOf(const DropSlot& slot, const SlotColumn& column, int64_t n, double t);
    // The lowest and highest height a column's drops can land at (all four sub-samples of an edge cell), and whether
    // some of them hit nothing at all.
    static void LandingRange(const RainCoverSample& smp, const RainEdgeSamples* edge, float& low, float& high, bool& open);
    // Gusty wind near rain time t, from a table of fixed times: the same answer whoever asks and whenever.
    glm::vec2 GustWind(double t) const;
    void PrepareWind(const BandFrame& frame);   // fills the table for the drops of this frame's window

    struct WindSample
    {
        int64_t step = 0;
        uint32_t generation = 0;   // 0 = empty
        glm::vec2 wind;
    };
    std::array<WindSample, 1024> windTable{};
    std::array<float, 3> windInputs{};   // direction, speed and gustiness the table was filled for
    uint32_t windGeneration = 1;
    double midCycles = 0;       // where the mid ring is in its slot cycle, in cycles
    BandSlots bandSlots[3];

    static constexpr int kBlockWrap = 32;            // blocks across the torus they are kept on
    static constexpr size_t kQuadsPerJob = 3000;
    std::vector<Block> blocks = std::vector<Block>(kBlockWrap * kBlockWrap);
    Quarter bokeh;
    double bokehBuiltAt = -1.0;                      // emitter clock, s
    bool bokehShown = false;
    std::vector<Turn> turns;                         // this frame's blocks in view, the most urgent first
    float turnCredit = 0.0f;                         // turns to give, carried from frame to frame
    size_t turnsGiven = 0;                           // the first so many of `turns` are simulated this frame

    // The early jobs: each takes quarters to simulate until there are none left, the one that ends the last lays the
    // quads out, and then each takes shares of them. So nobody waits longer than for a quarter somebody is at already.
    static constexpr int kMaxJobs = 8;
    static constexpr size_t kQuartersPerJob = 3;     // more jobs with less work each wait for each other instead of gaining
    std::atomic<size_t> nextQuarter{ 0 }, quartersOver{ 0 }, nextShare{ 0 };
    std::atomic<bool> laidOut{ false };
    std::chrono::steady_clock::time_point jobsStart;
    std::array<float, kMaxJobs> jobMs{};
    double clock = 0.0;                              // s of real time
    double drawTime = 0.0;                           // rain time of this frame
    std::vector<const Quarter*> visible;               // what this frame draws
    std::vector<RainLanding> ringLandings;           // the mid ring's, new every frame
    std::vector<InstanceData> ringSplashes;
    std::vector<Share> shares;
    std::vector<FloatEnd> floatEnds;   // drop ends the look test probes, cleared each Update
    std::vector<float> steepGaps;      // distance of the steep drop ends from their wall plane (m), look test
    std::vector<InstanceData> instances;   // kept larger than what is drawn
    size_t instanceCount = 0;

    RainDrawCommand rainCommand;    // ParticleEmitter::drawCommand is private; we own ours

};
