// RainSprite - what the ground emitters (spray, far splash patches) share: the upright billboard, the texture
// readiness test and the commit of their fs_rain_spray draw command.

#pragma once

#include <Particle/ParticleDrawCommand.h>
#include <AssetRegistry.h>
#include <VertexData.h>

#include <glm/glm.hpp>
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

    // AssetRegistry's cross-thread readiness signal (AssetLoadState.h): Visual means the bgfx upload landed.
    inline bool Ready(const Texture* tex)
    {
        return tex != nullptr && tex->loadState.currentTier.load(std::memory_order_acquire) == AssetLoadTier::Visual;
    }

    // Hands the frame's instances to the command. The registry frees textures at a level change, so the texture is
    // fetched by path every frame; until its upload lands nothing draws.
    inline void Commit(ParticleDrawCommand& command, std::vector<InstanceData>& instances, const std::string& texture,
                       const std::string& shader)
    {
        Texture* tex = AssetRegistry::GetTextureFromFile(texture);
        command.Instances = std::move(instances);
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
