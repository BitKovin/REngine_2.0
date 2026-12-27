#include "PreviewScene.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "../AssetRegistry.h"
#include "../Camera.h"
#include "../EngineMain.h"
#include "../FileSystem/FileSystem.h"
#include "../LightSystem/LightManager.h"
#include "../MathHelper.hpp"
#include "../StaticMesh.h"
#include "../VertexData.h"

namespace AnimStudio
{
	namespace
	{
		const glm::vec3 Up(0.0f, 1.0f, 0.0f);

		constexpr float BackdropShade = 0.165f;
		constexpr float FloorShade = 0.245f;

		glm::vec3 keyDirection = glm::normalize(glm::vec3(0.35f, 0.8f, 0.5f));
		std::vector<LightManager::PointLightInfo> stageLights;

		glm::vec3 Around(float yaw, float pitch)
		{
			return glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
		}

		// -------------------------------------------------------------------------------------------------------------
		// Geometry that carries its own colours

		struct Geometry
		{
			std::vector<VertexData> vertices;
			std::vector<uint32_t> indices;

			uint32_t Add(const glm::vec3& position, const glm::vec4& color)
			{
				VertexData vertex;
				vertex.Position = position;
				vertex.Normal = Up;
				vertex.Tangent = glm::vec3(1.0f, 0.0f, 0.0f);
				vertex.BiTangent = glm::vec3(0.0f, 0.0f, 1.0f);
				vertex.Color = color;
				vertices.push_back(vertex);
				return static_cast<uint32_t>(vertices.size() - 1);
			}

			void Triangle(uint32_t a, uint32_t b, uint32_t c)
			{
				indices.insert(indices.end(), { a, b, c });
			}

			void Quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
			{
				Triangle(a, b, c);
				Triangle(a, c, d);
			}
		};

		std::unique_ptr<roj::SkinnedModel> MakeModel(const Geometry& geometry)
		{
			std::unique_ptr<roj::SkinnedModel> model = std::make_unique<roj::SkinnedModel>();
			model->meshes.emplace_back();

			roj::SkinnedMesh& mesh = model->meshes.back();
			mesh.name = "preview";
			mesh.layout = VertexData::Declaration();
			mesh.vertices = geometry.vertices;
			mesh.indices = geometry.indices;
			mesh.vbh = bgfx::createVertexBuffer(bgfx::copy(mesh.vertices.data(), static_cast<uint32_t>(mesh.vertices.size() * sizeof(VertexData))), mesh.layout);
			mesh.ibh = bgfx::createIndexBuffer(bgfx::copy(mesh.indices.data(), static_cast<uint32_t>(mesh.indices.size() * sizeof(uint32_t))), BGFX_BUFFER_INDEX32);

			model->boundingBox = BoundingBox(glm::vec3(-100.0f), glm::vec3(100.0f));
			model->loadState.generation.store(1);   // the mesh that gets it then makes its draw commands
			return model;
		}

		StaticMesh* Place(Entity& stage, roj::SkinnedModel* model)
		{
			StaticMesh* mesh = new StaticMesh(&stage);
			mesh->model = model;
			mesh->ColorTexture = PlainTexture();
			mesh->SetPixelShader("fs_unlit");
			mesh->CastShadows = false;
			mesh->TwoSided = true;
			stage.Drawables.push_back(mesh);
			return mesh;
		}

		glm::vec4 Grey(float shade, float alpha = 1.0f)
		{
			return glm::vec4(shade, shade, shade, alpha);
		}

		// The floor gets darker with distance until it is the backdrop.
		float Faded(float shade, const glm::vec3& point)
		{
			const float t = glm::smoothstep(1.8f, 6.0f, glm::length(glm::vec2(point.x, point.z)));
			return glm::mix(shade, BackdropShade, t);
		}

		void AddFloor(Geometry& geometry)
		{
			constexpr int Rings = 24, Slices = 96;
			constexpr float Radius = 6.5f;
			const uint32_t first = static_cast<uint32_t>(geometry.vertices.size());

			for (int ring = 0; ring <= Rings; ++ring)
				for (int slice = 0; slice <= Slices; ++slice)
				{
					const float angle = glm::two_pi<float>() * slice / Slices;
					const glm::vec3 point = glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * (Radius * ring / Rings);
					geometry.Add(point, Grey(Faded(FloorShade, point)));
				}

			const int row = Slices + 1;
			for (int ring = 0; ring < Rings; ++ring)
				for (int slice = 0; slice < Slices; ++slice)
				{
					const uint32_t at = first + static_cast<uint32_t>(ring * row + slice);
					geometry.Quad(at, at + 1, at + row + 1, at + row);
				}

		}

		// Every half metre, with the whole metres a little stronger.
		void AddGrid(Geometry& geometry)
		{
			constexpr int Lines = 12, Pieces = 48;
			for (int line = -Lines; line <= Lines; ++line)
				for (int turn = 0; turn < 2; ++turn)
				{
					const bool metre = line % 2 == 0;
					const float offset = line * 0.5f;
					const float half = metre ? 0.005f : 0.003f;
					const float shade = metre ? 0.34f : 0.295f;

					const auto at = [&](float along, float across)
					{
						const glm::vec3 point = turn == 0 ? glm::vec3(along, 0.002f, offset + across) : glm::vec3(offset + across, 0.002f, along);
						return geometry.Add(point, Grey(Faded(shade, point)));
					};

					for (int piece = 0; piece < Pieces; ++piece)
					{
						const float from = -6.0f + 12.0f * piece / Pieces, to = -6.0f + 12.0f * (piece + 1) / Pieces;
						const uint32_t a = at(from, -half), b = at(to, -half), c = at(to, half), d = at(from, half);
						geometry.Quad(a, b, c, d);
					}
				}
		}

		// Every face in its own grey, as if lit from above and from one side, a little darker towards the ground.
		void AddBox(Geometry& geometry, const PlaceBox& box)
		{
			for (int axis = 0; axis < 3; ++axis)
				for (float sign : { -1.0f, 1.0f })
				{
					glm::vec3 normal(0.0f), u(0.0f), v(0.0f);
					normal[axis] = sign;
					u[(axis + 1) % 3] = 1.0f;
					v[(axis + 2) % 3] = 1.0f;

					const glm::vec3 world = box.rotation * normal;
					const float shade = world.y > 0.5f ? 0.56f : 0.385f + 0.085f * world.x + 0.045f * world.z;

					uint32_t corners[4];
					const glm::vec2 signs[4] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
					for (int i = 0; i < 4; ++i)
					{
						const glm::vec3 local = (normal + u * signs[i].x + v * signs[i].y) * box.size * 0.5f;
						const glm::vec3 point = box.centre + box.rotation * local;
						corners[i] = geometry.Add(point, Grey(shade * (point.y < 0.02f ? 0.8f : 1.0f)));
					}
					geometry.Quad(corners[0], corners[1], corners[2], corners[3]);
				}
		}

		void AddBackdrop(Geometry& geometry)
		{
			PlaceBox box;
			box.size = glm::vec3(60.0f);

			Geometry cube;
			AddBox(cube, box);
			for (VertexData& vertex : cube.vertices)
				vertex.Color = Grey(BackdropShade);

			const uint32_t first = static_cast<uint32_t>(geometry.vertices.size());
			geometry.vertices.insert(geometry.vertices.end(), cube.vertices.begin(), cube.vertices.end());
			for (uint32_t index : cube.indices)
				geometry.indices.push_back(first + index);
		}

		std::unique_ptr<roj::SkinnedModel> MakeShadowModel()
		{
			Geometry geometry;
			constexpr int Slices = 48, Rings = 14;

			// Dark in the middle and gone at the rim, without an edge anywhere.
			for (int ring = 0; ring <= Rings; ++ring)
				for (int slice = 0; slice < Slices; ++slice)
				{
					const float radius = static_cast<float>(ring) / Rings;
					const float angle = glm::two_pi<float>() * slice / Slices;
					const float falloff = (1.0f - radius * radius) * (1.0f - radius * radius);
					geometry.Add(glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * radius, glm::vec4(0.0f, 0.0f, 0.0f, 0.24f * falloff));
				}

			for (uint32_t ring = 0; ring < Rings; ++ring)
				for (uint32_t slice = 0; slice < Slices; ++slice)
				{
					const uint32_t next = (slice + 1) % Slices;
					geometry.Quad(ring * Slices + slice, (ring + 1) * Slices + slice, (ring + 1) * Slices + next, ring * Slices + next);
				}

			return MakeModel(geometry);
		}
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Camera

	void PreviewCamera::Apply() const
	{
		Camera::position = position;
		Camera::rotation = MathHelper::FindLookAtRotation(position, target);
	}

	glm::vec2 PreviewCamera::ScreenSize()
	{
		const glm::vec2 size = glm::vec2(EngineMain::MainInstance->ScreenSize);
		return size.x > 0.0f && size.y > 0.0f ? size : glm::vec2(1280.0f, 720.0f);
	}

	glm::mat4 PreviewCamera::ViewProjection() const
	{
		const glm::vec3 rotation = MathHelper::FindLookAtRotation(position, target);
		const glm::vec2 screen = ScreenSize();
		const glm::mat4 view = glm::lookAt(position, position + MathHelper::GetForwardVector(rotation), MathHelper::GetUpVector(rotation));

		return glm::perspective(glm::radians(Camera::FOV), screen.x / screen.y, 0.02f, Camera::FarPlane) * view;
	}

	bool PreviewCamera::Project(const glm::vec3& point, glm::vec2& pixel) const
	{
		const glm::vec4 clip = ViewProjection() * glm::vec4(point, 1.0f);
		if (clip.w <= 0.001f) return false;

		const glm::vec2 screen = ScreenSize();
		pixel = glm::vec2((clip.x / clip.w + 1.0f) * 0.5f * screen.x, (1.0f - clip.y / clip.w) * 0.5f * screen.y);
		return true;
	}

	glm::vec3 PreviewCamera::RayDirection(const glm::vec2& pixel) const
	{
		const glm::vec2 screen = ScreenSize();
		const glm::vec4 far = glm::inverse(ViewProjection()) * glm::vec4(pixel.x / screen.x * 2.0f - 1.0f, 1.0f - pixel.y / screen.y * 2.0f, 1.0f, 1.0f);

		return glm::normalize(glm::vec3(far) / far.w - position);
	}

	float PreviewCamera::PixelSize(const glm::vec3& point) const
	{
		const float depth = std::max(0.05f, glm::dot(point - position, glm::normalize(target - position)));
		return 2.0f * depth * std::tan(glm::radians(Camera::FOV) * 0.5f) / ScreenSize().y;
	}

	void PreviewCamera::Frame(const std::vector<glm::vec3>& points, float yaw, float pitch, float heightPart, float widthPart)
	{
		if (points.empty()) return;

		glm::vec3 low = points.front(), high = points.front();
		for (const glm::vec3& point : points)
		{
			low = glm::min(low, point);
			high = glm::max(high, point);
		}

		const glm::vec3 arm = Around(glm::radians(yaw), glm::radians(pitch));
		const glm::vec2 screen = ScreenSize();
		target = (low + high) * 0.5f;

		for (int round = 0; round < 3; ++round)
		{
			float near = 0.15f, far = 60.0f;
			for (int i = 0; i < 30; ++i)
			{
				const float distance = (near + far) * 0.5f;
				position = target + arm * distance;

				glm::vec2 least(std::numeric_limits<float>::max()), most(-std::numeric_limits<float>::max());
				bool seen = true;
				for (const glm::vec3& point : points)
				{
					glm::vec2 pixel;
					seen = seen && Project(point, pixel);
					least = glm::min(least, pixel);
					most = glm::max(most, pixel);
				}

				if (seen && most.y - least.y <= screen.y * heightPart && most.x - least.x <= screen.x * widthPart)
					far = distance;
				else
					near = distance;
			}
			position = target + arm * far;

			// Puts what is seen into the middle of the picture.
			glm::vec2 least(std::numeric_limits<float>::max()), most(-std::numeric_limits<float>::max());
			for (const glm::vec3& point : points)
			{
				glm::vec2 pixel;
				if (Project(point, pixel) == false) continue;
				least = glm::min(least, pixel);
				most = glm::max(most, pixel);
			}
			const glm::vec2 off = (least + most) * 0.5f - screen * 0.5f;
			const glm::vec3 right = glm::normalize(glm::cross(-arm, Up));
			const glm::vec3 above = glm::cross(right, -arm);
			const glm::vec3 shift = (right * off.x - above * off.y) * PixelSize(target);
			target += shift;
			position += shift;
		}
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Light and meshes

	LightVolPointData PreviewStage::GetLightVolData(bool wallCheck)
	{
		return { glm::vec3(1.38f), glm::vec3(0.14f), keyDirection };   // direct, ambient
	}

	void LightTheStage(const PreviewCamera& camera)
	{
		const glm::vec3 arm = camera.position - camera.target;
		const float yaw = std::atan2(arm.x, arm.z);

		keyDirection = Around(yaw - glm::radians(58.0f), glm::radians(42.0f));

		const auto light = [&](float turn, float pitch, float strength)
		{
			LightManager::PointLightInfo info;
			const glm::vec3 position = camera.target + Around(yaw + glm::radians(turn), glm::radians(pitch)) * 4.0f;
			info.position = position;
			info.color = glm::vec3(strength);
			info.radius = 20.0f;
			info.direction = glm::normalize(camera.target - position);
			info.innerConeAngleDegrees = 170.0f;
			info.outerConeAngleDegrees = 179.0f;
			return info;
		};

		stageLights = { light(70.0f, 5.0f, 0.2f), light(155.0f, 35.0f, 0.8f) };   // fill, rim
		LightManager::SetPointLightOverride(&stageLights);
	}

	// Draws a whole ghost at once, as its steps have to follow each other.
	class PreviewMesh::GhostCommand : public IDrawCommand
	{
	public:

		std::vector<IDrawCommand*> ghost;
		std::vector<IDrawCommand*> body;

		SurfaceType GetSurfaceType() const override { return SurfaceType::Transparent; }

		void DrawForward(const mat4& view, const mat4& projection) override
		{
			constexpr uint32_t Common = BGFX_STENCIL_FUNC_REF(1) | BGFX_STENCIL_FUNC_RMASK(0xFF) | BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP;
			constexpr uint32_t MarkBody = Common | BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_OP_PASS_Z_REPLACE;
			constexpr uint32_t BesideBody = Common | BGFX_STENCIL_TEST_NOTEQUAL | BGFX_STENCIL_OP_PASS_Z_KEEP;

			const auto state = BgfxStateManager::GetState();
			BgfxStateManager::SetWriteRGB(false);
			BgfxStateManager::SetWriteAlpha(false);

			// Where the body is to be seen.
			BgfxStateManager::SetWriteDepth(false);
			for (IDrawCommand* command : body)
			{
				bgfx::setStencil(MarkBody);
				command->DrawDepth(view, projection);
			}

			// The nearest surface of the ghost everywhere else, and then its colour.
			BgfxStateManager::SetWriteDepth(true);
			for (IDrawCommand* command : ghost)
			{
				bgfx::setStencil(BesideBody);
				command->DrawDepth(view, projection);
			}

			BgfxStateManager::SetState(state);
			for (IDrawCommand* command : ghost)
			{
				bgfx::setStencil(BesideBody);
				command->DrawForward(view, projection);
			}
			bgfx::setStencil(BGFX_STENCIL_NONE);
		}
	};

	void PreviewMesh::HauntBehind(PreviewMesh* other)
	{
		inFront = other;
		ghostCommand = other ? std::make_shared<GhostCommand>() : nullptr;
	}

	void PreviewMesh::CollectDrawCommands(std::vector<IDrawCommand*>& outCommands)
	{
		if (ghostCommand == nullptr)
		{
			SkeletalMesh::CollectDrawCommands(outCommands);
			return;
		}

		ghostCommand->ghost.clear();
		ghostCommand->body.clear();
		SkeletalMesh::CollectDrawCommands(ghostCommand->ghost);
		inFront->CollectDrawCommands(ghostCommand->body);
		if (ghostCommand->ghost.empty()) return;

		ghostCommand->WorldBounds = ghostCommand->ghost.front()->WorldBounds;
		outCommands.push_back(ghostCommand.get());
	}

	float PreviewMesh::GetDistanceToCamera()
	{
		// Last of all see-through things, since it writes its depth and would cut holes into those behind it.
		return ghostCommand ? 0.0f : SkeletalMesh::GetDistanceToCamera();
	}

	PreviewMesh::~PreviewMesh()
	{
		DropTint();
	}

	LightVolPointData PreviewMesh::GetLightVolData()
	{
		// A ragdoll would take its light from the level around its bodies, which the preview does not have.
		return OwnerEntity->GetLightVolData(false);
	}

	void PreviewMesh::DropTint()
	{
		for (bgfx::VertexBufferHandle buffer : tinted)
			if (bgfx::isValid(buffer))
				bgfx::destroy(buffer);
		tinted.clear();
		tintSignature = 0;
	}

	void PreviewMesh::SetBoneColors(const std::vector<std::pair<std::string, glm::vec3>>& colors)
	{
		if (model == nullptr) return;

		std::vector<glm::vec3> bySkin;
		size_t signature = 0;
		for (const auto& [bone, color] : colors)
		{
			const auto found = model->boneInfoMap.find(hashed_string(bone));
			if (found == model->boneInfoMap.end() || found->second.id < 0) continue;
			if (color == glm::vec3(1.0f)) continue;

			if (static_cast<size_t>(found->second.id) >= bySkin.size())
				bySkin.resize(found->second.id + 1, glm::vec3(1.0f));
			bySkin[found->second.id] = color;

			signature = signature * 1000003u + static_cast<size_t>(found->second.id) * 65536u
				+ static_cast<size_t>(color.g * 31.0f) * 32u + static_cast<size_t>(color.b * 31.0f) + 1u;
		}

		if (signature == tintSignature) return;
		DropTint();
		tintSignature = signature;
		if (signature == 0) return;

		for (const roj::SkinnedMesh& mesh : model->meshes)
		{
			std::vector<VertexData> vertices = mesh.vertices;
			for (VertexData& vertex : vertices)
			{
				glm::vec3 sum(0.0f);
				float weights = 0.0f;
				for (int i = 0; i < 4; ++i)
				{
					const float weight = vertex.BlendWeights[i];
					const int index = static_cast<int>(vertex.BlendIndices[i]);
					if (weight <= 0.0f) continue;
					sum += (index >= 0 && index < static_cast<int>(bySkin.size()) ? bySkin[index] : glm::vec3(1.0f)) * weight;
					weights += weight;
				}
				if (weights > 0.0f)
					vertex.Color *= glm::vec4(sum / weights, 1.0f);
			}

			if (vertices.empty())
				tinted.push_back(BGFX_INVALID_HANDLE);
			else
				tinted.push_back(bgfx::createVertexBuffer(bgfx::copy(vertices.data(), static_cast<uint32_t>(vertices.size() * sizeof(VertexData))), mesh.layout));
		}
	}

	bool PreviewMesh::CoverUntextured()
	{
		if (model == nullptr) return false;

		bool none = true;
		for (roj::SkinnedMesh& mesh : model->meshes)
		{
			if (mesh.cachedBaseColor != nullptr && mesh.cachedBaseColor->valid && mesh.cachedBaseColor != PlainTexture())
				none = false;
			else
				mesh.cachedBaseColor = PlainTexture();
		}
		return none;
	}

	void PreviewMesh::FinalizeFrameData()
	{
		SkeletalMesh::FinalizeFrameData();
		if (model == nullptr) return;

		for (size_t i = 0; i < tinted.size(); ++i)
			if (bgfx::isValid(tinted[i]))
				GetDrawCommandAt(i).VertexBuffer = tinted[i];
	}

	Texture* PlainTexture()
	{
		const std::string white = "GameData/textures/generic/white.png";
		return FileSystemEngine::ReadFileBinary(white).empty() ? nullptr : AssetRegistry::GetTextureFromFile(white);
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Places

	const std::vector<std::string>& PreviewPlace::Names()
	{
		static const std::vector<std::string> names = { "flat", "stairs", "slope", "wall", "table", "ledge" };
		return names;
	}

	void PreviewPlace::Clear()
	{
		for (Body* body : bodies)
			Physics::DestroyBody(body);

		bodies.clear();
		boxes.clear();
		standHeight = 0.0f;
		name.clear();
	}

	bool PreviewPlace::Set(const std::string& place, const glm::vec3& forward)
	{
		bool known = false;
		for (const std::string& candidate : Names())
			known = known || candidate == place;
		if (known == false) return false;

		Clear();
		name = place;

		const glm::vec3 side = glm::normalize(glm::cross(Up, forward));

		// Sizes are given as (across, up, along) and the character faces along one of the level axes.
		const auto box = [&](float along, float height, float width, float tall, float deep)
		{
			PlaceBox result;
			result.centre = forward * along + Up * height;
			result.size = glm::abs(side) * width + Up * tall + glm::abs(forward) * deep;
			boxes.push_back(result);
		};

		box(0.0f, -0.5f, 20.0f, 1.0f, 20.0f);   // the floor

		if (place == "stairs")
		{
			// Going up behind the character, who stands on the third step.
			for (int step = 1; step <= 6; ++step)
				box((3 - step) * 0.3f, step * 0.09f, 1.5f, step * 0.18f, 0.3f);
			standHeight = 3 * 0.18f;
		}
		else if (place == "slope")
		{
			standHeight = 1.0f;

			PlaceBox slab;
			slab.size = glm::abs(side) * 2.0f + Up * 0.3f + glm::abs(forward) * 3.5f;
			slab.rotation = glm::angleAxis(glm::radians(20.0f), side);
			slab.centre = Up * standHeight - slab.rotation * Up * 0.15f;
			boxes.push_back(slab);
		}
		else if (place == "wall")
		{
			box(-0.6f, 1.25f, 3.0f, 2.5f, 0.2f);
		}
		else if (place == "table")
		{
			box(0.8f, 0.76f, 1.4f, 0.08f, 0.7f);
			box(0.8f, 0.36f, 0.2f, 0.72f, 0.2f);
		}
		else if (place == "ledge")
		{
			standHeight = 1.0f;
			box(-0.9f, 0.5f, 3.0f, 1.0f, 2.3f);   // its edge is 25 cm ahead of the character
		}

		for (const PlaceBox& part : boxes)
		{
			Body* body = Physics::CreateBoxBody(nullptr, part.centre, part.size, 10.0f, true);
			Physics::SetBodyPositionAndRotationNoActivation(body, part.centre, part.rotation);
			bodies.push_back(body);
		}

		return true;
	}

	float PreviewPlace::SurfaceBelow(const glm::vec3& point, glm::vec3& normal) const
	{
		float height = 0.0f;
		normal = Up;

		for (size_t i = 1; i < boxes.size(); ++i)
		{
			const PlaceBox& box = boxes[i];
			const glm::quat back = glm::inverse(box.rotation);
			const glm::vec3 top = box.rotation * Up;
			if (top.y < 0.5f) continue;

			// Where the line down from the point meets the plane of the box's top.
			const glm::vec3 centre = box.centre + top * box.size.y * 0.5f;
			const float y = centre.y - (top.x * (point.x - centre.x) + top.z * (point.z - centre.z)) / top.y;
			const glm::vec3 local = back * (glm::vec3(point.x, y, point.z) - box.centre);

			if (std::abs(local.x) <= box.size.x * 0.5f + 0.001f && std::abs(local.z) <= box.size.z * 0.5f + 0.001f
				&& y > height && y <= point.y + 0.15f)
			{
				height = y;
				normal = top;
			}
		}

		return height;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Scenery

	void Scenery::Build(Entity& stage, const PreviewPlace& place)
	{
		owner = &stage;
		for (IDrawMesh* mesh : stage.Drawables)
			delete mesh;
		stage.Drawables.clear();
		shadowMeshes.clear();

		for (std::unique_ptr<roj::SkinnedModel>& model : models)
			for (roj::SkinnedMesh& mesh : model->meshes)
				mesh.DestroyBuffers();
		models.clear();

		Geometry solid;
		AddBackdrop(solid);
		AddFloor(solid);
		for (size_t i = 1; i < place.boxes.size(); ++i)
			AddBox(solid, place.boxes[i]);

		models.push_back(MakeModel(solid));
		Place(stage, models.back().get());

		Geometry lines;
		AddGrid(lines);
		models.push_back(MakeModel(lines));
		grid = Place(stage, models.back().get());
	}

	void Scenery::Walk(const glm::vec3& walked)
	{
		if (grid == nullptr) return;

		const auto within = [](float value) { return std::round(value) - value; };
		grid->Position = glm::vec3(within(walked.x), 0.0f, within(walked.z));
	}

	void Scenery::Shadows(const PreviewPlace& place, const std::vector<ContactShadow>& shadows)
	{
		if (owner == nullptr) return;
		if (shadowModel == nullptr) shadowModel = MakeShadowModel();

		while (shadowMeshes.size() < shadows.size())
		{
			StaticMesh* mesh = Place(*owner, shadowModel.get());
			mesh->DepthWrite = false;
			mesh->DepthPrePath = false;
			shadowMeshes.push_back(mesh);
		}

		for (size_t i = 0; i < shadowMeshes.size(); ++i)
		{
			StaticMesh* mesh = shadowMeshes[i];
			if (i >= shadows.size())
			{
				mesh->Visible = false;
				continue;
			}

			const ContactShadow& shadow = shadows[i];
			glm::vec3 normal;
			const float height = place.SurfaceBelow(shadow.point, normal);
			const float above = std::max(0.0f, shadow.point.y - height);
			const float strength = std::clamp(1.0f - above / 1.2f, 0.0f, 1.0f);

			mesh->Visible = strength > 0.02f;
			mesh->Position = glm::vec3(shadow.point.x, height, shadow.point.z) + normal * 0.006f;
			mesh->Rotation = MathHelper::ToYawPitchRoll(glm::rotation(Up, normal));
			mesh->Scale = glm::vec3(shadow.radius * (1.0f + above * 0.6f));
			mesh->Color = glm::vec4(1.0f, 1.0f, 1.0f, std::min(0.99f, strength));
		}
	}
}
