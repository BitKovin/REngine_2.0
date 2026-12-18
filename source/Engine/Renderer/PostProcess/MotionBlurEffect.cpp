// MotionBlurEffect.cpp — motion blur moved out of Renderer (RENDERING_PLAN.md, Phase C).
#include "MotionBlurEffect.h"

#include "../../EngineMain.h"
#include "../../Time.hpp"
#include "../../ShaderManager.h"
#include "../../BgfxStateManager.h"
#include "../Abstractions/ViewIdManager.h"
#include "PostProcessStack.h"

// Same clear color the Renderer used for the accumulate pass (RGBA packed 0xRRGGBBAA).
static constexpr uint32_t kClearBlack = 0x000000ff;

void MotionBlurEffect::Init()
{
	blurShader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_motionBlur");
	blurApplyShader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_motionBlur_apply");
}

MotionBlurEffect::~MotionBlurEffect()
{
	ReleaseResources();
}

void MotionBlurEffect::ReleaseResources()
{
	delete accumulated;
	accumulated = nullptr;
}

void MotionBlurEffect::Render(PostProcessContext& context)
{
	if (!accumulated)
	{
		// RGBA16F on purpose: the blur keeps its strength in the alpha of its own history, which RG11B10F does not have.
		accumulated = new RenderTexture(context.Source->width(), context.Source->height(),
			TextureFormat::RGBA16F);
		accumulated->SetName("MotionBlurAccumulated");
	}
	accumulated->resize(context.Source->width(), context.Source->height());

	ViewIdManager::GiveNextId();
	bgfx::setViewMode(ViewIdManager::GetCurrentId(), bgfx::ViewMode::Sequential);

	// ---- Motion blur accumulate pass ----
	RenderTexture* result = context.GetTemporaryTexture(
		ivec2(context.Source->width(), context.Source->height()), TextureFormat::RGBA16F);
	result->setAsRenderTarget();

	bgfx::setViewClear(ViewIdManager::GetCurrentId(),
		BGFX_CLEAR_COLOR, kClearBlack, 1.0f, 0);

	bgfx::setViewName(ViewIdManager::GetCurrentId(), "Motion Blur Accumulate Pass");

	blurShader->UseProgram();
	blurShader->SetTexture("uAccumulated", accumulated->textureHandle());
	blurShader->SetTexture("uCustomIdTex", context.Camera->customIdResolveBuffer->textureHandle());
	blurShader->SetUniform("uDeltaTime", EngineMain::MainInstance->Paused
		? 0.0f
		: Time::DeltaTimeFNoTimeScale);
	blurShader->SetUniform("GameTime", (float)Time::GameTime);
	blurShader->SetUniform("uPersistence", Persistence);
	blurShader->SetUniform("uMotionScale", MotionScale);
	blurShader->SetTexture("screenTexture", context.Source->textureHandle());

	BgfxStateManager::Reset();
	BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
	BgfxStateManager::Apply();
	context.DrawFullscreen(blurShader);

	accumulated->copyFrom(result);

	// ---- Motion blur apply pass ----
	context.Destination->setAsRenderTarget();

	bgfx::setViewName(ViewIdManager::GetCurrentId(), "Motion Blur Apply Pass");

	blurApplyShader->UseProgram();
	blurApplyShader->SetTexture("screenTexture", context.Source->textureHandle());
	blurApplyShader->SetTexture("blurTexture", accumulated->textureHandle());

	BgfxStateManager::Reset();
	BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
	BgfxStateManager::Apply();
	context.DrawFullscreen(blurApplyShader);
}
