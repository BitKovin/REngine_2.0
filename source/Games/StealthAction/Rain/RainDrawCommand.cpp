#include "RainDrawCommand.h"
#include "RainSky.h"

#include <Particle/ParticleEmitter.h>
#include <ShaderManager.h>
#include <Shader.hpp>
#include <Renderer/Renderer.h>
#include <Renderer/Abstractions/ViewIdManager.h>

#include <algorithm>
#include <cstring>

void RainDrawCommand::DrawForward(const mat4& view, const mat4& projection)
{
    const size_t wanted = std::min(Instances.size(), Count);
    if (wanted == 0)
        return;

    if (PastSky)
        RainSky::MoveToInfinity(view, projection);
    Draw(Instances.data(), wanted, PixelShader, view, projection);
}

void RainDrawCommand::Draw(const InstanceData* quads, size_t wanted, const std::string& pixelShader, const mat4& view,
                           const mat4& projection) const
{
    // ParticleDrawCommand::DrawForward with extra bindings: UseProgram resets every uniform and texture, so they
    // cannot be set around the engine's call.
    ParticleEmitter::InitBilboardVaoIfNeeded();
    const bgfx::VertexBufferHandle vbh = ParticleEmitter::GetBillboardVbh();
    const bgfx::IndexBufferHandle ibh = ParticleEmitter::GetBillboardIbh();
    Shader* shader = ShaderManager::GetShaderProgram("vs_instanced_billboard", pixelShader);
    if (!bgfx::isValid(vbh) || !bgfx::isValid(ibh) || shader == nullptr)
        return;

    const uint16_t stride = static_cast<uint16_t>(sizeof(InstanceData));
    const uint32_t count = bgfx::getAvailInstanceDataBuffer(static_cast<uint32_t>(wanted), stride);
    if (count == 0)
        return;
    bgfx::InstanceDataBuffer idb;
    bgfx::allocInstanceDataBuffer(&idb, count, stride);
    std::memcpy(idb.data, quads, static_cast<size_t>(count) * stride);

    const auto startState = BgfxStateManager::GetState();
    BgfxStateManager::SetWriteDepth(false);
    BgfxStateManager::SetCull(BgfxStateManager::Cull::None);
    BgfxStateManager::SetBlend(BlendMode);

    shader->UseProgram();
    shader->SetUniform("view", view);
    shader->SetUniform("projection", projection);
    shader->SetUniform("is_decal", IsDecal);
    shader->SetUniform("modelColor", glm::vec4(1.0f));
    shader->SetUniform("viewmodelScaleFactor", 1);
    shader->SetUniform("isViewmodel", IsViewmodel);
    Renderer::SetSurfaceShaderUniforms(shader);
    shader->SetUniform("viewProjectionInv", glm::inverse(projection * view));
    shader->SetTexture("u_texture", ResolvedTexture);
    // Resolved at the end of a frame: while this one is drawn it still holds the last.
    if (Renderer::Instance != nullptr && Renderer::Instance->MainCamera.colorResolveBuffer != nullptr)
        shader->SetTexture("s_lastFrame", Renderer::Instance->MainCamera.colorResolveBuffer->textureHandle());
    shader->SetUniform("u_rainWater", Water);
    Bind(*shader);

    bgfx::setVertexBuffer(0, vbh);
    bgfx::setIndexBuffer(ibh);
    bgfx::setInstanceDataBuffer(&idb);
    BgfxStateManager::Apply();
    shader->Submit(ViewIdManager::GetCurrentId());
    BgfxStateManager::SetState(startState);
}
