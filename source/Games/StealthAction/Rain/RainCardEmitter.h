// RainCardEmitter - band M: mid cards 10-45 m out (RAIN_DESIGN.md 6.2). One atlas quad per slot, drawn only
// where the mid cover cascade says the column and its neighbours are open sky. Same own-command pattern as
// RainDropEmitter, so the generic per-particle path never runs for rain.

#pragma once

#include <Particle/ParticleEmitter.h>

#include <glm/glm.hpp>
#include <vector>
#include <string>

class RainSystem;

class RainCardEmitter : public ParticleEmitter
{
public:
    explicit RainCardEmitter(RainSystem* owner);

    void Update(float dt) override;                        // game thread: simulate slots, publish cards
    void PreFinalizeEarlyJobs(std::vector<std::function<void()>>&) override {}
    void PreFinalize() override;                           // build instances from the published cards
    void FinalizeFrameData() override;                     // texture + commit to cardCommand
    void CollectDrawCommands(std::vector<IDrawCommand*>& out) override { out.push_back(&cardCommand); }

    void SetLook(const std::string& look);                 // sets `texture` to the look's rain_cards_mid.png
    bool TextureReady() const;                             // the look's atlas texture is uploaded: safe to draw with

    // Cards sort behind the near drops and splashes (RAIN_DESIGN.md 4 "Draw order"): transparent commands draw
    // back-to-front by SortDistance, and every other rain emitter keeps the default distance of 1.
    float GetDistanceToCamera() override { return kSortDistance; }

private:
    // One card, fully resolved in Update (placement, alpha, radiance) - PreFinalize only places it.
    struct CardRecord
    {
        glm::vec3 centre;      // m, world
        glm::vec3 axis;        // unit, along the mean rain direction (the drop's axial billboard axis)
        float width = 0.0f;    // m, never more than the 2 m mid cover cell
        float height = 0.0f;   // m
        float alpha = 0.0f;    // final, visibility, sheet and life/band fades applied
        glm::vec3 radiance;    // lit, before fog
        float vScroll = 0.0f;  // V offset of the scrolling texture, wrapped to [0, 1)
        uint8_t variant = 0;   // 0..3, the atlas column
    };

    void Simulate();
    void CheckFloating(const std::vector<CardRecord>& records) const;   // look test: a card under a roof?

    RainSystem* owner = nullptr;

    std::vector<CardRecord> building;    // filled by Update on the game thread
    std::vector<CardRecord> published;   // read by PreFinalize under particlesMutex
    std::vector<CardRecord> scratch;     // PreFinalize swaps it with published, so the cards are never copied
    std::vector<InstanceData> instances;

    ParticleDrawCommand cardCommand;     // ParticleEmitter::drawCommand is private; we own ours

    // Sort distance: larger than the other rain emitters' 1, so cards draw behind them.
    static constexpr float kSortDistance = 1.5f;
};
