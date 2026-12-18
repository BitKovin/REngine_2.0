#pragma once

#include <cstdint>
#include <vector>

#include "../../glm.h"
#include "RenderTexture.h"

// Pool of full-screen post-processing textures (RENDERING_PLAN.md, Phase C). Effects
// borrow textures for one frame through PostProcessContext; the pool hands out the same
// textures again instead of churning GPU memory, and deletes free ones nobody has taken
// for a while.
class RenderTexturePool
{
public:
	~RenderTexturePool();

	// A free texture with this size and requested format, or a new one: Texture2D,
	// no MSAA, named "PostProcessTemp", with the default flags the constructor uses.
	RenderTexture* Get(ivec2 size, TextureFormat format);

	// Hand a texture back after the frame that used it.
	void Return(RenderTexture* texture);

	// Deletes free textures that nobody has taken for 120 frames.
	void DeleteUnused(uint64_t frameNumber);

private:
	struct Entry
	{
		RenderTexture* texture = nullptr;
		bool inUse = false;
		uint64_t lastUsedFrame = 0;
	};

	std::vector<Entry> entries;

	// The frame number of the last DeleteUnused call. Get stamps it on the textures it hands out, because the stack hands
	// every texture back before DeleteUnused runs.
	uint64_t currentFrame = 0;
};
