#pragma once

// RenderCameraTestEntity: the phase F test entity (RENDERING_PLAN.md 5.4): a CameraEntity with a screen plane in front of
// it that shows the camera's picture. Spawn it with the console: spawn render_camera_test.
#include "CameraEntity.h"

class CameraScreenMesh;

class RenderCameraTestEntity : public CameraEntity
{
public:
	CameraScreenMesh* Screen = nullptr;

	RenderCameraTestEntity();

	void LoadAssets() override;
	void Start() override;
	void Update() override;
	void Finalize() override;

private:
	// Puts the screen in front of and below the lens, facing back toward someone behind the camera.
	void PlaceScreen();

	double lastStatsTime = -1.0;
};
