#pragma once

// CameraEntity: an entity that owns a RenderCamera (RENDERING_PLAN.md 5.3). Not registered as a map entity: game code
// subclasses it and the camera goes to RenderCameraManager in Finalize.
#include "Entity.h"
#include "Renderer/RenderCamera.h"

class CameraEntity : public Entity
{
public:
	RenderCamera Camera;

	void FromData(EntityData data) override;

	void Finalize() override;
};
