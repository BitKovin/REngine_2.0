#pragma once

// Cameras other than the main one that want a picture this frame (RENDERING_PLAN.md 5.5). RenderAll comes in phase F.
#include "RenderCamera.h"

#include <vector>

class RenderCameraManager
{
public:
	// Called every frame by whatever owns the camera, after it called camera->UpdateMatrices(). A camera submitted twice is kept once.
	static void Submit(RenderCamera* camera);
	static const std::vector<RenderCamera*>& GetSubmitted() { return submitted; }
	// Draws the submitted cameras that need a picture this frame (RENDERING_PLAN.md 5.5); Renderer::RenderLevel calls it.
	static void RenderAll();
	// End of frame (EngineMain::Render).
	static void Clear();

	// render_camera_stats toggles this; RenderAll then logs once per second.
	static inline bool LogStats = false;
	static inline int MaxCamerasPerFrame = 2;
private:
	static inline std::vector<RenderCamera*> submitted;
};
