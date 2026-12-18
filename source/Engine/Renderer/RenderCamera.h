#pragma once

#include "../glm.h"
#include "../FrustrumCull.hpp"
#include "../DrawCommands/FrameDrawCommandLists.h"
#include "Abstractions/RenderTexture.h"
#include "Abstractions/FrameBuffer.h"
#include "PostProcess/PostProcessStack.h"

// A view of the level that the renderer draws: the main camera now, and later cameras that render into textures
// (RENDERING_PLAN.md 5.2). Renderer creates, resizes and draws into the render targets it holds.
class RenderCamera
{
public:
	vec3 Position = vec3(0.0f);
	vec3 Rotation = vec3(0.0f);
	float FOV = 65.0f;            // the defaults mirror the static Camera
	float ViewmodelFOV = 60.0f;
	float NearPlane = 0.02f;
	float FarPlane = 3000.0f;
	ivec2 Resolution = ivec2(512, 512);

	bool DrawViewmodel = false;
	bool DetailShadows = false;
	bool CustomIdPass = false;
	int MultiSampleCount = 0;
	float UpdateRate = 0.0f;      // renders per second, 0 = every frame
	TextureFormat ColorFormat = TextureFormat::RG11B10F;

	FrameDrawCommandLists DrawCommands;

	PostProcessStack PostProcess;   // empty = no post pass

	RenderCamera() = default;
	virtual ~RenderCamera();      // deletes the render targets below: the frame buffers first, then the textures
	RenderCamera(const RenderCamera&) = delete;
	RenderCamera& operator=(const RenderCamera&) = delete;

	virtual void UpdateMatrices();
	void SetMatrices(const mat4& view, const mat4& projection, const mat4& projectionViewmodel, const Frustum& frustum);

	const mat4& GetView() const { return view; }
	const mat4& GetProjection() const { return projection; }
	const mat4& GetProjectionViewmodel() const { return projectionViewmodel; }
	const Frustum& GetFrustum() const { return frustum; }

	// Phase F (RENDERING_PLAN.md 5.2): the seen/render bookkeeping RenderCameraManager uses.
	void MarkSeen();                  // something that shows this camera's picture was drawn this frame
	bool NeedsRender() const;         // seen this frame or the frame before, and UpdateRate allows it
	void Rendered();                  // RenderCameraManager calls it after drawing
	bool HasRendered() const { return lastRenderTime >= 0; }
	int RenderCount = 0;
	double GetLastRenderTime() const { return lastRenderTime; }
	RenderTexture* GetTexture() const { return outputBuffer ? outputBuffer : colorBuffer; }

	// Render targets, created and resized by Renderer (moved here from Renderer with the same names).
	RenderTexture* colorBuffer = nullptr;
	RenderTexture* depthBuffer = nullptr;
	RenderTexture* colorResolveBuffer = nullptr;
	RenderTexture* depthResolveBuffer = nullptr;
	RenderTexture* customIdResolveBuffer = nullptr;
	RenderTexture* outputBuffer = nullptr;   // the post-stack output for virtual cameras (RENDERING_PLAN.md phase F)
	Framebuffer* forwardFBO = nullptr;
	Framebuffer* forwardResolveFBO = nullptr;
	Framebuffer* customIdFBO = nullptr;

protected:
	mat4 view = mat4(1.0f);
	mat4 projection = mat4(1.0f);
	mat4 projectionViewmodel = mat4(1.0f);
	Frustum frustum;

	uint64_t lastSeenFrame = 0;
	bool everSeen = false;       // separate from lastSeenFrame so frame 0 is not a false "seen"
	double lastRenderTime = -1;
};
