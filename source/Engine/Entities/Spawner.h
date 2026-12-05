#pragma once
#include "../Entity.h"
#include <Logger.hpp>

class Spawner : public Entity
{
public:

	RS_CLASS_AS(Spawner, Spawner, Entity);

	RS_EVENT0(OnSpawned);

	string spawnClassName = "testnpc";
	string onSpawnedAction = "spawned";
	string onDespawnedAction = "despawned";
	string actionTarget = "";

	bool autoTriggerOnPlayer = false;

	Spawner()
	{

	}

	void FromData(EntityData data)
	{
		Entity::FromData(data);

		spawnClassName = data.GetPropertyString("className", spawnClassName);
		onSpawnedAction = data.GetPropertyString("onSpawned", onSpawnedAction);
		onDespawnedAction = data.GetPropertyString("onDespawned", onDespawnedAction);
		actionTarget = data.GetPropertyString("target", actionTarget);
		autoTriggerOnPlayer = data.GetPropertyBool("autoTrigger");
	}

	void LoadAssets()
	{
		PreloadEntityType(spawnClassName);
	}

	void PerformSpawn()
	{
		Entity* entity = LevelObjectFactory::instance().create(spawnClassName);
		if (entity == nullptr)
		{
			Logger::Log("failed to spawn entity of type :" + spawnClassName);
			return;
		}
		entity->Position = Position;
		entity->Rotation = Rotation;
		entity->OwnerId = Id;



		Level::Current->AddEntity(entity);

		entity->Start();

		if (autoTriggerOnPlayer)
		{
			entity->OnAction("triggerOnPlayer");
		}
		

		CallActionOnEveryEntityWithName(actionTarget, onSpawnedAction);
		OnSpawned();

	}

	void Spawn() { PerformSpawn(); }
	RS_METHOD(Spawn, "", "Spawns one entity of the configured class");

	void OnAction(string action)
	{

		if (action == "despawned")
		{
			CallActionOnEveryEntityWithName(actionTarget, onDespawnedAction);
			return;
		}

		PerformSpawn();

	}


private:

};