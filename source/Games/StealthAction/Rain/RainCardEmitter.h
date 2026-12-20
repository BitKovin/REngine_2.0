// RainCardEmitter - one band of rain cards (RAIN_DESIGN.md 6.2): band M mid cards 10-45 m out and band F far
// curtains 35-220 m. One atlas quad per slot, drawn only where the band's cover cascade says the column and its
// neighbours are open sky. Same own-command pattern as RainDropEmitter, so the generic per-particle path never
// runs for rain.

#pragma once

#include "RainProfile.h"

#include <Particle/ParticleEmitter.h>

#include <glm/glm.hpp>
#include <vector>
#include <string>

class RainSystem;

// Everything that differs between the two card bands (RAIN_DESIGN.md 4, 6.2).
struct RainCardBand
{
    float bandInner = 0.0f;        // slots are visited only within this horizontal range (m)
    float bandOuter = 0.0f;
    float innerFadeStart = 0.0f;   // the inner fade's far edge (m); 0 = the profile's nearRange (band M)
    float innerFadeWidth = 0.0f;   // the inner fade's width (m), hashed edge like band M's
    float outerFadeStart = 0.0f;   // outer fade: 1 - smoothstep(start, end, dH)
    float outerFadeEnd = 0.0f;
    float slotCell = 0.0f;         // slot grid cell size in rain space (m)
    float slotOccupancy = 1.0f;    // fraction of the slots a cycle occupies (0..1)
    float widthMin = 0.0f, widthMax = 0.0f;   // card width (m)
    float heightMin = 0.0f, heightMax = 0.0f; // card height (m); heightMin is the floor when topAboveCamera > 0
    float topAboveCamera = 0.0f;   // > 0: the card top reaches this far above the camera (m), far curtains
    float bottomSink = 0.0f;       // the bottom sits this far below the cell's landing height (m)
    float sheetPower = 1.0f;       // density sheet exponent in the alpha (far: 2, so gusts show far away)
    const char* textureName = "";  // atlas file name inside the look folder
    bool useCoarse = false;        // placement from the coarse cascade instead of the mid one
    bool isFar = false;            // stats routing: the far band reports far / farBad / farUpdateMs
    float sortDistance = 1.0f;     // draw sort distance (RAIN_DESIGN.md 4 "Draw order")
    float g = 0.75f;               // Henyey-Greenstein g
    float RainProfile::* alphaSource = nullptr;   // the profile value scaling this band's alpha

    static RainCardBand Mid();
    static RainCardBand Far();
};

class RainCardEmitter : public ParticleEmitter
{
public:
    RainCardEmitter(RainSystem* owner, RainCardBand band);

    void Update(float dt) override;                        // game thread: simulate slots, publish cards
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published cards
    void FinalizeFrameData() override;                     // texture + commit to cardCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&cardCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's band atlas
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

    // Cards sort behind the near drops and splashes (RAIN_DESIGN.md 4 "Draw order"): transparent commands draw
    // back-to-front by SortDistance, and every other rain emitter keeps the default distance of 1. Mid cards 1.5,
    // far curtains 2.0, so the far ones draw behind the mid ones.
    float GetDistanceToCamera() override { return band.sortDistance; }

private:
    // One card, fully resolved in Update (placement, alpha, radiance) - PreFinalize only places it.
    struct CardRecord
    {
        glm::vec3 centre;      // m, world
        glm::vec3 axis;        // unit, along the mean rain direction (the drop's axial billboard axis)
        float width = 0.0f;    // m, never more than the band's cover cell
        float height = 0.0f;   // m
        float alpha = 0.0f;    // final, visibility, sheet and life/band fades applied
        glm::vec3 radiance;    // lit, before fog
        float vScroll = 0.0f;  // V offset of the scrolling texture, wrapped to [0, 1)
        uint8_t variant = 0;   // 0..3, the atlas column
    };

    void Simulate();
    void CheckFloating(const std::vector<CardRecord>& records) const;   // look test: a card under a roof?

    RainSystem* owner = nullptr;
    RainCardBand band;

    std::vector<CardRecord> building;    // filled by Update on the game thread
    std::vector<CardRecord> published;   // read by PreFinalize under particlesMutex
    std::vector<CardRecord> scratch;     // PreFinalize swaps it with published, so the cards are never copied
    std::vector<InstanceData> instances;

    ParticleDrawCommand cardCommand;     // ParticleEmitter::drawCommand is private; we own ours
};
