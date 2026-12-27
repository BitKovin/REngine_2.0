#include "SoftShadowSystem.h"

#include "../Camera.h"
#include "../Entity.h"
#include "../Level.hpp"
#include "../Physics.h"
#include "../SkeletalMesh.hpp"
#include "../World/WorldOrientationManager.h"

#include <Console/ConsoleRegister.h>
#include <Ecs/Ecs.h>
#include <Logger.hpp>
#include <tracy/tracy/Tracy.hpp>

#include <algorithm>
#include <cmath>

namespace
{
	constexpr float PatchWeight = 0.3f;        // in the middle of a patch whose part touches the ground
	constexpr float RadiusOfHalfWidth = 1.5f;
	constexpr float Narrowest = 0.45f;         // the smaller radius of a patch, as part of the larger one
	constexpr float Growth = 0.35f;            // of the radii, for each metre from the part to the ground
	constexpr float Inset = 0.05f;             // hitboxes reach a little beyond what is seen
	constexpr float StartOver = 0.1f;          // traces start this far from the middle of a part towards the light: feet dip into the floor
	constexpr float LowestLight = 0.3f;        // sine of the height of the light: below it shadows would get endless
	constexpr float DetailBlend = 0.8f;        // part of detailDistance where the single patch starts to fade in
	constexpr float FarFade = 0.7f;            // part of maxDistance where it starts to fade out

	bool shown = true;   // console

	// Holds the emitter in the level.
	class SoftShadowEntity : public Entity
	{
	public:

		static inline SoftShadowEntity* instance = nullptr;

		SoftShadowEmitter* emitter = nullptr;

		SoftShadowEntity()
		{
			ClassName = "soft_shadows";
			SaveGame = false;
			UpdateWhenPaused = false;

			emitter = new SoftShadowEmitter();
			Drawables.push_back(emitter);
		}

		~SoftShadowEntity() override
		{
			if (instance == this) instance = nullptr;
		}
	};

	// What is left of the light on the ground where the direct part is held back, by channel. White where there is no direct light.
	vec3 ShadowColor(const LightVolPointData& light)
	{
		constexpr float Darkest = 0.15f;

		vec3 color = vec3(1.0f);
		for (int channel = 0; channel < 3; ++channel)
		{
			const float ambient = std::max(light.ambientColor[channel], 0.0f);
			const float direct = std::max(light.directColor[channel], 0.0f);
			if (ambient + direct > 0.001f) color[channel] = std::max(ambient / (ambient + direct), Darkest);
		}
		return color * 0.75f;
	}

	// Any two directions across an axis.
	void AxesAcross(const vec3& axis, vec3& a, vec3& b)
	{
		a = glm::normalize(glm::cross(axis, std::abs(axis.z) < 0.9f ? vec3(0.0f, 0.0f, 1.0f) : vec3(1.0f, 0.0f, 0.0f)));
		b = glm::cross(a, axis);
	}

	// Towards the light, never from too low or from below.
	vec3 LightAbove(const vec3& direction, const vec3& up)
	{
		const float length = glm::length(direction);
		if (!(length > 0.001f) || !std::isfinite(length)) return up;

		const vec3 light = direction / length;
		if (glm::dot(light, up) >= LowestLight) return light;

		const vec3 flat = light - up * glm::dot(light, up);
		const float flatLength = glm::length(flat);
		if (flatLength < 0.001f) return up;
		return flat / flatLength * std::sqrt(1.0f - LowestLight * LowestLight) + up * LowestLight;
	}

	// Where an arrow from a point of a plane ends up on it when its tip is moved along the light. `facing` = dot(toLight, normal).
	vec3 LayDown(const vec3& arrow, const vec3& toLight, const vec3& normal, float facing)
	{
		return arrow - toLight * (glm::dot(arrow, normal) / facing);
	}

	// The half axes of the ellipse with this spread in the plane of a and b.
	void EllipseAxes(float aa, float ab, float bb, const vec3& a, const vec3& b, vec3& longer, vec3& shorter)
	{
		const float mean = (aa + bb) * 0.5f;
		const float spread = std::sqrt((aa - bb) * (aa - bb) * 0.25f + ab * ab);
		const float turn = 0.5f * std::atan2(2.0f * ab, aa - bb);
		longer = (a * std::cos(turn) + b * std::sin(turn)) * std::sqrt(std::max(mean + spread, 1e-6f));
		shorter = (b * std::cos(turn) - a * std::sin(turn)) * std::sqrt(std::max(mean - spread, 1e-6f));
	}

	// The patch of one hitbox, across the light.
	struct Patch
	{
		vec3 center = vec3(0.0f);
		float halfDepth = 0.0f;   // of the part, along the light
		vec3 axisA = vec3(0.0f);
		vec3 axisB = vec3(0.0f);
	};

	Patch MakePatch(const HitboxShape& shape, const vec3& toLight, const vec3& a, const vec3& b, float radiusScale)
	{
		Patch patch;
		patch.center = shape.center;

		float aa = 0.0f, ab = 0.0f, bb = 0.0f;
		for (int axis = 0; axis < 3; ++axis)
		{
			const vec3& half = shape.halfAxes[axis];
			const float x = glm::dot(half, a), y = glm::dot(half, b);
			aa += x * x;
			ab += x * y;
			bb += y * y;
			patch.halfDepth += std::abs(glm::dot(half, toLight));
		}
		EllipseAxes(aa, ab, bb, a, b, patch.axisA, patch.axisB);

		const float longer = glm::length(patch.axisA), shorter = glm::length(patch.axisB);
		if (shorter < longer * Narrowest) patch.axisB *= longer * Narrowest / shorter;

		patch.axisA *= RadiusOfHalfWidth * radiusScale;
		patch.axisB *= RadiusOfHalfWidth * radiusScale;
		return patch;
	}

	// How a patch weakens and widens with the distance from its part to the ground.
	float WeightAt(float distance, float reach, float grown)
	{
		return std::clamp(1.0f - distance / reach, 0.0f, 1.0f) / grown;
	}

	// One patch for all of them, as they would lie on flat ground under the lowest part. The darkness of a patch falls off as
	// (1 - r^2)^2, whose variance along a half axis is an eighth of its square: the ellipse with the summed weight, the middle and
	// the variance of the patches follows from that. Weights are exponents of the colour, so they do add up.
	bool MergePatches(const std::vector<Patch>& patches, float reach, const vec3& toLight, const vec3& up, SoftShadowRequest& out)
	{
		float ground = FLT_MAX;
		const float rise = glm::dot(toLight, up);
		for (const Patch& patch : patches)
			ground = std::min(ground, glm::dot(patch.center, up) - (patch.halfDepth - Inset) * rise);

		vec3 a, b;
		AxesAcross(up, a, b);

		const vec3 origin = patches.front().center;
		float mass = 0.0f;
		vec3 middle = vec3(0.0f);
		vec2 flat = vec2(0.0f);
		float aa = 0.0f, ab = 0.0f, bb = 0.0f;

		for (const Patch& patch : patches)
		{
			const float along = (glm::dot(patch.center, up) - ground) / rise;
			const float distance = std::max(0.0f, along - patch.halfDepth + Inset);
			const float grown = 1.0f + distance * Growth;
			const vec3 first = LayDown(patch.axisA, toLight, up, rise) * grown;
			const vec3 second = LayDown(patch.axisB, toLight, up, rise) * grown;

			const float own = WeightAt(distance, reach, grown) * glm::length(glm::cross(first, second));
			if (!(own > 0.0f)) continue;

			const vec3 fallen = patch.center - toLight * along - origin;
			const vec2 at = vec2(glm::dot(fallen, a), glm::dot(fallen, b));
			const vec2 one = vec2(glm::dot(first, a), glm::dot(first, b));
			const vec2 two = vec2(glm::dot(second, a), glm::dot(second, b));

			mass += own;
			middle += patch.center * own;
			flat += at * own;
			aa += own * (at.x * at.x + (one.x * one.x + two.x * two.x) / 8.0f);
			ab += own * (at.x * at.y + (one.x * one.y + two.x * two.y) / 8.0f);
			bb += own * (at.y * at.y + (one.y * one.y + two.y * two.y) / 8.0f);
		}
		if (!(mass > 1e-6f)) return false;

		middle /= mass;
		flat /= mass;
		aa = aa / mass - flat.x * flat.x;
		ab = ab / mass - flat.x * flat.y;
		bb = bb / mass - flat.y * flat.y;

		EllipseAxes(aa * 8.0f, ab * 8.0f, bb * 8.0f, a, b, out.axisA, out.axisB);
		out.traceStart = middle;
		out.free = std::max(0.0f, (glm::dot(middle, up) - ground) / rise);
		out.growth = Growth;
		out.weight = PatchWeight * mass / glm::length(glm::cross(out.axisA, out.axisB));
		return true;
	}

	void CollectMesh(SkeletalMesh& mesh, const vec3& up, std::vector<SoftShadowRequest>& out)
	{
		const SoftShadowSettings& settings = mesh.softShadowSettings;
		if (settings.strength <= 0.0f || settings.reach <= 0.0f || settings.maxDistance <= 0.0f) return;

		// A ragdoll may lie some metres from its mesh's position.
		constexpr float Slack = 10.0f;
		const float farthest = settings.maxDistance + Slack;
		const vec3 toMesh = mesh.Position - Camera::position;
		if (glm::dot(toMesh, toMesh) > farthest * farthest) return;

		static thread_local std::vector<HitboxShape> shapes;
		static thread_local std::vector<Patch> patches;

		mesh.GetHitboxShapes(shapes);
		if (shapes.empty()) return;

		vec3 middle = vec3(0.0f);
		for (const HitboxShape& shape : shapes)
			middle += shape.center;
		middle /= static_cast<float>(shapes.size());

		const float distance = glm::distance(middle, Camera::position);
		if (!(distance < settings.maxDistance)) return;   // also drops a broken pose

		// The light the mesh itself is lit with, and that its stencil shadow is cast by.
		const LightVolPointData light = mesh.GetLightVolData();
		const vec3 color = ShadowColor(light);
		if (std::min({ color.r, color.g, color.b }) > 0.99f) return;   // no direct light to hold back

		const vec3 toLight = LightAbove(light.direction, up);
		vec3 a, b;
		AxesAcross(toLight, a, b);

		patches.clear();
		for (const HitboxShape& shape : shapes)
			patches.push_back(MakePatch(shape, toLight, a, b, settings.radiusScale));

		const float detailEnd = std::min(settings.detailDistance, settings.maxDistance);
		const float merged = detailEnd > 0.0f ? glm::smoothstep(detailEnd * DetailBlend, detailEnd, distance) : 1.0f;
		const float strength = settings.strength * (1.0f - glm::smoothstep(settings.maxDistance * FarFade, settings.maxDistance, distance));

		SoftShadowRequest request;
		request.toLight = toLight;
		request.reach = settings.reach;
		request.color = color;

		if (merged < 1.0f)
		{
			for (const Patch& patch : patches)
			{
				request.traceStart = patch.center + toLight * StartOver;
				request.free = std::max(0.0f, StartOver + patch.halfDepth - Inset);
				request.growth = Growth;
				request.axisA = patch.axisA;
				request.axisB = patch.axisB;
				request.weight = PatchWeight * strength * (1.0f - merged);
				out.push_back(request);
			}
		}

		if (merged > 0.0f && MergePatches(patches, settings.reach, toLight, up, request))
		{
			request.weight *= strength * merged;
			out.push_back(request);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Collecting, once a frame after late update

DECLARE_SYSTEM(SoftShadowCollectSystem, PostLateUpdate)
{
	ZoneScopedN("Soft shadows: collect");

	SoftShadowEntity* holder = SoftShadowEntity::instance;
	const vec3 up = WorldOrientationManager::GetUpVector();

	if (holder) holder->emitter->Requests.clear();
	if (!shown) return;

	static std::vector<SkeletalMesh*> meshes;   // this frame's; keeps its capacity
	meshes.clear();
	ctx.ForEach<EntityOwner>([&](entt::entity, EntityOwner& row)
	{
		Entity* entity = row.Owner;
		if (entity == nullptr || !entity->InLevel.load(std::memory_order_acquire)) return;
		if (entity->Destroyed || !entity->Visible) return;

		for (IDrawMesh* drawable : entity->Drawables)
		{
			SkeletalMesh* mesh = drawable ? drawable->AsSkeletalMesh() : nullptr;
			if (mesh == nullptr || !mesh->softShadowSettings.enabled) continue;
			if (mesh->IsViewmodel || !mesh->isVisible()) continue;

			meshes.push_back(mesh);
		}
	});

	if (holder && !meshes.empty())
	{
		// Every job has a list of its own; they are put together in the order of the meshes.
		constexpr size_t MaxCollectJobs = 16, MinMeshesPerJob = 6;
		static std::vector<SoftShadowRequest> lists[MaxCollectJobs];

		const size_t jobs = std::clamp<size_t>(meshes.size() / MinMeshesPerJob, 1, MaxCollectJobs);
		const auto collect = [&](size_t job)
		{
			lists[job].clear();
			for (size_t i = meshes.size() * job / jobs; i < meshes.size() * (job + 1) / jobs; ++i)
				CollectMesh(*meshes[i], up, lists[job]);
		};

		if (jobs == 1) collect(0);
		else ctx.ParallelFor(jobs, collect);

		for (size_t job = 0; job < jobs; ++job)
			holder->emitter->Requests.insert(holder->emitter->Requests.end(), lists[job].begin(), lists[job].end());
	}

	if (holder) TracyPlot("Soft shadow patches", static_cast<int64_t>(holder->emitter->Requests.size()));

	// The first mesh that wants patches in this level: they show from the next frame on. No entity may be made while systems run.
	if (!meshes.empty() && holder == nullptr)
	{
		ctx.Defer([]
		{
			if (SoftShadowEntity::instance || Level::Current == nullptr) return;
			SoftShadowEntity::instance = new SoftShadowEntity();
			Level::Current->AddEntity(SoftShadowEntity::instance);
		});
	}
}

CONSOLE_FUNC("soft_shadows", "soft_shadows [0|1] - hides or shows the soft shadows of all meshes; without a value logs how many patches there are")
{
	if (!args.empty())
	{
		shown = args[0] != "0";
		return;
	}

	const SoftShadowEmitter* emitter = SoftShadowEntity::instance ? SoftShadowEntity::instance->emitter : nullptr;
	Logger::Log("soft shadows: %s, %d patches wanted, %d drawn", shown ? "on" : "off",
		emitter ? static_cast<int>(emitter->Requests.size()) : 0, emitter ? emitter->DrawnCount() : 0);
}

void SoftShadows::RegisterSystem()
{
	// Also when paused: the picture is made anew every frame.
	REGISTER_SYSTEM_MANUAL(SoftShadowCollectSystem, .ParallelSafe(true).UpdateWhenPaused(true));
}

// ---------------------------------------------------------------------------------------------------------------------
// The emitter

SoftShadowEmitter::SoftShadowEmitter()
{
	PixelShader = "fs_soft_shadow";
	BlendMode = BgfxStateManager::Blend::Multiply;
	isDecal = true;
	IncludeInEntityBounds = false;
}

void SoftShadowEmitter::TakeFrameValues()
{
	cameraPosition = Camera::finalizedPosition;
	cameraCluster = Level::Current->BspData.FindClusterAtPosition(cameraPosition);
	slots.resize(Requests.size());
}

void SoftShadowEmitter::PreFinalizeEarlyJobs(std::vector<std::function<void()>>& outJobs)
{
	TakeFrameValues();
	built = true;

	const size_t count = Requests.size();
	if (count == 0) return;

	const size_t jobs = std::clamp<size_t>(count / MinRequestsPerJob, 1, MaxJobs);
	const size_t perJob = (count + jobs - 1) / jobs;
	for (size_t begin = 0; begin < count; begin += perJob)
	{
		const size_t end = std::min(count, begin + perJob);
		outJobs.push_back([this, begin, end]() { Build(begin, end); });
	}
}

bool SoftShadowEmitter::SeenFrom(const vec3& position) const
{
	CQuake3BSP& bsp = Level::Current->BspData;
	return bsp.IsClusterVisible(cameraCluster, bsp.FindClusterAtPosition(position));
}

void SoftShadowEmitter::Build(size_t begin, size_t end)
{
	ZoneScopedN("Soft shadows: trace");

	for (size_t i = begin; i < end; ++i)
	{
		const SoftShadowRequest& request = Requests[i];
		Slot& slot = slots[i];
		slot.visible = false;

		// What cannot be seen is not traced. The patch is somewhere along the trace.
		const float length = request.free + request.reach;
		const vec3 traceEnd = request.traceStart - request.toLight * length;
		const float widest = std::max(glm::length(request.axisA), glm::length(request.axisB)) * (1.0f + request.reach * request.growth);
		if (!Camera::frustum.IsSphereVisible((request.traceStart + traceEnd) * 0.5f, widest + length * 0.5f)) continue;

		const Physics::HitResult hit = Physics::LineTrace(request.traceStart, traceEnd, BodyType::World);
		if (!hit.hasHit) continue;

		// A surface that the light only grazes would stretch the patch without end.
		const float facing = glm::dot(hit.normal, request.toLight);
		if (!(facing > 0.1f)) continue;

		const float distance = std::max(0.0f, glm::dot(request.traceStart - hit.position, request.toLight) - request.free);
		const float grown = 1.0f + distance * request.growth;
		const float weight = request.weight * WeightAt(distance, request.reach, grown) * glm::smoothstep(0.1f, 0.3f, facing);
		if (!(weight > 0.01f)) continue;

		// Clear of the ground, by more where the depth buffer is coarser.
		const float lift = 0.006f + 0.0008f * glm::distance(cameraPosition, hit.position);
		const vec3 position = hit.position + hit.normal * lift;

		// The shadow may be in sight where the one who casts it is not.
		if (!SeenFrom(request.traceStart) && !SeenFrom(hit.position + hit.normal * 0.1f)) continue;

		InstanceData& data = slot.data;
		data.model[0] = vec4(LayDown(request.axisA, request.toLight, hit.normal, facing) * grown * 2.0f, 0.0f);   // the quad is one wide
		data.model[1] = vec4(LayDown(request.axisB, request.toLight, hit.normal, facing) * grown * 2.0f, 0.0f);
		data.model[2] = vec4(hit.normal, 0.0f);
		data.model[3] = vec4(position, 1.0f);
		data.Color = vec4(request.color, weight);
		data.UvPositionAndScale = vec4(0.0f, 0.0f, 1.0f, 1.0f);
		slot.visible = true;
	}
}

void SoftShadowEmitter::PreFinalize()
{
	if (!built)
	{
		TakeFrameValues();
		Build(0, Requests.size());
	}
	built = false;

	// In any order: they only multiply.
	preFinalizedInstances.clear();
	for (const Slot& slot : slots)
		if (slot.visible) preFinalizedInstances.push_back(slot.data);
	drawn = static_cast<int>(preFinalizedInstances.size());
}
