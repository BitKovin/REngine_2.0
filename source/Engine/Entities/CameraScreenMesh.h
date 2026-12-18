#pragma once

// CameraScreenMesh: a StaticMesh plane that shows a RenderCamera's picture (RENDERING_PLAN.md 5.4). The owner sets Camera;
// every PreDraw the mesh patches its draw command to the camera's texture, the way UiWorldSurface does.
#include "../StaticMesh.h"

class CameraScreenMesh : public StaticMesh
{
public:
	explicit CameraScreenMesh(Entity* owner);

	// The camera whose picture this screen shows; nullptr keeps the mesh's own texture.
	RenderCamera* Camera = nullptr;

	// The screen shows this camera's picture, so that camera leaves it out of its draw lists (RENDERING_PLAN.md 5.5).
	bool ShowsCamera(const RenderCamera* camera) const override { return Camera != nullptr && camera == Camera; }

	void PreDraw() override;
};
