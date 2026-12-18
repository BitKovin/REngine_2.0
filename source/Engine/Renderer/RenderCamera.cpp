// RenderCamera.cpp - a view of the level the renderer draws (RENDERING_PLAN.md 5.2).
#include "RenderCamera.h"

#include "Renderer.h"

#include "../MathHelper.hpp"
#include "../Time.hpp"

RenderCamera::~RenderCamera()
{
	// Frame buffers first, then the textures they attach.
	delete forwardFBO;		forwardFBO = nullptr;
	delete forwardResolveFBO;	forwardResolveFBO = nullptr;
	delete customIdFBO;		customIdFBO = nullptr;

	delete colorBuffer;		colorBuffer = nullptr;
	delete depthBuffer;		depthBuffer = nullptr;
	delete colorResolveBuffer;	colorResolveBuffer = nullptr;
	delete depthResolveBuffer;	depthResolveBuffer = nullptr;
	delete customIdResolveBuffer;	customIdResolveBuffer = nullptr;
	delete outputBuffer;		outputBuffer = nullptr;
}

void RenderCamera::SetMatrices(const mat4& view, const mat4& projection, const mat4& projectionViewmodel, const Frustum& frustum)
{
	this->view = view;
	this->projection = projection;
	this->projectionViewmodel = projectionViewmodel;
	this->frustum = frustum;
}

void RenderCamera::UpdateMatrices()
{
	float aspect = Resolution.y > 0 ? float(Resolution.x) / float(Resolution.y) : 1.0f;
	view = lookAt(Position, Position + MathHelper::GetForwardVector(Rotation), MathHelper::GetUpVector(Rotation));
	projection = perspective(radians(FOV), aspect, NearPlane, FarPlane);
	projectionViewmodel = perspective(radians(ViewmodelFOV), aspect, 0.01f, 1.0f);
	frustum = Frustum(projection * view, Position);
}

void RenderCamera::MarkSeen()
{
	everSeen = true;
	lastSeenFrame = Renderer::Instance->frameNumber;
}

bool RenderCamera::NeedsRender() const
{
	// Seen this frame or the frame before; everSeen keeps frame 0 from counting as seen.
	if (everSeen == false || lastSeenFrame + 1 < Renderer::Instance->frameNumber)
		return false;

	// UpdateRate limits renders per second; a camera that never rendered passes on time alone.
	if (UpdateRate > 0.0f && lastRenderTime >= 0.0f &&
		Time::GameTimeNoPause - lastRenderTime < 1.0 / UpdateRate)
		return false;

	return true;
}

void RenderCamera::Rendered()
{
	lastRenderTime = Time::GameTimeNoPause;
	RenderCount++;
}
