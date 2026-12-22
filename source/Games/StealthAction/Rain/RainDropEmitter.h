// RainDropEmitter - bands D (near streaks) and B (bokeh drops), RAIN_DESIGN.md 6.1.
// Builds its own instances and owns its own draw command, like RibbonEmitter does, so the generic
// per-particle path (forced lighting / BSP cull) never runs for rain.

#pragma once

#include <Particle/ParticleEmitter.h>
#include "RainDrawCommand.h"

#include "RainCover.h"

#include <glm/glm.hpp>
#include <array>
#include <unordered_map>
#include <vector>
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

struct RainDrop            // one drop in view, shaped for this frame's camera
{
    glm::vec3 head;        // leading end (the drop), world
    glm::vec3 centre;      // middle of the streak
    glm::vec3 axis;        // unit motion direction
    float length = 0.0f;   // m
    float coreWidth = 0.0f;    // m, never under the minimum on-screen width
    float quadWidth = 0.0f;    // m, the tile's full width around the core
    float alpha = 0.0f;
    glm::vec3 radiance;    // lit, before fog
    uint8_t tile = 0;      // 0..6
    uint8_t band = 0;      // 0 = near (D), 1 = bokeh (B)
};

class RainDropEmitter : public ParticleEmitter
{
public:
    explicit RainDropEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: simulate, publish drops
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published drops
    void FinalizeFrameData() override;                     // texture + commit to rainCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&rainCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's rain_streaks.png
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

    const std::vector<RainLanding>& Landings() const { return landings; }   // valid after Update, same thread

    // The near band's expected landings per second per cover cell at density sheet `sheet`.
    static float NearLandingRate(const RainWeather& weather, const RainProfile& p, float sheet);
    // Share of the near band's landing rate that single splashes (near drops and mid ring) still show at this
    // horizontal distance. The far splash patches make up the rest (RAIN_DESIGN.md 8).
    static float SingleSplashShare(const RainProfile& p, float distance);

private:
    struct BandFrame;   // defined in the .cpp: per-band values of one frame
    struct Column;      // one wrap column of the window this frame
    struct DropEnd;     // where one drop of a column ends

    // One band's columns (RAIN_DESIGN.md 6.1 / spec 7.2), in steps:
    void SimulateBand(uint8_t band);
    void SimulateMidRing();   // stateless splash slots of the mid ring (RAIN_DESIGN.md 8.2 "Mid")
    float FreeRadiusOf(const RainCover& cover, int32_t ix, int32_t iz);   // FreeRadius, memoised per cell for this frame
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
    void ResolveColumn(const BandFrame& frame, Column& column);    // density sheet, edge samples, cell fade, landing range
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
    glm::vec2 GustWind(double t);

    struct WindSample
    {
        int64_t step = 0;
        uint32_t generation = 0;   // 0 = empty
        glm::vec2 wind;
    };
    std::array<WindSample, 1024> windTable{};
    uint32_t windGeneration = 1;
    double midCycles = 0;       // where the mid ring is in its slot cycle, in cycles
    BandSlots bandSlots[2];
    std::vector<float> sheetBlocks;     // the density sheet per block of columns, filled during a band's loop
    std::vector<RainDrop> building;     // filled by Update on the game thread
    std::vector<RainDrop> published;    // read by PreFinalize under particlesMutex
    std::vector<RainDrop> scratch;      // PreFinalize swaps it with published, so the drops are never copied
    std::vector<RainLanding> landings;  // band-0 landings of this Update, read by RainSplashEmitter
    std::unordered_map<uint64_t, float> freeRadius;   // splash spread radius per cell, cleared each Update
    std::vector<FloatEnd> floatEnds;   // drop ends the look test probes, cleared each Update
    std::vector<float> steepGaps;      // distance of the steep drop ends from their wall plane (m), look test
    std::vector<InstanceData> instances;

    RainDrawCommand rainCommand;    // ParticleEmitter::drawCommand is private; we own ours

};
