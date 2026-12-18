// RenderTexturePool.cpp — pool of full-screen post-processing textures.
#include "RenderTexturePool.h"

RenderTexturePool::~RenderTexturePool()
{
	for (Entry& entry : entries)
		delete entry.texture;
}

RenderTexture* RenderTexturePool::Get(ivec2 size, TextureFormat format)
{
	// Reuse a free texture with exactly this size and requested format.
	for (Entry& entry : entries)
	{
		if (!entry.inUse
			&& entry.texture->width() == static_cast<uint32_t>(size.x)
			&& entry.texture->height() == static_cast<uint32_t>(size.y)
			&& entry.texture->requestedFormat() == format)
		{
			entry.inUse = true;
			entry.lastUsedFrame = currentFrame;
			return entry.texture;
		}
	}

	RenderTexture* texture = new RenderTexture(static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), format);
	texture->SetName("PostProcessTemp");
	entries.push_back({ texture, true, currentFrame });
	return texture;
}

void RenderTexturePool::Return(RenderTexture* texture)
{
	for (Entry& entry : entries)
	{
		if (entry.texture == texture)
		{
			entry.inUse = false;
			return;
		}
	}
}

void RenderTexturePool::DeleteUnused(uint64_t frameNumber)
{
	// A texture that is still in use counts as used this frame; a free one is deleted once
	// 120 frames have passed since it was last seen.
	currentFrame = frameNumber;

	for (size_t i = 0; i < entries.size(); )
	{
		Entry& entry = entries[i];

		if (entry.inUse)
		{
			entry.lastUsedFrame = frameNumber;
			i++;
			continue;
		}

		if (frameNumber - entry.lastUsedFrame >= 120)
		{
			delete entry.texture;
			entries.erase(entries.begin() + i);
			continue;
		}

		i++;
	}
}
