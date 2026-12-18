#pragma once

#include <memory>
#include <vector>

#include <bgfx/bgfx.h>

#include "../../glm.h"
#include "../Abstractions/RenderTexture.h"
#include "PostProcessEffect.h"

class RenderCamera;
class Shader;

// Everything one stack Render call knows about. Effects read Source and Depth, rewrite
// Source through Destination, and the last pass writes Source into Output.
class PostProcessContext
{
public:
	RenderCamera* Camera = nullptr;
	RenderTexture* Source = nullptr;      // the picture so far; rewriting effects read it and the stack swaps after each
	RenderTexture* Destination = nullptr; // where a rewriting effect writes; nullptr for add-type effects
	RenderTexture* Depth = nullptr;
	bgfx::FrameBufferHandle Output = BGFX_INVALID_HANDLE;   // the target the stack copies into when no composite runs
	ivec2 OutputSize = ivec2(0);
	bool SceneIsHdr = true;

	// The shader of the first CompositeEffect in the stack, so add-type effects can hand
	// their results to it (RENDERING_PLAN.md 5.9). nullptr when the stack has no composite.
	Shader* Composite = nullptr;

	// Borrows a texture from Renderer::TexturePool for this frame and remembers it;
	// the stack returns all of them when Render ends.
	RenderTexture* GetTemporaryTexture(ivec2 size, TextureFormat format);

	// The textures borrowed through GetTemporaryTexture this frame.
	std::vector<RenderTexture*> Temporaries;

	// Draws one full-screen quad with the shader; the caller has already set up the view.
	void DrawFullscreen(Shader* shader);
};

// The per-camera post-processing stack (RENDERING_PLAN.md 5.9). Effects run in list
// order per stage; the composite (if any) is the last pass and writes into the output.
class PostProcessStack
{
public:
	// Creates the effect, Init()s it and appends it; returns it for setup.
	template<typename T> T* Add()
	{
		auto effect = std::make_unique<T>();
		T* raw = effect.get();
		raw->Init();
		Effects.push_back(std::move(effect));
		return raw;
	}

	// The first effect that is a T (dynamic_cast, so a game's composite subclass is found); nullptr when there is none.
	template<typename T> T* Get()
	{
		for (auto& effect : Effects)
		{
			T* cast = dynamic_cast<T*>(effect.get());
			if (cast)
				return cast;
		}
		return nullptr;
	}

	void Render(RenderCamera& camera, RenderTexture* scene, RenderTexture* depth, bgfx::FrameBufferHandle output, ivec2 outputSize);

	static inline TextureFormat HdrFormat = TextureFormat::RG11B10F;
	static inline TextureFormat LdrFormat = TextureFormat::RGBA8;

	std::vector<std::unique_ptr<PostProcessEffect>> Effects;
};
