#pragma once

#include "../Level.hpp"
#include "../glm.h"

#include "Abstractions/FrameBuffer.h"
#include "Abstractions/RenderTexture.h"
#include "Abstractions/RenderTexturePool.h"

#include "RenderCamera.h"

#include "../ShaderManager.h"
#include "../Shader.hpp"

#include "../DrawCommands/FrameDrawCommandLists.h"

#include <bgfx/bgfx.h>

#include <unordered_set>

class Renderer
{
public:
	Renderer();
	~Renderer();

	static inline Renderer* Instance = nullptr;

	// Android asks for RGB10A2 scene colour instead of RG11B10F, for speed: no HDR, same bandwidth as RGBA8 (RENDERING_PLAN.md 5.10).
#if __ANDROID__
	static inline bool PreferLowPrecision = true;
#else
	static inline bool PreferLowPrecision = false;
#endif

	// Declared before MainCamera: members are destroyed in reverse order, and the camera's post
	// effects may still hold pooled textures when the camera goes away.
	RenderTexturePool TexturePool;

	RenderCamera MainCamera;

	// The camera being drawn; SetSurfaceShaderUniforms reads it. nullptr outside RenderLevel.
	static inline RenderCamera* CurrentCamera = nullptr;

	void RenderLevel(Level* level, bgfx::FrameBufferHandle targetFrameBuffer);

	// Takes every camera-visible command, unfiltered - no more StaticMesh dependency (see StaticMeshDrawCommand::DrawShadowVolumeStencil/GetShadowColorMult).
	void DrawDetailShadows(const std::vector<IDrawCommand*>& allVisibleCommands);

	// Was `vector<IDrawMesh*>&` - now the full FrameDrawCommandLists built by Level::FinalizeFrame(), read from the camera's DrawCommands.
	void RenderView(RenderCamera* camera);

	void RenderDirectionalLightShadows(vector<IDrawMesh*>& ShadowRenderList, Framebuffer& fbo, int numCascades);

	void RenderFullscreenQuad(Shader* shader);

	static void SetSurfaceShaderUniforms(Shader* shader, float brightnessScale = 1);

	int MultiSampleCount = 8;

	bool DynamicShadows = true;

	// Detail (stencil) shadows can't fade, so a budget decides which meshes cast: only those within DetailShadowMaxDistance of the camera,
	// and at most the DetailShadowMaxCount nearest. 0 = no limit. All submeshes of a mesh cast or none; commands with AlwaysCastDetailShadow are never limited.
	float DetailShadowMaxDistance = 0.0f;
	int DetailShadowMaxCount = 0;

	float ResolutionScale = 1.0f;

	Shader* fullscreenTextureShader = nullptr;

	Shader* copyShader = nullptr;
	Shader* depthCopyShader = nullptr;
	Shader* depthMsaaResolveShader = nullptr;

	uint64_t frameNumber = 0;

private:

	inline ivec2 GetScreenResolution() const;
	inline ivec2 GetNativeScreenResolution() const;

	void InitFullscreenBuffers();

	void InitFrameBuffers(RenderCamera& camera);
	void InitResolveFrameBuffers(RenderCamera& camera);

	// The virtual camera's own render targets, created when missing or the resolution changed (RENDERING_PLAN.md phase F).
	void InitVirtualCameraTargets(RenderCamera& camera);
	void RenderVirtualView(RenderCamera* camera);

	// Owners that cast a detail shadow last frame - they keep casting a little past the limits so one at the edge doesn't flicker.
	std::unordered_set<const void*> detailShadowCasters;

	bgfx::VertexLayout m_fullscreenLayout;
	bgfx::VertexBufferHandle m_fullscreenVB;

	RenderTexture* DirectionalShadowMap = nullptr;
	Framebuffer* DirectionalShadowMapFBO = nullptr;

	RenderTexture* DetailDirectionalShadowMap = nullptr;
	Framebuffer* DetailDirectionalShadowMapFBO = nullptr;
};
