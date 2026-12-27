// RainLighting - lightvol sample, Henyey-Greenstein phase, level fog on particle colour (RAIN_DESIGN.md 9).

#pragma once

#include <glm/glm.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

struct RainLightParams
{
    float kAmbient = 1.0f;
    float kBack = 0.3f;
    float kForward = 0.15f;
    float glintCap = 3.0f;
    bool flipDirection = false;
};

// The BSP lightvol answer for one point: everything Shade needs before the per-drop phase.
struct RainLightSample
{
    glm::vec3 ambient = glm::vec3(0.0f);
    glm::vec3 direct = glm::vec3(0.0f);
    glm::vec3 direction = glm::vec3(0.0f);
};

// Per-frame cache of those samples: the BSP lookup is the expensive part of Shade, and drops crowd into few
// cells, so one sample serves every drop inside a 0.5 m cell. The owner clears it once per frame.
class RainLightCache
{
public:
    void Clear();
    RainLightSample Get(const glm::vec3& pos);   // the cell's sample, looked up on first use; from any thread
    // The level light volume's own value at pos, for callers that need it exact: the trilinear blend of the
    // grid's eight nodes, each decoded once instead of eight nodes per lookup. Nodes lit only by constant light
    // styles are kept until the level changes, the others for one frame. Several threads may ask at once.
    RainLightSample Interpolated(const glm::vec3& pos);

    static constexpr float CELL = 0.5f;   // m

private:
    static uint64_t CellKey(const glm::vec3& p);

    static constexpr int kTableBits = 15;                // 32768 cells by value (10 MB), several times those in view
    static constexpr size_t kMaxConstantNodes = 1 << 18; // about 16 MB: a long walk starts over instead of growing

    // The light volume's grid in the BSP's Z-up space and units.
    struct LightGrid
    {
        glm::vec3 mins = glm::vec3(0.0f);
        glm::ivec3 dims = glm::ivec3(0);
        glm::vec3 size = glm::vec3(1.0f);
    };
    struct GridCell
    {
        uint64_t key = 0;
        uint32_t frame = 0;                              // the frame it was filled in; 0 = never
        bool animated = false;                           // then it holds for that frame only
        RainLightSample corner[8];                       // bit 0 = x + 1, bit 1 = y + 1, bit 2 = z + 1
    };
    void FillCell(GridCell& cell, const glm::ivec3& n);
    void ReadGrid();

    std::unordered_map<uint64_t, RainLightSample> cells;
    std::mutex cellsMutex;

    // Light grid: a direct-mapped table of cells over the nodes they are read from.
    std::vector<GridCell> table = std::vector<GridCell>(size_t{ 1 } << kTableBits);
    std::array<std::atomic_flag, 64> cellLocks{};          // each for every 64th cell of the table, held for one lookup
    std::mutex nodesMutex;                                 // for the two maps below
    std::unordered_map<uint64_t, RainLightSample> constantNodes;   // kept for the level
    std::unordered_map<uint64_t, RainLightSample> animatedNodes;   // this frame only
    uint32_t gridLevel = 0;    // Level::CurrentLevelChangeId the kept values were read from
    uint32_t frame = 1;
    LightGrid grid;            // read from the level at the start of a frame
};

class RainLighting
{
public:
    // Normalised Henyey-Greenstein: isotropic (g = 0) gives 1.
    static float PhaseHG(float cosT, float g);

    // The BSP lightvol answer for one point, looked up directly (no cache). No level -> the zero sample.
    static RainLightSample SampleDirect(const glm::vec3& pos);

    // radiance = A * kAmbient + C * (kBack + kForward * phase), capped at glintCap * (A + C).
    static glm::vec3 Shade(const RainLightSample& s, const glm::vec3& pos, const glm::vec3& camPos, float g,
                           const RainLightParams& p);

    // The FogManager formula the surface shaders apply; particles need it on the CPU.
    static float FogAmount(float dist);   // 0 = none, 1 = only fog
    static glm::vec3 ApplyFog(const glm::vec3& rgb, float dist);
};
