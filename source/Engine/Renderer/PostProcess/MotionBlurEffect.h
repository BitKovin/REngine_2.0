#pragma once

#include "PostProcessEffect.h"

#include "../../Shader.hpp"
#include "../Abstractions/RenderTexture.h"

// Motion blur moved out of Renderer (RENDERING_PLAN.md, Phase C). It is not added to any
// stack by default, matching the old `blurEnabled = false`.
class MotionBlurEffect : public PostProcessEffect
{
public:
	float Persistence = 0.20f;
	float MotionScale = 3.0f;

	PostProcessStage GetStage() const override { return PostProcessStage::Hdr; }

	void Init() override;
	void Render(PostProcessContext& context) override;
	void ReleaseResources() override;
	~MotionBlurEffect() override;

protected:
	Shader* blurShader = nullptr;
	Shader* blurApplyShader = nullptr;

	// The frame-to-frame accumulation history, created the first time Render runs.
	RenderTexture* accumulated = nullptr;
};
