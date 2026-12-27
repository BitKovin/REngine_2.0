#pragma once

#include "EObject.hpp"

#include "IDrawMesh.h"

#include <atomic>
#include <vector>

class LevelObject : public EObject
{
public:

	bool Static = false;

	bool Destroyed = false;

	//set once the object has been queued for removal from its Level; makes RemoveEntity idempotent
	//(CloseLevel calls Dispose() -> Destroy() -> RemoveEntity() and then RemoveEntity() again)
	bool QueuedForRemoval = false;

	//true while the object is in its Level's list. Preload jobs build throwaway entities on worker threads and those have an ECS row too:
	//a system that goes over every EntityOwner must skip rows whose owner isn't in the level, or it reads an object that is still being built
	std::atomic<bool> InLevel{ false };

	bool UpdateWhenPaused = false;
	bool LateUpdateWhenPaused = false;

	bool UpdateEnabled = true;

	bool wantsAsyncUpdate = true;

	bool Visible = true;

	LevelObject(){}
	virtual ~LevelObject() = default;

	virtual void Update() {}
	virtual void LateUpdate() {}
	virtual void UpdatePhysics() {}

	//never call base class implementation of this
	virtual void AsyncUpdate() { wantsAsyncUpdate = false; }

	virtual void Start() {}

	//called after level and save is loaded. If you want to spawn something on start and keep ownership - use this one
	virtual void PostLoadStart() {}

	virtual void UpdateDebugUI() {}

	virtual void FinalLevelRemove() {}

	virtual void Finalize()
	{

	}

	virtual void OnLevelRemoved() {}

	virtual std::string GetId()
	{
		return "";
	}

	virtual void LoadAssetsIfNeeded(){}

	// By reference: the level walks every object's meshes twice a frame (PreFinalize, FinalizeFrame).
	virtual const vector<IDrawMesh*>& GetDrawMeshes()
	{
		static const vector<IDrawMesh*> none;
		return none;
	}


private:

};