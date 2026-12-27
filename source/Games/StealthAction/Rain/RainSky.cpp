#include "RainSky.h"

#include <Level.hpp>
#include <BSP/Quake3Bsp.h>
#include <ShaderManager.h>
#include <Shader.hpp>
#include <BgfxStateManager.h>
#include <Camera.h>
#include <Renderer/Abstractions/ViewIdManager.h>

namespace
{
    constexpr uint32_t kVisibleSky = 0xAA;      // stencil mark, back to 0 in the second pass
    constexpr float kTowardsCamera = 1.0e-5f;   // depth offset that hides rounding against the sky as it was drawn

    // projection with its depth row replaced: depth = keep * its own depth + share.
    mat4 WithDepth(mat4 projection, float keep, float share)
    {
        for (int column = 0; column < 4; ++column)
            projection[column][2] = keep * projection[column][2] + share * projection[column][3];
        return projection;
    }

    void DrawSkyFaces(CQuake3BSP& bsp, const mat4& view, const mat4& projection, uint32_t stencil, const glm::ivec4* area)
    {
        Shader* shader = ShaderManager::GetShaderProgram("bsp/vs_bsp", "bsp/fs_bsp_empty");
        if (shader == nullptr)
            return;

        const tBSPModel& world = bsp.models[0];
        for (const MergedModelFacesData& face : bsp.mergedFacesData)
        {
            const int reference = static_cast<int>(face.referenceFace);
            if (reference < world.face || reference >= world.face + world.n_faces || !bsp.cachedFaces[reference].isCube
                || !Camera::frustum.IsBoxVisible(face.bounds.Min, face.bounds.Max))
                continue;

            shader->UseProgram();
            shader->SetUniform("view", view);
            shader->SetUniform("projection", projection);
            shader->SetUniform("model", glm::scale(glm::vec3(1.0f / MAP_SCALE)));
            bgfx::setVertexBuffer(0, bsp.m_worldVBO, face.vertexOffset, face.vertexCount);
            bgfx::setIndexBuffer(bsp.m_worldIBO, face.indexOffset, face.IndexCount);
            bgfx::setStencil(stencil, stencil);
            if (area != nullptr)
                bgfx::setScissor(static_cast<uint16_t>(area->x), static_cast<uint16_t>(area->y), static_cast<uint16_t>(area->z),
                                 static_cast<uint16_t>(area->w));
            BgfxStateManager::Apply();
            shader->Submit(ViewIdManager::GetCurrentId());
        }
        bgfx::setStencil(BGFX_STENCIL_NONE, BGFX_STENCIL_NONE);
    }
}

void RainSky::MoveToInfinity(const mat4& view, const mat4& projection, const glm::ivec4* area)
{
    if (Level::Current == nullptr)
        return;
    CQuake3BSP& bsp = Level::Current->BspData;
    if (bsp.models.empty() || bsp.cachedFaces == nullptr || !bgfx::isValid(bsp.m_worldVBO) || !bgfx::isValid(bsp.m_worldIBO))
        return;

    const auto startState = BgfxStateManager::GetState();
    BgfxStateManager::SetWriteRGB(false);
    BgfxStateManager::SetWriteAlpha(false);
    BgfxStateManager::SetCull(BgfxStateManager::Cull::None);

    // Mark the sky where nothing stands in front of it, then give the marked pixels the far depth. One pass cannot do
    // both, as the depth it tests is the depth it writes.
    BgfxStateManager::SetWriteDepth(false);
    BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
    DrawSkyFaces(bsp, view, WithDepth(projection, 1.0f, -kTowardsCamera),
                 BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(kVisibleSky) | BGFX_STENCIL_FUNC_RMASK(0xFF)
                 | BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_REPLACE, area);

    BgfxStateManager::SetWriteDepth(true);
    BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
    DrawSkyFaces(bsp, view, WithDepth(projection, 0.0f, 0.999999f),
                 BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_REF(kVisibleSky) | BGFX_STENCIL_FUNC_RMASK(0xFF)
                 | BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP | BGFX_STENCIL_OP_PASS_Z_ZERO, area);

    BgfxStateManager::SetState(startState);
}
