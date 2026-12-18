#include "CameraScreenMesh.h"

#include "Renderer/RenderCamera.h"

#include <AssetRegistry.h>

// The rectangle of the camera texture that fs_unlit_rect maps the plane's [0,1] texcoords into. Off OpenGL a render target's
// first row is the top of the picture, so the plane reads it upside down - the same flip UiBilboard.cpp applies to its atlas.
static vec4 CameraTextureRect()
{
	return bgfx::getCaps()->originBottomLeft ? vec4(0.0f, 0.0f, 1.0f, 1.0f) : vec4(0.0f, 1.0f, 1.0f, 0.0f);
}

CameraScreenMesh::CameraScreenMesh(Entity* owner) : StaticMesh(owner)
{
	LoadFromFile("GameData/models/engine/widgetPlane.glb", AssetLoadTier::Visual);
	IncludeInEntityBounds = false;
	PixelShader = "fs_unlit_rect";

	// The quad's front face looks along the mesh's forward, away from someone behind the camera; UiTestTerminal draws the same
	// plane two-sided for the same reason.
	TwoSided = true;

	// Until the camera has rendered once the screen shows plain white.
	ColorTexture = AssetRegistry::GetTextureFromFile("GameData/textures/generic/white.png", AssetLoadTier::Visual);
	MeshCustomShaderParams["u_atlasRect"] = vec4(0.0f, 0.0f, 1.0f, 1.0f);
}

void CameraScreenMesh::PreDraw()
{
	StaticMesh::PreDraw();

	if (Camera == nullptr)
		return;

	// PreDraw only runs for meshes that are drawn, so this is where the camera learns it is on screen (RENDERING_PLAN.md 5.5).
	Camera->MarkSeen();

	if (Camera->HasRendered() == false || !bgfx::isValid(Camera->GetTexture()->textureHandle()))
		return;

	ColorTexture = nullptr;
	ColorTextureId = Camera->GetTexture()->textureHandle().idx;
	MeshCustomShaderParams["u_atlasRect"] = CameraTextureRect();

	// The command was built before the texture changed; patch it the way UiWorldSurface::PreDraw does.
	StaticMeshDrawCommand& cmd = GetDrawCommandAt(0);
	cmd.Material.ColorTexture = nullptr;
	cmd.Material.ColorTextureId = ColorTextureId;
	cmd.CustomShaderParams["u_atlasRect"] = MeshCustomShaderParams["u_atlasRect"];
}
