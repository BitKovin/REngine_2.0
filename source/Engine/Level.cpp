#include "Level.hpp"

#include <Ecs/EcsWorld.h>

#include "MapData.h"
#include "MapParser.h"

#include "Entity.h"

#include "Physics.h"

#include "EngineMain.h"
#include "UI/UiSystem.h"

#include "LightSystem/LightManager.h"
#include "Renderer/RenderCameraManager.h"
#include <unordered_map>

#include "SaveSystem/LevelSaveSystem.h"

#include "LoadingScreen/LoadingScreenSystem.h"

#include "SoundSystem/SoundManager.hpp"

#include "AiPerception/AiPerceptionSystem.h"


#include "LevelTraversalSystem.h"
#include "SaveSystem/GameSaveSystem.h"

#include "SpatialSound/SpatialSoundManager.h"

#include <World/WorldOrientationManager.h>
#include <Logger.hpp>

#include <tracy/tracy/Tracy.hpp>

// A zone per entity, named after it only while a profiler is attached: building the name allocates (it did so every
// frame for every entity even in builds without Tracy, where only ZoneName compiles out).
#ifdef TRACY_ENABLE
#define LEVEL_ENTITY_ZONE(prefix, object) \
	ZoneScoped; \
	if (TracyIsConnected) \
	{ \
		const std::string zoneName = std::string(prefix) + (object)->GetId(); \
		ZoneName(zoneName.c_str(), zoneName.size()); \
	}
#else
#define LEVEL_ENTITY_ZONE(prefix, object)
#endif

#include <Network/NetworkManager.h>
#include <Network/NetworkedEntity.h>
#include <IDrawMesh.h>

#include <FogManager.h>
#include "Entities/Editor/LogicGraph.h"
#include "LevelObjectFactory.h"

Level* Level::Current = nullptr;

string Level::pendingLoadLevelPath = "";

bool Level::HasPendingLevelLoad()
{
	return pendingLoadLevelPath.empty() == false;
}

void Level::CloseLevel()
{

	EngineMain::MainInstance->MainThreadPool->Stop();
	delete(EngineMain::MainInstance->MainThreadPool);
	EngineMain::MainInstance->MainThreadPool = nullptr;

	//jobs that never ran will never clear their in-flight preload marker
	Entity::ClearPreloadInFlight();

	Current->AddPendingLevelObjects();
	for (LevelObject* obj : Current->LevelObjects)
	{
		obj->Dispose();
		Current->RemoveEntity(obj);
	}
	

	NetworkManager::Tick(0.5f);


	Current->AddPendingLevelObjects();
	for (LevelObject* obj : Current->LevelObjects)
	{
		obj->Dispose();
		Current->RemoveEntity(obj);
	}

	Current->RemovePendingEntities();
	Current->MemoryCleanPendingEntities();

	Physics::DestroyAllBodies();

	Current->RemovePendingEntities();
	Current->MemoryCleanPendingEntities();

	// Every Entity has already cleaned up its own ECS row back when
	// Destroy() ran (via the Dispose() loop above), so this is a defensive
	// full wipe - it only actually matters for non-Entity registry rows
	// that never had a LevelObject wrapping them (there shouldn't be any if
	// entities are always spawned through Entity::Spawn(), but this keeps a
	// level-unload from ever leaking one).
	EcsWorld::Reset();

	NavigationSystem::DestroyAllObstacles();

	AiPerceptionSystem::RemoveAll();

	//cleaning all history of contacts because we delete all objects outside of game loop. Done to avoid crash
	MyContactListener::beforeSimulation();
	MyContactListener::afterSimulation();
	MyContactListener::beforeSimulation();
	MyContactListener::afterSimulation();

	Input::ReleaseAllActions();

	if (GameSaveSystem::LoadingGame == false && LevelTraversalSystem::Traveling == false)
	{
		LevelTraversalSystem::Reset();
	}

	WorldOrientationManager::Reset();

}

inline bool endsWith(const std::string& str, const std::string& suffix) {
	if (suffix.size() > str.size()) return false;
	return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}

///UNSAFE. Loads level as soon as gets called
Level* Level::OpenLevel(string filePath)
{

	EngineMain::MainInstance->Paused = false;

	FogManager::Reset();

	ChangingLevel = true;

	CurrentLevelChangeId++;

	bool isNewLevel = true;

	UiSystem::ResetViewport();

	LoadingScreenSystem::Update(0);

	if (Current)
	{

		if (Current->filePath == filePath)
			isNewLevel = false;

		CloseLevel();

		Current->Dispose();
		delete(Current);
	}

	//AssetRegistry::ClearMemory();

	if (isNewLevel)
	{
		AssetRegistry::BeginLevelLoad();
		DebugDraw::ClearCommands();
		SoundManager::CleanAllData();
	}

	Time::Update();
	Time::DeltaTime = 0.0;
	Time::DeltaTimeF = 0;
	Time::GameTime = 0;
	Time::GameTimeNoPause = 0;

	Level* newLevel = new Level();

	newLevel->filePath = filePath;
	std::filesystem::path p(newLevel->filePath);
	newLevel->mapName = p.stem().string();

	Current = newLevel;

	NetworkManager::BeginLevelLoad(Current);

	EngineMain::MainInstance->MainThreadPool = new ThreadPool("Tread Pool");

	EngineMain::MainInstance->MainThreadPool->Start(ThreadPool::GetNumThreadsForThreadPool());

	if (endsWith(filePath, ".bsp"))
	{
		Current->BspData.LoadBSP(filePath.c_str());

		LoadingScreenSystem::Update(0.1f);

		Current->BspData.BuildVBO();
		Current->BspData.GenerateTexture();
		Current->BspData.GenerateLightmap();

		std::string portalFile = FileSystemEngine::ReadFile(StringHelper::Replace(filePath, ".bsp", ".prt"));
		if(portalFile.empty() == false) Current->BspData.LoadPortalsFromPRT(portalFile);

		LoadingScreenSystem::Update(0.15f);

		Current->BspData.LoadToLevel();

		LoadingScreenSystem::Update(0.2f);

		Current->BspData.PreloadFaces();

		LoadingScreenSystem::Update(0.3f);

		Current->BspData.BuildMergedModels();

		LoadingScreenSystem::Update(0.4f);

		Current->BspData.BuildStaticOpaqueObstacles();
	}
	else
	{
		MapData mapData = MapParser::ParseMap(filePath);

		mapData.LoadToLevel();
	}

	// the level graph (like Unreal's Level Blueprint): the node editor keeps one graph per level in scripts/levels/<map>.rgraph.json and writes
	// the script it compiles to beside it; it runs without a placed logic_graph entity
	// (a level that also places a logic_graph on that same script would run it twice, so the placed one wins)
	Current->AddPendingLevelObjects();
	{
		const std::string levelGraph = "GameData/scripts/levels/" + Current->mapName + ".g.rscript";
		const std::string gameDataPrefix = "GameData/";
		bool placed = false;
		for (LevelObject* obj : Current->LevelObjects)
		{
			auto* other = dynamic_cast<LogicGraph*>(obj);
			if (!other) continue;
			std::string path = other->scriptPath;
			if (path.rfind(gameDataPrefix, 0) == 0) path = path.substr(gameDataPrefix.size());
			if (path == levelGraph.substr(gameDataPrefix.size())) { placed = true; break; }
		}
		if (!placed && !FileSystemEngine::ReadFile(levelGraph).empty())
		{
			if (auto* lg = dynamic_cast<LogicGraph*>(LevelObjectFactory::instance().create("logic_graph")))
			{
				lg->scriptPath = levelGraph;
				lg->Id = "__level_graph";
				Current->AddEntity(lg);
			}
		}
	}

	LoadingScreenSystem::Update(0.5f);

	SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/Master.bank");
	SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/Master.strings.bank");

	Current->AddPendingLevelObjects();
	Current->RemovePendingEntities();
	Current->MemoryCleanPendingEntities();

	LoadingScreenSystem::Update(0.6f);

	Current->AddPendingLevelObjects();

	float assetPreloadProgress = 0;

	for (auto obj : Current->LevelObjects)
	{

		assetPreloadProgress += 1.0 / Current->LevelObjects.size();

		LoadingScreenSystem::Update(0.6 + assetPreloadProgress * 0.3);

		obj->LoadAssetsIfNeeded();
	}

	for (LevelObject* obj : Current->LevelObjects)
	{
		obj->Start();
	}

	auto gamestart = LevelObjectFactory::instance().create("gamestart");

	if (gamestart)
	{
		Current->LevelObjects.insert(Current->LevelObjects.begin(), gamestart);
		gamestart->InLevel.store(true, std::memory_order_release);
	}
	

	Current->AddPendingLevelObjects();
	Current->RemovePendingEntities();
	Current->MemoryCleanPendingEntities();

	LoadingScreenSystem::Update(0.9f);

	if (isNewLevel) 
	{
		Logger::Info("generating nav mesh");

		NavigationSystem::GenerateNavData();
		NavGrid::Build();

		Logger::Info("generated nav mesh");
	}

	SpatialSoundManager::BuildWorld();

	LoadingScreenSystem::Update(0.9f);

	Time::Update();
	Time::DeltaTime = 0.0;
	Time::DeltaTimeF = 0;
	Time::GameTime = 0;
	Time::GameTimeNoPause = 0;

	if (LevelSaveSystem::pendingSave.name == Current->filePath)
	{
		LevelSaveSystem::LoadLevelFromData(LevelSaveSystem::pendingSave);

		LevelSaveSystem::pendingSave = LevelSaveData();

	}


	LevelTraversalSystem::FinishTransition();

	Current->LoadAssets();

	Current->AddPendingLevelObjects();
	Current->RemovePendingEntities();
	Current->MemoryCleanPendingEntities();


	Time::Update();
	Time::Update();

	UiSystem::WarmFrame();   // the first frame of every UI that lives now, done inside the load window (P9)

	LoadingScreenSystem::Update(1);

	Physics::ResetSimulation();

	ChangingLevel = false;

	NetworkManager::OnLevelLoaded();

	//time for client to get server packets
	if (NetworkManager::IsServer() == false)
	{
		NetworkManager::Tick(0.5);
		this_thread::sleep_for(300ms);
		NetworkManager::Tick(0.5);
		this_thread::sleep_for(300ms);
		NetworkManager::Tick(0.5);
	}

	for (auto o : Level::Current->LevelObjects)
	{
		o->PostLoadStart();
	}

	if (pendingLoadLevelPath != Current->filePath)//if we connected to server that has another level
	{
		return OpenLevel(pendingLoadLevelPath);
	}

	Physics::OptimizeWorld();

	return newLevel;
}

void Level::RestoreIdCounters(const std::unordered_map<std::string, int>& saved)
{

	std::lock_guard<std::recursive_mutex> lock(pendingEntityArrayLock);

	//Used as a floor, never lowered: entities spawned while the level was loading may already have advanced a counter, and
	//an id of an entity that no longer exists must not be handed out again (a stale reference would point at a new one).
	for (const auto& [className, next] : saved)
	{
		int& counter = nextId[className];

		if (counter < next)
		{
			counter = next;
		}
	}

}

void Level::AddLoadedEntityType(const std::string& className)
{

	std::lock_guard<std::recursive_mutex> lock(loadedEntitiesLock);

	loadedEntityTypes.emplace(className);

}

bool Level::IsEntityTypeLoaded(const std::string& className)
{

	std::lock_guard<std::recursive_mutex> lock(loadedEntitiesLock);

	return loadedEntityTypes.find(className) != loadedEntityTypes.end();

}

void Level::AddEntity(LevelObject* obj, bool imOwner)
{

	std::lock_guard<std::recursive_mutex> lock(pendingEntityArrayLock);

	Entity* entity = dynamic_cast<Entity*>(obj);

	if (entity)
	{
		string classname = entity->ClassName;

		std::unique_lock<std::shared_mutex> lock(entityNameMapMutex);

		//An Id that was assigned before AddEntity (the save loader restores the saved one) is kept, so an entity
		//keeps its identity across save/load. Everything else gets the next free "$class_N".
		string entId = entity->Id;

		if (entId.empty() == false && entityIdMap.find(entId) != entityIdMap.end())
		{
			Logger::Log("entity id collision, assigning a new id: " + entId);
			assert(false && "entity id collision, assigning a new id");
			entId.clear();
		}

		if (entId.empty())
		{
			int& counter = nextId[classname]; //creates 0 when missing

			entId = "$" + classname + "_" + to_string(counter);

			counter++;
		}

		entity->Id = entId;

		entityIdMap[entId] = entity;
		entityNameMap[entity->Name] = entity;

	}

	pendingAddLevelObjects.push_back(obj);

	if (!NetworkManager::IsActive()) return;

	auto* ne = dynamic_cast<NetworkedEntity*>(entity);
	if (!ne) return; 

	if (NetworkManager::IsLoadingLevel()) {
		// Load phase: silent registration, identical on all peers
		uint32_t netId = NetworkManager::MakeLoadPhaseId(entity->Id);
		assert(NetworkManager::Find(netId) == nullptr &&
			"Load-phase networkId collision — rename one of these entities");
		ne->networkId = netId;
		ne->networkOwner = 0;
		ne->isOwned = NetworkManager::IsServer();
		NetworkManager::Register(ne);
		// OnNetworkSpawn() fires later in NetworkManager::OnLevelReady()

	}
	else if (ne->networkId == 0) {
		// Runtime: fresh local spawn
		uint8_t owner = imOwner ? NetworkManager::GetLocalPeerId() : 0;
		ne->networkOwner = owner;
		ne->isOwned = true;
		ne->networkId = NetworkManager::AllocateRuntimeId(owner);
		NetworkManager::Register(ne);
		NetworkManager::BroadcastSpawn(ne);
		ne->OnNetworkSpawn();

	}
	else {
		// Runtime: received from network — networkId/networkOwner already set
		ne->isOwned = (ne->networkOwner == NetworkManager::GetLocalPeerId());
		NetworkManager::Register(ne);
		ne->OnNetworkSpawn();
	}
	
}


void Level::RemoveEntitySilent(LevelObject* obj)
{
	std::lock_guard<std::recursive_mutex> lock(pendingEntityArrayLock);

	//queue each object for removal exactly once - a second push is a double delete waiting to happen
	if (obj != nullptr)
	{
		if (obj->QueuedForRemoval) return;
		obj->QueuedForRemoval = true;
	}

	Entity* entity = (Entity*)obj;

	if (entity)
	{
		if (entity->SaveGame)
		{
			if (entity->Unique && entity->Name != "")
			{
				deletedNames.push_back(entity->Name);
			}
			else
			{
				deletedIDs.push_back(entity->Id);
			}
		}
		std::unique_lock<std::shared_mutex> lock(entityNameMapMutex);

		entityIdMap.erase(entity->Id);
		entityNameMap.erase(entity->Name);
		entity->DestroyPhysics();
	}

	PendingRemoveLevelObjects.push_back(obj);
}

void Level::RemoveEntity(LevelObject* obj)
{
	std::lock_guard<std::recursive_mutex> lock(pendingEntityArrayLock);

	//already queued: skip everything, including the network despawn broadcast/unregister below
	if (obj != nullptr && obj->QueuedForRemoval) return;

	RemoveEntitySilent(obj);


	if (NetworkManager::IsActive()) {
		if (auto* ne = dynamic_cast<NetworkedEntity*>(obj)) {
			ne->OnNetworkDespawn();
			if (ne->isOwned || NetworkManager::IsServer()) {
				NetworkManager::BroadcastDespawn(ne->networkId);
			}
			NetworkManager::Unregister(ne->networkId);
		}
	}

}

void Level::AddPendingMemoryRemoveObject(LevelObject* obj)
{

	std::lock_guard<std::recursive_mutex> lockP(pendingEntityArrayLock);
	PendingMemoryCleanObjects.push_back(obj);

}

void Level::AsyncUpdate(bool paused)
{
	AddPendingLevelObjects();
	RemovePendingEntities();

	asyncUpdateObjects.clear();
	{
		std::lock_guard<std::recursive_mutex> lock(entityArrayLock);
		for (auto var : LevelObjects)
		{
			if ((var->UpdateWhenPaused || !paused) && var->UpdateEnabled && var->wantsAsyncUpdate)
				asyncUpdateObjects.push_back(var);
		}
	}

	if (!asyncUpdateObjects.empty())
	{
		asyncUpdateThreadPool->ParallelFor(asyncUpdateObjects.size(), [this](size_t i)
			{
				LEVEL_ENTITY_ZONE("Async Update Entity", asyncUpdateObjects[i]);
				asyncUpdateObjects[i]->AsyncUpdate();
			});
	}

	AddPendingLevelObjects();
	RemovePendingEntities();
}

void Level::PreFinalize() {
	AddPendingLevelObjects();
	RemovePendingEntities();

	// Flatten object -> draw-mesh into one indexable list so ParallelFor
	// splits it into equal contiguous chunks, regardless of how unevenly
	// meshes are distributed across objects.
	preFinalizeWork.clear();
	{
		std::lock_guard<std::recursive_mutex> lock(entityArrayLock);
		for (auto var : LevelObjects)
			for (auto d : var->GetDrawMeshes())
				preFinalizeWork.push_back({ var, d });
	}

	// Early stage: meshes with lots of small independent work (particles) hand out their jobs here. All of them
	// run in one parallel pass and are complete before the main batch below, whose PreFinalize() consumes them.
	{
		std::vector<std::function<void()>> earlyJobs; // local: jobs capture mesh pointers, must not outlive this stage
		{
			ZoneScopedN("PreFinalize early jobs collect");
			for (const DrawMeshWork& work : preFinalizeWork)
				work.mesh->PreFinalizeEarlyJobs(earlyJobs);
		}

		if (!earlyJobs.empty())
		{
			asyncUpdateThreadPool->ParallelFor(earlyJobs.size(), [&earlyJobs](size_t i)
				{
					ZoneScopedN("PreFinalize early job");
					earlyJobs[i]();
				});
		}
	}

	// Total jobs = 1 (Navigation) + the number of mesh work items
	size_t totalJobs = preFinalizeWork.size() + 1;

	asyncUpdateThreadPool->ParallelFor(totalJobs, [this](size_t i)
		{
			if (i == 0)
			{
				ZoneScopedN("Navigation");
				NavigationSystem::Update();
			}
			else
			{
				// Offset by 1 to access the correct mesh in the vector
				const DrawMeshWork& work = preFinalizeWork[i - 1];
				LEVEL_ENTITY_ZONE("draw object pre finalize", work.object);
				work.mesh->PreFinalize();
			}
		});

	AddPendingLevelObjects();
	RemovePendingEntities();
}

void Level::RemovePendingEntities()
{

	std::lock_guard<std::recursive_mutex> lock(entityArrayLock);
	std::lock_guard<std::recursive_mutex> lockP(pendingEntityArrayLock);

	for (auto& entity : PendingRemoveLevelObjects)
	{

		if (entity == nullptr) continue;

		entity->InLevel.store(false, std::memory_order_release);

		auto it = std::find(LevelObjects.begin(), LevelObjects.end(), entity);
		if (it != LevelObjects.end())
		{
			LevelObjects.erase(it);
		}

		PendingMemoryCleanObjects.push_back(entity);

		entity = nullptr;

	}

	PendingRemoveLevelObjects.clear();

}

void Level::MemoryCleanPendingEntities()
{

	std::lock_guard<std::recursive_mutex> lock(entityArrayLock);
	std::lock_guard<std::recursive_mutex> lockP(pendingEntityArrayLock);

	DeletedLevelObjectAdresses = std::unordered_set<void*>();
	DeletedLevelObjectAdresses.reserve(PendingMemoryCleanObjects.size());

	//A destructor / FinalLevelRemove may queue more objects (children, owned entities). Never iterate the
	//member vector while deleting: a push_back would invalidate the loop. Take a batch, delete it, and
	//repeat until nothing new was queued.
	while (!PendingMemoryCleanObjects.empty())
	{
		vector<LevelObject*> batch;
		batch.swap(PendingMemoryCleanObjects);

		for (auto& entity : batch)
		{

			if (entity == nullptr) continue;

			if (!DeletedLevelObjectAdresses.insert(entity).second)
			{
				//Logger::Log("entity was deleted twice. possible crash avoided");
				continue;
			}

			entity->FinalLevelRemove();
			delete(entity);

		}
	}

	PendingMemoryCleanObjects = vector<LevelObject*>();

}

void Level::LoadAssetsIfNeeded()
{

	std::lock_guard<std::recursive_mutex> lock(entityArrayLock);

	for (auto var : LevelObjects)
	{
		var->LoadAssetsIfNeeded();
	}

}

void Level::Update(bool paused)
{
	AddPendingLevelObjects();
	RemovePendingEntities();

	std::lock_guard<std::recursive_mutex> lock(entityArrayLock);
	for (auto var : LevelObjects)
	{
		if (var->UpdateWhenPaused || paused == false && var->Destroyed == false)
		{
			if (var->UpdateEnabled)
			{
				LEVEL_ENTITY_ZONE("Update Entity", var);
				var->Update();
			}
		}
	}

	AddPendingLevelObjects();
	RemovePendingEntities();
}

void Level::LateUpdate(bool paused)
{
	AddPendingLevelObjects();
	RemovePendingEntities();

	std::lock_guard<std::recursive_mutex> lock(entityArrayLock);
	for (auto var : LevelObjects)
	{
		if (var->LateUpdateWhenPaused || paused == false && var->Destroyed == false)
		{
			if (var->UpdateEnabled)
			{
				LEVEL_ENTITY_ZONE("LateUpdate Entity", var);
				var->LateUpdate();
			}
		}
	}
	AddPendingLevelObjects();
	RemovePendingEntities();
}

vector<Entity*> Level::FindAllEntitiesWithName(const hashed_string& name)
{

	vector<Entity*> result;

	entityArrayLock.lock();
	pendingEntityArrayLock.lock();

	auto curLevelObjects = LevelObjects;
	auto pendingLevelObjects = pendingAddLevelObjects;

	entityArrayLock.unlock();
	pendingEntityArrayLock.unlock();

	for (auto var : curLevelObjects)
	{
		Entity* entity = (Entity*)var;

		if (entity && entity->Name == name.str() && entity->Destroyed == false)
		{
			result.push_back(entity);
		}

	}

	for (auto var : pendingLevelObjects)
	{
		Entity* entity = (Entity*)var;

		if (entity && entity->Name == name.str() && entity->Destroyed == false)
		{
			result.push_back(entity);
		}

	}

	return result;
}

Entity* Level::FindEntityWithName(const hashed_string& name)
{

	std::shared_lock<std::shared_mutex> lock(entityNameMapMutex); 

	auto res = entityNameMap.find(name);

	if (res != entityNameMap.end())
	{
		return res->second;
	}
	
	return nullptr;

}

Entity* Level::FindEntityWithId(const hashed_string& id)
{

	std::shared_lock<std::shared_mutex> lock(entityNameMapMutex);  // shared/read lock

	auto res = entityIdMap.find(id);

	if (res != entityIdMap.end())
	{
		return res->second;
	}	

	return nullptr;

}

void Level::FinalizeFrame()
{
	ZoneScopedN("Level::FinalizeFrame");
	AddPendingLevelObjects();

	VissibleRenderList.clear();
	VisibleDrawCommands.Clear();

	shadowCasters.clear();
	detailShadowCasters.clear();

	{
		ZoneScopedN("Finalize Objects");

		bool renderAll = EngineMain::MainInstance->LoadingFrames > 1;

		std::lock_guard<std::recursive_mutex> lock(entityArrayLock);

		for (auto var : LevelObjects)
		{

			var->Finalize();

			for (IDrawMesh* mesh : var->GetDrawMeshes())
			{		

				if ((mesh->IsCameraVisible() && var->Visible) || renderAll)
				{			

					VissibleRenderList.push_back(mesh); // Transparent no longer matters here - nothing outside rendering reads it

					if (mesh->WasRended == false)
					{
						mesh->WasRended = true;

						mesh->StartedRendering();
					}

					mesh->LastRenderedTime = Time::GameTime;
					mesh->WasRended = true;

					mesh->FinalizeFrameData();

					meshCommands.clear();
					mesh->CollectDrawCommands(meshCommands);

					const float distance = mesh->GetDistanceToCamera();

					for (IDrawCommand* cmd : meshCommands)
					{
						cmd->SortDistance = distance;
						cmd->Owner = mesh;
						cmd->SortKey = cmd->GetSortKey();

						VisibleDrawCommands.All.push_back(cmd);

						(cmd->GetSurfaceType() == SurfaceType::Transparent
							? VisibleDrawCommands.Transparent
							: VisibleDrawCommands.Depth).push_back(cmd);
					}

				}
				else
				{
					mesh->WasRended = false;
				}

				if (mesh->IsShadowVisible() || renderAll)
				{

					if (mesh->IsDetailShadow())
					{
						detailShadowCasters.push_back(mesh);
					}
					else
					{
						shadowCasters.push_back(mesh);
					}

					
				}
				

			}

		}
	}

	// Cameras other than the main one (RENDERING_PLAN.md 5.6). Nothing runs when none was submitted this frame.
	if (!RenderCameraManager::GetSubmitted().empty())
		CollectCameraDrawCommands();

	{
		ZoneScopedN("Sort Draw Commands");
		// Opaque/Masked: batch by shader identity, then front-to-back within a batch.
		std::sort(VisibleDrawCommands.Depth.begin(), VisibleDrawCommands.Depth.end(),
			[](IDrawCommand* a, IDrawCommand* b) {
				if (a->SortKey != b->SortKey) return a->SortKey < b->SortKey;
				return a->SortDistance < b->SortDistance;
			});

		// Transparent: strictly back-to-front, no batching.
		std::sort(VisibleDrawCommands.Transparent.begin(), VisibleDrawCommands.Transparent.end(),
			[](IDrawCommand* a, IDrawCommand* b) { return a->SortDistance > b->SortDistance; });
	}

	ShadowRenderList.swap(shadowCasters);
	DetailShadowRenderList.swap(detailShadowCasters);

	{
		ZoneScopedN("LightManager::Update");
		LightManager::Update();
	}

}

// Fills the draw lists of the cameras submitted this frame (RENDERING_PLAN.md 5.6). Only called when at least one camera was submitted.
void Level::CollectCameraDrawCommands()
{
	ZoneScopedN("Camera Draw Commands");

	std::lock_guard<std::recursive_mutex> lock(entityArrayLock);

	// Commands of one mesh are pushed one after another, so each Owner has one contiguous range (start, count) in All.
	std::unordered_map<const void*, std::pair<size_t, size_t>> mainRanges;
	{
		size_t index = 0;
		while (index < VisibleDrawCommands.All.size())
		{
			const void* owner = VisibleDrawCommands.All[index]->Owner;
			size_t count = 0;
			while (index + count < VisibleDrawCommands.All.size() && VisibleDrawCommands.All[index + count]->Owner == owner)
				count++;
			mainRanges[owner] = std::make_pair(index, count);
			index += count;
		}
	}

	// Every mesh the main loop finalised, including those that collected no commands, so none is finalised twice.
	const std::unordered_set<IDrawMesh*> mainFinalized(VissibleRenderList.begin(), VissibleRenderList.end());

	const std::vector<RenderCamera*>& submitted = RenderCameraManager::GetSubmitted();

	for (RenderCamera* camera : submitted)
		camera->DrawCommands.Clear();

	// Distance from each camera to each command, so the per-camera sorts never touch cmd->SortDistance (it keeps meaning the distance to the main camera).
	std::unordered_map<const RenderCamera*, std::unordered_map<IDrawCommand*, float>> commandDistances;

	for (auto var : LevelObjects)
	{
		if (!var->Visible) continue;

		for (IDrawMesh* mesh : var->GetDrawMeshes())
		{
			// The submitted cameras that can see this mesh.
			std::vector<RenderCamera*> visibleCameras;
			for (RenderCamera* camera : submitted)
			{
				if (mesh->IsVisibleFrom(*camera) && !mesh->ShowsCamera(camera))
					visibleCameras.push_back(camera);
			}

			if (visibleCameras.empty())
				continue;

			std::vector<IDrawCommand*> meshCommandsCopy;

			if (mainFinalized.count(mesh))
			{
				// The main loop already finalised this mesh: reuse the commands it collected (a mesh may have none). Its WasRended
				// state stays as the main loop left it.
				auto mainRange = mainRanges.find(mesh);
				if (mainRange != mainRanges.end())
				{
					const size_t start = mainRange->second.first;
					const size_t count = mainRange->second.second;
					for (size_t i = 0; i < count; i++)
						meshCommandsCopy.push_back(VisibleDrawCommands.All[start + i]);
				}
			}
			else
			{
				// Finalise the mesh exactly as the main loop does.
				if (mesh->WasRended == false)
				{
					mesh->WasRended = true;

					mesh->StartedRendering();
				}

				mesh->LastRenderedTime = Time::GameTime;
				mesh->WasRended = true;

				mesh->FinalizeFrameData();

				meshCommands.clear();
				mesh->CollectDrawCommands(meshCommands);

				const float distance = mesh->GetDistanceToCamera();

				for (IDrawCommand* cmd : meshCommands)
				{
					cmd->SortDistance = distance;
					cmd->Owner = mesh;
					cmd->SortKey = cmd->GetSortKey();

					meshCommandsCopy.push_back(cmd);
				}

				// The renderer calls PreDraw() on everything in VissibleRenderList.
				VissibleRenderList.push_back(mesh);
			}

			for (RenderCamera* camera : visibleCameras)
			{
				const float cameraDistance = glm::distance(camera->Position, mesh->GetBoundingBox().Center());

				for (IDrawCommand* cmd : meshCommandsCopy)
				{
					// Viewmodel commands only go into cameras that draw the viewmodel.
					if (cmd->IsViewmodel && !camera->DrawViewmodel)
						continue;

					commandDistances[camera][cmd] = cameraDistance;

					camera->DrawCommands.All.push_back(cmd);

					(cmd->GetSurfaceType() == SurfaceType::Transparent
						? camera->DrawCommands.Transparent
						: camera->DrawCommands.Depth).push_back(cmd);
				}
			}
		}
	}

	// Sort each camera's lists with that camera's own distance.
	for (RenderCamera* camera : submitted)
	{
		auto& distances = commandDistances[camera];

		// Opaque/Masked: batch by shader identity, then front-to-back within a batch.
		std::sort(camera->DrawCommands.Depth.begin(), camera->DrawCommands.Depth.end(),
			[&](IDrawCommand* a, IDrawCommand* b) {
				if (a->SortKey != b->SortKey) return a->SortKey < b->SortKey;
				return distances[a] < distances[b];
			});

		// Transparent: strictly back-to-front, no batching.
		std::sort(camera->DrawCommands.Transparent.begin(), camera->DrawCommands.Transparent.end(),
			[&](IDrawCommand* a, IDrawCommand* b) { return distances[a] > distances[b]; });
	}
}
