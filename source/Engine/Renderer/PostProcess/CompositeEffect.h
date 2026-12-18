#pragma once

#include "PostProcessEffect.h"

#include "../../Shader.hpp"

// The engine's last pass: the game's fs_postprocessing shader (FXAA, LUT, posterize,
// dither) blits the stack's picture into the target frame buffer. A game that wants its
// own composite subclasses this and replaces the instance in its startup code.
class CompositeEffect : public PostProcessEffect
{
public:
	bool FxaaEnabled = false;

	// The fs_postprocessing shader; add-type effects hand their results to it.
	Shader* GetShader() const { return shader; }

	void Init() override;
	void Render(PostProcessContext& context) override;

protected:
	Shader* shader = nullptr;
};
