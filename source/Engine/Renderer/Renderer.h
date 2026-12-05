#pragma once

#include "../Level.hpp"
#include "../glm.h"

#include "Abstractions/FrameBuffer.h"
#include "Abstractions/RenderTexture.h"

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

	void RenderLevel(Level* level, bgfx::FrameBufferHandle targetFrameBuffer);

	// Takes every camera-visible command, unfiltered - no more StaticMesh dependency (see StaticMeshDrawCommand::DrawShadowVolumeStencil/GetShadowColorMult).
	void DrawDetailShadows(const std::vector<IDrawCommand*>& allVisibleCommands);

	// Was `vector<IDrawMesh*>&` - now the full FrameDrawCommandLists built by Level::FinalizeFrame().
	void RenderCameraForward(FrameDrawCommandLists& commands);

	void RenderDirectionalLightShadows(vector<IDrawMesh*>& ShadowRenderList, Framebuffer& fbo, int numCascades);

	void RenderFullscreenQuad(Shader* shader);

	static void SetSurfaceShaderUniforms(Shader* shader, float brightnessScale = 1);

	int MultiSampleCount = 8;

	bool FXAAEnabled = false;

	bool DynamicShadows = true;

	// Detail (stencil) shadows can't fade, so a budget decides which meshes cast: only those within DetailShadowMaxDistance of the camera,
	// and at most the DetailShadowMaxCount nearest. 0 = no limit. All submeshes of a mesh cast or none; commands with AlwaysCastDetailShadow are never limited.
	float DetailShadowMaxDistance = 0.0f;
	int DetailShadowMaxCount = 0;

	float ResolutionScale = 1.0f;

	Shader* fullscreenShader = nullptr;
	Shader* fullscreenTextureShader = nullptr;

	Shader* copyShader = nullptr;
	Shader* depthCopyShader = nullptr;
	Shader* depthMsaaResolveShader = nullptr;

	uint64_t frameNumber = 0;

private:

	inline ivec2 GetScreenResolution() const;
	inline ivec2 GetNativeScreenResolution() const;

	void InitFullscreenBuffers();

	void InitFrameBuffers();
	void InitResolveFrameBuffers();

	// Owners that cast a detail shadow last frame - they keep casting a little past the limits so one at the edge doesn't flicker.
	std::unordered_set<const void*> detailShadowCasters;

	bgfx::VertexLayout m_fullscreenLayout;
	bgfx::VertexBufferHandle m_fullscreenVB;

	RenderTexture* colorBuffer = nullptr;
	RenderTexture* depthBuffer = nullptr;

	RenderTexture* BlurResultBuffer = nullptr;
	RenderTexture* BlurAccumulatedBuffer = nullptr;

	RenderTexture* colorResolveBuffer = nullptr;
	RenderTexture* depthResolveBuffer = nullptr;

	Framebuffer* forwardFBO = nullptr;
	Framebuffer* forwardResolveFBO = nullptr;

	RenderTexture* customIdResolveBuffer = nullptr;
	Framebuffer* customIdFBO = nullptr;

	RenderTexture* DirectionalShadowMap = nullptr;
	Framebuffer* DirectionalShadowMapFBO = nullptr;

	RenderTexture* DetailDirectionalShadowMap = nullptr;
	Framebuffer* DetailDirectionalShadowMapFBO = nullptr;


	Shader* blurShader = nullptr;
	Shader* blurApplyShader = nullptr;



};
