#include "CameraEntity.h"

#include "Renderer/RenderCameraManager.h"

void CameraEntity::FromData(EntityData data)
{
	Entity::FromData(data);

	// The RenderCamera defaults stay when a property is missing.
	Camera.FOV = data.GetPropertyFloat("fov", Camera.FOV);
	Camera.NearPlane = data.GetPropertyFloat("near", Camera.NearPlane);
	Camera.FarPlane = data.GetPropertyFloat("far", Camera.FarPlane);
	Camera.UpdateRate = data.GetPropertyFloat("fps", Camera.UpdateRate);
	Camera.DrawViewmodel = data.GetPropertyBool("viewmodel", Camera.DrawViewmodel);
	Camera.DetailShadows = data.GetPropertyBool("detailshadows", Camera.DetailShadows);

	const float width = data.GetPropertyFloat("width", float(Camera.Resolution.x));
	const float height = data.GetPropertyFloat("height", float(Camera.Resolution.y));
	Camera.Resolution = ivec2(int(width), int(height));
}

void CameraEntity::Finalize()
{
	Entity::Finalize();

	if (Visible == false) return;

	Camera.Position = Position;
	Camera.Rotation = Rotation;
	Camera.UpdateMatrices();
	RenderCameraManager::Submit(&Camera);
}
