// CompositeEffect.cpp — the final blit pass of the post-processing stack.
#include "CompositeEffect.h"

#include "../../ShaderManager.h"
#include "../../BgfxStateManager.h"
#include "../Abstractions/ViewIdManager.h"
#include "PostProcessStack.h"

void CompositeEffect::Init()
{
	shader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_postprocessing");
}

void CompositeEffect::Render(PostProcessContext& context)
{
	// The final blit into the target frame buffer, as a high view id allocated after all
	// scene passes so bgfx executes it after them (the old Renderer::RenderLevel code).
	ViewIdManager::GiveNextId();

	bgfx::setViewRect(ViewIdManager::GetCurrentId(), 0, 0,
		static_cast<uint16_t>(context.OutputSize.x),
		static_cast<uint16_t>(context.OutputSize.y));
	bgfx::setViewFrameBuffer(ViewIdManager::GetCurrentId(), context.Output);

	shader->UseProgram();
	shader->SetTexture("screenTexture", context.Source->textureHandle());
	shader->SetTexture("depthTexture", context.Depth->textureHandle());
	shader->SetUniform("screenResolution", context.OutputSize);
	shader->SetUniform("fxaaEnabled", FxaaEnabled);

	BgfxStateManager::Reset();
	BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
	BgfxStateManager::Apply();
	context.DrawFullscreen(shader);
}
