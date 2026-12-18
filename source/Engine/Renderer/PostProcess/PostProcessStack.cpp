// PostProcessStack.cpp — runs the per-camera post-processing stack (RENDERING_PLAN.md 5.9).
#include "PostProcessStack.h"

#include "../Renderer.h"
#include "../Abstractions/ViewIdManager.h"
#include "../../BgfxStateManager.h"
#include "CompositeEffect.h"

RenderTexture* PostProcessContext::GetTemporaryTexture(ivec2 size, TextureFormat format)
{
	RenderTexture* texture = Renderer::Instance->TexturePool.Get(size, format);
	Temporaries.push_back(texture);
	return texture;
}

void PostProcessContext::DrawFullscreen(Shader* shader)
{
	Renderer::Instance->RenderFullscreenQuad(shader);
}

void PostProcessStack::Render(RenderCamera& camera, RenderTexture* scene, RenderTexture* depth, bgfx::FrameBufferHandle output, ivec2 outputSize)
{
	PostProcessContext context;
	context.Camera = &camera;
	context.Source = scene;
	context.Depth = depth;
	context.Output = output;
	context.OutputSize = outputSize;
	// The scene may be LDR (RGB10A2 on Android), so the stack must not assume HDR.
	context.SceneIsHdr = RenderTexture::IsHdrFormat(scene->format());

	CompositeEffect* composite = Get<CompositeEffect>();
	context.Composite = composite ? composite->GetShader() : nullptr;

	// Effects that stay inactive keep no resources; the stack releases them here so a
	// re-enabled effect rebuilds what it needs on its next Render.
	for (auto& effect : Effects)
	{
		if (!effect->IsActive())
			effect->ReleaseResources();
	}

	// Hdr-stage effects run first, then Ldr-stage ones, each in list order.
	for (int stage = 0; stage < 2; stage++)
	{
		const PostProcessStage current = stage == 0 ? PostProcessStage::Hdr : PostProcessStage::Ldr;

		for (auto& effect : Effects)
		{
			if (!effect->IsActive())
				continue;
			if (dynamic_cast<CompositeEffect*>(effect.get()))
				continue;   // the composite is the last pass, not a middle one
			if (effect->GetStage() != current)
				continue;

			if (effect->WritesImage())
			{
				RenderTexture* destination = context.GetTemporaryTexture(
					ivec2(context.Source->width(), context.Source->height()),
					current == PostProcessStage::Hdr
					? (context.SceneIsHdr ? HdrFormat : scene->requestedFormat())
					: LdrFormat);
				context.Destination = destination;
				effect->Render(context);
				context.Source = destination;
				context.Destination = nullptr;
			}
			else
			{
				context.Destination = nullptr;
				effect->Render(context);
			}
		}
	}

	// Final pass: the composite writes the picture itself, or the stack copies it straight
	// into the target with the copy shader.
	if (composite && composite->IsActive())
	{
		composite->Render(context);
	}
	else if (context.Source)
	{
		ViewIdManager::GiveNextId();
		bgfx::setViewRect(ViewIdManager::GetCurrentId(), 0, 0,
			static_cast<uint16_t>(context.OutputSize.x),
			static_cast<uint16_t>(context.OutputSize.y));
		bgfx::setViewFrameBuffer(ViewIdManager::GetCurrentId(), context.Output);

		Shader* copy = Renderer::Instance->copyShader;
		copy->UseProgram();
		copy->SetTexture("screenTexture", context.Source->textureHandle());

		BgfxStateManager::Reset();
		BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
		BgfxStateManager::Apply();
		context.DrawFullscreen(copy);
	}

	// Hand every temporary texture back to the pool.
	for (RenderTexture* texture : context.Temporaries)
		Renderer::Instance->TexturePool.Return(texture);
}

