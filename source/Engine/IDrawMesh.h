#pragma once

#include "EObject.hpp"

#include <vector>
#include <functional>

#include "glm.h"

#include "FrustrumCull.hpp"
#include "BoundingBox.hpp"
#include "Camera.h"
#include "Renderer/RenderCamera.h"

#include "MeshUtils.hpp"

#include "DrawCommands/IDrawCommand.h"

using namespace std;

class SkeletalMesh;

class IDrawMesh : public EObject
{

public:

	bool IsViewmodel = false;

	bool ReceiveDetailShadows = false;

	// No longer read by Renderer - see SurfaceType.h. Left in place, doing nothing, so existing reads/writes of mesh->Transparent still compile.
	bool Transparent = false;

	bool OnlyShadows = false;

	bool StaticNavigation = false;

	double LastRenderedTime = 0;
	bool WasRended = true;

	bool IncludeInEntityBounds = true;

	virtual ~IDrawMesh() = default;

	// This mesh as a SkeletalMesh, null when it is something else. A dynamic_cast for code that asks every mesh every frame.
	virtual SkeletalMesh* AsSkeletalMesh() { return nullptr; }

	virtual float GetDistanceToCamera()
	{
		return 1;
	}

	virtual vector<MeshUtils::PositionVerticesIndices> GetNavObstacleMeshes() { return vector<MeshUtils::PositionVerticesIndices>(); }

	// Replaces DrawForward/DrawDepth/DrawCustomId/DrawShadow. Called once per visible mesh per frame to gather this mesh's persistent IDrawCommand(s) - never allocate a new command here.
	virtual void CollectDrawCommands(vector<IDrawCommand*>& outCommands) {}

	virtual void FinalizeFrameData(){}

	// Called serially on the game thread by Level::PreFinalize, before the main PreFinalize batch. A mesh with a big
	// amount of small independent work (e.g. one job per slice of particles) appends its jobs to outJobs; Level runs
	// every mesh's jobs together in one parallel pass and waits for all of them before any PreFinalize() starts, so
	// PreFinalize() can consume the results. Default: no jobs. Jobs must not touch anything another job writes.
	// PreFinalize() may also run without this having been called (direct calls) - it must then do the work itself.
	virtual void PreFinalizeEarlyJobs(vector<std::function<void()>>& outJobs) {}

	//called in parallel from game thread right at the end of a frame. Used to finalize non GPU data
	virtual void PreFinalize(){}

	virtual void PreDraw(){}

	virtual bool IsCameraVisible() { return IsInFrustrum(Camera::frustum); }
	// visibility for cameras other than the main one (RENDERING_PLAN.md 5.6)
	virtual bool IsVisibleFrom(const RenderCamera& camera) { return IsInFrustrum(camera.GetFrustum()); }
	// true for a screen that shows this camera's picture; that camera leaves it out (RENDERING_PLAN.md 5.5)
	virtual bool ShowsCamera(const RenderCamera* camera) const { return false; }
	virtual bool IsShadowVisible() { return true; }
	virtual bool IsDetailShadow() { return false; }

	virtual bool IsInFrustrum(Frustum frustrum) { return true; };

	//called when object wasn't rendered in previous frame
	virtual void StartedRendering(){}

	virtual void RemoveFromLevel(){}

	virtual void PreloadAssets(){}

	virtual BoundingBox GetBoundingBox() { return BoundingBox(); }
	virtual BoundingBox GetFinalizedBoundingBox() { return BoundingBox(); }

};
