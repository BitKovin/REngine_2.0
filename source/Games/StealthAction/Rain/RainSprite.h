// RainSprite - what the sprite emitters share: the spots of the view each one shows, the upright billboard, the texture
// readiness test and the commit of their fs_rain_spray draw command.

#pragma once

#include "RainWeather.h"

#include <Particle/ParticleDrawCommand.h>
#include <AssetRegistry.h>
#include <VertexData.h>

#include <glm/glm.hpp>
#include <cmath>
#include <string>
#include <vector>

namespace RainSprite
{
    // A quad standing on world up that turns around it to face the camera.
    inline InstanceData Upright(const glm::vec3& centre, float width, float height, const glm::vec3& cam,
                                const glm::vec3& camRight)
    {
        const glm::vec3 up(0.0f, 1.0f, 0.0f);
        glm::vec3 toCam = cam - centre;
        toCam.y = 0.0f;
        if (glm::length(toCam) < 1e-4f)
            toCam = camRight;
        const glm::vec3 dir = glm::normalize(toCam);
        InstanceData inst;
        inst.model[0] = glm::vec4(glm::normalize(glm::cross(up, dir)) * width, 0.0f);
        inst.model[1] = glm::vec4(up * height, 0.0f);
        inst.model[2] = glm::vec4(dir, 0.0f);
        inst.model[3] = glm::vec4(centre, 1.0f);
        return inst;
    }

    // Which spots of the view a drop or splash shows (rain_water.sh rainSpriteGaze): whole atlases to the right, which
    // the repeating texture does not notice.
    constexpr uint32_t kGazes = 64;
    inline glm::vec4 WithGaze(glm::vec4 uv, uint32_t seed)
    {
        uv.x += static_cast<float>(seed % kGazes);
        return uv;
    }

    // The same for a splash that stays where it is: its place is its seed.
    inline uint32_t GazeAt(const glm::vec3& point)
    {
        return RainHash::Hash(RainHash::Cell(static_cast<int32_t>(std::floor(point.x * 32.0f)),
                                             static_cast<int32_t>(std::floor(point.z * 32.0f))), 0x47415A45u);   // "GAZE"
    }

    // AssetRegistry's cross-thread readiness signal (AssetLoadState.h): Visual means the bgfx upload landed.
    inline bool Ready(const Texture* tex)
    {
        return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
    }

    // The command's texture and state for this frame. The registry frees textures at a level change, so the texture is
    // fetched by path every frame; until its upload lands nothing draws.
    inline void Commit(ParticleDrawCommand& command, const std::string& texture, const std::string& shader)
    {
        Texture* tex = AssetRegistry::GetTextureFromFile(texture);
        if (!Ready(tex))
        {
            command.Instances.clear();
            tex = nullptr;
        }
        command.ResolvedTexture = tex;
        command.IsDecal = false;
        command.PixelShader = shader;
        command.BlendMode = BgfxStateManager::Blend::Alpha;
    }
}
