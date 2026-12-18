#pragma once

#include <bgfx/bgfx.h>

#include "../../glm.h"

// One post-processing pass in the stack (RENDERING_PLAN.md 5.9). Hdr-stage effects run
// before Ldr-stage ones; the stack swaps Source and Destination after every effect
// that rewrites the image.
enum class PostProcessStage { Hdr, Ldr };

class PostProcessContext;

class PostProcessEffect
{
public:
	bool Enabled = true;

	virtual ~PostProcessEffect() = default;

	virtual void Init() {}                                     // load shaders with ShaderManager::GetShaderProgram
	virtual PostProcessStage GetStage() const { return PostProcessStage::Ldr; }
	virtual bool IsActive() const { return Enabled; }          // inactive = no pass at all
	virtual bool WritesImage() const { return true; }          // false for add-type effects: no Destination, no swap
	virtual void Render(PostProcessContext& context) = 0;
	virtual void ReleaseResources() {}                         // free own textures; the stack calls it when an effect stays inactive
};
