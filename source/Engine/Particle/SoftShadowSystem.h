#pragma once

#include "ParticleEmitter.h"

#include <vector>

// The soft shadows of skeletal meshes (SkeletalMesh::softShadowSettings): soft patches on the ground and the walls, cast along the
// light of the light volumes. Their colour is what is left of that light without its direct part.
//
// All patches of the level are the instances of one emitter, so they cost one draw call:
//   1. After late update the SoftShadowCollectSystem goes over every entity, takes the skeletal meshes that want soft shadows and
//      leaves one request for each patch in the emitter. A request is a copy: whatever happens to the mesh later in the frame does
//      not matter.
//   2. The emitter's pre finalize jobs trace each request along the light and build its instance.
//
// Near the camera every hitbox has a patch. Behind detailDistance the whole mesh has a single one, an ellipse with the weight, the
// place and the spread of the patches it stands for, so that going from the one to the other does not show.

struct SoftShadowRequest
{
	vec3 traceStart = vec3(0.0f);
	vec3 toLight = vec3(0.0f, 1.0f, 0.0f);
	float free = 0.0f;         // along the trace, up to here the patch is at its full strength
	float reach = 1.0f;        // from there on, the patch is gone at its end
	float growth = 0.0f;       // of the patch, for each metre of the reach
	vec3 axisA = vec3(0.0f);   // the half axes of the patch before it is laid on what the trace hits
	vec3 axisB = vec3(0.0f);
	vec3 color = vec3(1.0f);   // what a patch of weight 1 multiplies the ground with
	float weight = 0.0f;       // in the middle
};

class SoftShadowEmitter : public ParticleEmitter
{
public:

	SoftShadowEmitter();

	std::vector<SoftShadowRequest> Requests;

	int DrawnCount() const { return drawn; }

	void Update(float deltaTime) override {}

	void PreFinalizeEarlyJobs(std::vector<std::function<void()>>& outJobs) override;
	void PreFinalize() override;

	bool IsShadowVisible() override { return false; }

	// On the ground, so under everything else that is transparent: those are drawn from the farthest to the nearest.
	float GetDistanceToCamera() override { return FLT_MAX; }

private:

	struct Slot
	{
		InstanceData data;
		bool visible = false;
	};

	std::vector<Slot> slots;   // one for each request; a job writes only its own range
	bool built = false;
	int drawn = 0;

	int cameraCluster = 0;
	vec3 cameraPosition = vec3(0.0f);

	static constexpr size_t MaxJobs = 16;
	static constexpr size_t MinRequestsPerJob = 16;

	void TakeFrameValues();
	void Build(size_t begin, size_t end);
	bool SeenFrom(const vec3& position) const;
};

namespace SoftShadows
{
	// Before EcsScheduler::Finalize().
	void RegisterSystem();
}
