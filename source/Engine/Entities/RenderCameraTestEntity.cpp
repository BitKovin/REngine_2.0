#include "RenderCameraTestEntity.h"

#include "CameraScreenMesh.h"
#include "Renderer/RenderCameraManager.h"

#include <Camera.h>
#include <MathHelper.hpp>
#include <Time.hpp>
#include <Logger.hpp>
RenderCameraTestEntity::RenderCameraTestEntity()
{
	Camera.Resolution = ivec2(512, 288);
	Camera.FOV = 70.0f;

	// A camera spawned with the console looks the way the player looks. The console's spawn command calls the
	// non-virtual Entity::Start, not this class's Start, so the constructor sets the rotation too.
	Rotation = ::Camera::rotation;
}

void RenderCameraTestEntity::LoadAssets()
{
	// The way UiTestTerminal adds its surface: the mesh is created here and handed to the entity's draw list.
	Screen = new CameraScreenMesh(this);
	Screen->Camera = &Camera;
	Drawables.push_back(Screen);

	PlaceScreen();
}

void RenderCameraTestEntity::Start()
{
	// The camera spawned with the console looks the way the player looks.
	Rotation = ::Camera::rotation;
	Entity::Start();
}

void RenderCameraTestEntity::Update()
{
	PlaceScreen();
}

void RenderCameraTestEntity::Finalize()
{
	// Update does not run while the game is paused; the screen still has to follow the entity.
	PlaceScreen();

	CameraEntity::Finalize();

	// render_camera_stats also reports where the test camera and its screen are, once per real second.
	if (RenderCameraManager::LogStats && Screen != nullptr && Time::GameTimeNoPause - lastStatsTime >= 1.0)
	{
		lastStatsTime = Time::GameTimeNoPause;
		Logger::Log("render_camera_test at (%.2f, %.2f, %.2f) rot (%.1f, %.1f, %.1f); screen at (%.2f, %.2f, %.2f), seen by the main camera: %d, submeshes %d, camera rendered %d, texture valid %d; main camera at (%.2f, %.2f, %.2f) rot (%.1f, %.1f, %.1f)",
			Position.x, Position.y, Position.z, Rotation.x, Rotation.y, Rotation.z,
			Screen->Position.x, Screen->Position.y, Screen->Position.z, Screen->IsCameraVisible() ? 1 : 0, (int)Screen->GetSubMeshCount(), Camera.HasRendered() ? 1 : 0,
			(Camera.GetTexture() && bgfx::isValid(Camera.GetTexture()->textureHandle())) ? 1 : 0,
			::Camera::position.x, ::Camera::position.y, ::Camera::position.z, ::Camera::rotation.x, ::Camera::rotation.y, ::Camera::rotation.z);
	}
}

void RenderCameraTestEntity::PlaceScreen()
{
	if (Screen == nullptr)
		return;

	// The screen hangs in front of and below the lens and keeps the entity's rotation, like UiTestTerminal's surface: the person
	// who spawned the camera stands behind it and sees the screen's back face (CameraScreenMesh draws both sides).
	const vec3 forward = MathHelper::GetForwardVector(Rotation);
	const vec3 up = MathHelper::GetUpVector(Rotation);

	Screen->Position = Position + forward * 0.6f - up * 0.25f;
	Screen->Rotation = Rotation;
	Screen->Scale = vec3(0.8f, 0.45f, 1.0f);
}
