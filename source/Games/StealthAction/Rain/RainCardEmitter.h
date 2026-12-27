// RainCardEmitter - one band of rain sheets (RAIN_DESIGN.md 6.2): band M mid sheets beyond the near range and
// band F far curtains beyond the mid band. Each sheet is drawn as up to three instances on the same quad, one
// per nested density texture (rain_dist_d1 / e2 / e3, Part G), only where the band's cover cascade says the
// cells under its width are open sky. Same own-command pattern as RainDropEmitter, so the generic per-particle
// path never runs for rain.

#pragma once

#include "RainDrawCommand.h"
#include "RainProfile.h"

#include <Particle/ParticleEmitter.h>

#include <glm/glm.hpp>
#include <vector>
#include <string>

class RainSystem;

// Everything that differs between the two sheet bands (RAIN_DESIGN.md 4, 6.2).
struct RainCardBand
{
    float innerFadeWidth = 0.0f;   // the band's inner fade-in width (m); mid: the hand-over zone, far: 7 m
    float outerFadeStart = 0.0f;   // outer fade: 1 - smoothstep(start, end, dH), from the band's outer edge
    float outerFadeEnd = 0.0f;
    float slotCell = 0.0f;         // slot grid cell size in rain space (m)
    float slotOccupancy = 1.0f;    // fraction of the slots a cycle occupies (0..1)
    float widthMin = 0.0f, widthMax = 0.0f;   // card width (m)
    float heightMin = 0.0f, heightMax = 0.0f; // card height (m); heightMin is the floor when topAboveCamera > 0
    float topAboveCamera = 0.0f;   // > 0: the card top reaches this far above the camera (m), far curtains
    float bottomSink = 0.0f;       // the bottom sits this far below the cell's landing height (m)
    float texStreaks = 1.0f;       // world height one texture tile covers, in streak lengths of the drops
    float uRepeat = 1.0f;        // texture variant widths across a sheet: under 1 wider streaks, over 1 finer ones
    float coverStep = 0.0f;        // landY span a sheet's cells must stay below (the cascade's card step)
    bool useCoarse = false;        // placement from the coarse cascade instead of the mid one
    bool isFar = false;            // stats routing: the far band reports far / farBad / farUpdateMs
    float sortDistance = 1.0f;     // draw sort distance (RAIN_DESIGN.md 4 "Draw order")
    float g = 0.75f;               // Henyey-Greenstein g the band glides to with distance
    float RainProfile::* alphaSource = nullptr;   // the profile value scaling this band's alpha

    static RainCardBand Mid();
    static RainCardBand Far();

    // Distance rules the rain layers share with the sheets, so both methods look alike at each distance.
    static float MidOuter(const RainProfile& p);                  // the mid sheets' outer edge (m)
    static float SheetExponent(float distance);                   // the far band's density sheet exponent
    static float FarG(const RainProfile& p, float distance);      // the far band's Henyey-Greenstein g
    // The share of its density-matched alpha a sheet shows on average over its width and its life cycle. The layers
    // cover their whole ring all the time, so they scale by it to be as strong as the sheets.
    static float MeanFill();
};

class RainCardEmitter : public ParticleEmitter
{
public:
    RainCardEmitter(RainSystem* owner, RainCardBand band);

    void Update(float dt) override;                        // game thread: simulate slots, publish cards
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published cards
    void FinalizeFrameData() override;                     // textures + commit to the draw commands
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override
    {
        out.push_back(&cardCommand);
        out.push_back(&cardCommandE2);
        out.push_back(&cardCommandE3);
    }

    void SetLook(const std::string& look);                 // sets the three density textures of the look folder
    bool TextureReady() const;                             // all three are uploaded: safe to draw with

    // Cards sort behind the near drops and splashes (RAIN_DESIGN.md 4 "Draw order"): transparent commands draw
    // back-to-front by SortDistance, and every other rain emitter keeps the default distance of 1. Mid cards 1.5,
    // far curtains 2.0, so the far ones draw behind the mid ones.
    float GetDistanceToCamera() override { return band.sortDistance; }

    float AlphaSum() const { return alphaSum; }   // sum of the drawn instance alphas (Part D poplog)
    int UnkDraw() const { return unkDraw; }       // draws that landed on unknown cover cells (Part D poplog)

private:
    // One card, fully resolved in Update (placement, alpha, radiance) - PreFinalize only places it.
    struct CardRecord
    {
        glm::vec3 centre;      // m, world
        glm::vec3 axis;        // unit, along the mean rain direction (the drop's axial billboard axis)
        float width = 0.0f;    // m
        float height = 0.0f;   // m
        float alpha[3] = { 0.0f, 0.0f, 0.0f };   // instance alpha per density level (d1, e2, e3), fades applied
        glm::vec3 radiance;    // lit, before fog
        float vScale = 1.0f;   // V units per quad height: height / texture height (Part D)
        float vOffset = 0.0f;  // V of the quad top, world-anchored (Part D)
        uint8_t variant = 0;   // 0..3, the atlas column
    };

    void Simulate();
    void CheckFloating(const std::vector<CardRecord>& records) const;   // look test: a card under a roof?

    RainSystem* owner = nullptr;
    RainCardBand band;

    std::vector<CardRecord> building;    // filled by Update on the game thread
    std::vector<CardRecord> published;   // read by PreFinalize under particlesMutex
    std::vector<CardRecord> scratch;     // PreFinalize swaps it with published, so the cards are never copied
    std::vector<InstanceData> instances;       // density level 0 (rain_dist_d1), always drawn
    std::vector<InstanceData> instancesE2;     // density level 1 (rain_dist_e2), only where w2 > 0
    std::vector<InstanceData> instancesE3;     // density level 2 (rain_dist_e3), only where w3 > 0
    float alphaSum = 0.0f;
    int unkDraw = 0;
    float drawRSmooth = 0.0f;      // hysteresis-filtered drawn outer edge (Part D): falls no faster than kDrawEdgeFall

    std::string textureD1, textureE2, textureE3;
    RainDrawCommand cardCommand;     // ParticleEmitter::drawCommand is private; we own ours
    RainDrawCommand cardCommandE2;
    RainDrawCommand cardCommandE3;
};
