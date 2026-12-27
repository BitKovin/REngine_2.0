#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../glm.h"
#include "../Entity.h"
#include "../Physics.h"
#include "../SkeletalMesh.hpp"

// What the preview puts around the character, how it lights it and how it sees it.

namespace AnimStudio
{
	// A box of a test place.
	struct PlaceBox
	{
		glm::vec3 centre = glm::vec3(0.0f);
		glm::vec3 size = glm::vec3(0.0f);
		glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	};

	// The camera as set, not as the last frame drew it, so that a command can use it at once.
	struct PreviewCamera
	{
		glm::vec3 position = glm::vec3(0.0f, 1.2f, 3.0f);
		glm::vec3 target = glm::vec3(0.0f, 0.9f, 0.0f);

		void Apply() const;
		glm::mat4 ViewProjection() const;
		bool Project(const glm::vec3& point, glm::vec2& pixel) const;   // false behind the camera
		glm::vec3 RayDirection(const glm::vec2& pixel) const;
		float PixelSize(const glm::vec3& point) const;                  // metres that one pixel covers at a point
		static glm::vec2 ScreenSize();

		// Looks at the points from a direction, as near as keeps all of them within the given part of the height (and
		// of the width). Yaw and pitch in degrees, as the camera command takes them.
		void Frame(const std::vector<glm::vec3>& points, float yaw, float pitch, float heightPart, float widthPart);
	};

	// What the preview's meshes hang on: it lights them the same everywhere, as there is no level to take light from.
	class PreviewStage : public Entity
	{
	public:
		LightVolPointData GetLightVolData(bool wallCheck) override;
	};

	// Key, fill and rim light around what the camera looks at. They turn with the camera.
	void LightTheStage(const PreviewCamera& camera);

	// A character mesh. It is lit by the preview, and single bones of it can be coloured.
	class PreviewMesh : public SkeletalMesh
	{
	public:
		using SkeletalMesh::SkeletalMesh;
		~PreviewMesh() override;

		LightVolPointData GetLightVolData() override;

		// A colour that multiplies the mesh, for each bone by name. Bones that are not named stay as they are.
		void SetBoneColors(const std::vector<std::pair<std::string, glm::vec3>>& colors);

		// Gives every part of the model that has no texture a plain one. True when none of them had one.
		bool CoverUntextured();

		// Makes this mesh the see-through ghost of another: only its nearest surface is drawn, and nothing of it over the
		// other mesh, wherever the two stand.
		void HauntBehind(PreviewMesh* other);

		void FinalizeFrameData() override;
		void CollectDrawCommands(std::vector<IDrawCommand*>& outCommands) override;
		float GetDistanceToCamera() override;

	private:

		class GhostCommand;
		std::shared_ptr<GhostCommand> ghostCommand;
		PreviewMesh* inFront = nullptr;

		std::vector<bgfx::VertexBufferHandle> tinted;
		size_t tintSignature = 0;

		void DropTint();
	};

	// A plain white, for meshes that are shown in a colour of their own. Null when the game has no such texture.
	Texture* PlainTexture();

	// The test places. The floor's top is at height 0.
	class PreviewPlace
	{
	public:

		static const std::vector<std::string>& Names();

		// Replaces the place. `forward` is the way the character faces. False for an unknown name.
		bool Set(const std::string& name, const glm::vec3& forward);
		void Clear();

		// The height and the slope of what is under a point.
		float SurfaceBelow(const glm::vec3& point, glm::vec3& normal) const;

		std::string name;
		float standHeight = 0.0f;   // where the character's feet are
		std::vector<PlaceBox> boxes;   // the first one is the floor

	private:

		std::vector<Body*> bodies;
	};

	// A dark round patch under a part, which lets the character stand on the floor.
	struct ContactShadow
	{
		glm::vec3 point = glm::vec3(0.0f);
		float radius = 0.0f;
	};

	// The solid look of the place: a backdrop (without which a scene is never cleared between frames), a floor with a
	// grid that fades out, the boxes of the place and the contact shadows. All made here, in the colours it needs.
	class Scenery
	{
	public:

		void Build(Entity& stage, const PreviewPlace& place);
		void Shadows(const PreviewPlace& place, const std::vector<ContactShadow>& shadows);

		// The character stays in the middle and the ground goes by under it: how far it has walked.
		void Walk(const glm::vec3& walked);

	private:

		Entity* owner = nullptr;
		StaticMesh* grid = nullptr;
		std::vector<StaticMesh*> shadowMeshes;
		std::vector<std::unique_ptr<roj::SkinnedModel>> models;
		std::unique_ptr<roj::SkinnedModel> shadowModel;
	};
}
