#pragma once

#include <vector>

#include "EObject.hpp"
#include "Helpers/JsonHelper.hpp"
#include "Helpers/JsonMacros.hpp"

#include "LevelObject.hpp"

#include "IDrawMesh.h"

#include "glm.h"

#include "Physics.h"

#include "RegisterLevelObject.h"

#include "MapData.h"

#include "Level.hpp"

#include <Ecs/EcsWorld.h>
#include <Ecs/EntityOwner.h>
#include <Ecs/EcsGuard.h>
#include <tuple>
#include <Ecs/ComponentRef.h>
#include <Ecs/ComponentList.h>
#include "Scripting/RsEngineTypes.h"

using namespace std;

class Entity : public LevelObject
{
public:

	RS_CLASS(Entity, Entity);

	vec3 Position = vec3();

	vec3 Rotation = vec3();

	vec3 Scale = vec3(1);

	vector<IDrawMesh*> Drawables;

	Body* LeadBody = nullptr;

	vector<Body*> Bodies;

	bool Unique = false;

	bool SaveGame = false;

	bool UseBoundsCenterForLightVol = true;

	string ClassName = "Entity";
	string Id = "";

	string Name = "";

	float Health = 1;
	float MaxHealth = 100;

	bool AssetsLoaded = false;

	bool ConvexCollision = false;

	string OwnerId = "";

	vector<string> Tags;

	uint64_t networkProxyId = 0; //if this entity is represented by another entity in networking (like remote player that follows local one) store network id here. For entity handle.

	Delay destroyDelay = Delay(1000000000);

	BodyType DefaultBrushGroup = BodyType::WorldOpaque;
	BodyType DefaultBrushCollisionMask = BodyType::GroupCollisionTest;

	double SpawnTime = 0;

	vector<Body*> contactList;

	Entity()
	{
		// One atomic, gated step: create the id AND attach EntityOwner. Safe from
		// any thread (async preload workers construct Entities here too).
		m_Handle = entt::handle(EcsWorld::Registry(), EcsWorld::CreateOwned(this));
		// ECS_COMPONENT member initializers in subclasses run after this
		// constructor body completes, in declaration order - m_Handle is
		// always valid by the time any of them fire.
	}
	virtual ~Entity() 
	{
		DestroyDrawables();

		
		// Gated, and only destroys the row if it still belongs to THIS Entity
		// (guards double-destroy and stale handles that outlived a Reset()).
		EcsWorld::DestroyOwned(m_Handle.entity(), this);
		m_Handle = entt::handle();
	}


	void UpdatePhysics()
	{
		if (LeadBody)
		{
			Position = FromPhysics(LeadBody->GetPosition());
			Rotation = MathHelper::ToYawPitchRoll(FromPhysics(LeadBody->GetRotation()));
		}
	}

	void Start()
	{
		SpawnTime = Time::GameTime;
	}

	virtual void FromData(EntityData data);

	virtual void Finalize()
	{

	}

	virtual LightVolPointData GetLightVolData(bool wallCheck);

	virtual void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr)
	{
		Health -= Damage;
	}

	virtual void Teleport(vec3 position);

	virtual void OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr)
	{
		OnDamage(Damage, DamageCauser, Weapon);
	}

	// An explosion hurts the entity. Damage is final: the falloff with the distance is already applied, and hit zones
	// (headshot multipliers and the like) must not scale it. Origin = centre of the blast. DamageCauser = who caused it
	// (the thrower), Weapon = what did it (the explosion): same meaning as in OnDamage.
	virtual void OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr)
	{
		OnDamage(Damage, DamageCauser, Weapon);
	}

	// Direction of a radial hit: from the blast centre to the point it hit.
	static vec3 RadialDirection(const vec3& Origin, const vec3& Point)
	{
		const vec3 away = Point - Origin;
		const float length = glm::length(away);
		return length > 0.0001f ? away / length : vec3(0.0f, 1.0f, 0.0f);
	}

	const vector<IDrawMesh*>& GetDrawMeshes() override
	{
		return Drawables;
	}

	void DestroyDrawables()
	{
		for (IDrawMesh* mesh : Drawables)
		{
			delete(mesh);
		}

		Drawables.clear();
	}

	void FinalLevelRemove();

	void UpdateDestroyDelay()
	{
		if (destroyDelay.Wait() == false)
		{
			Destroy();
		}
	}

	virtual void DestroyWithDelay(float delay)
	{
		destroyDelay.AddDelay(delay);
	}

	virtual void Destroy();
	RS_METHOD(Destroy, "", "Destroys the entity at the end of the frame");
	RS_METHOD(DestroyWithDelay, "delay", "Destroys the entity after a delay in seconds");
	RS_METHOD(Teleport, "position", "Moves the entity to a position");

	vec3 GetPosition() const { return Position; }
	RS_PURE_METHOD(GetPosition, "", "The entity's position");

	std::string GetName() const { return Name; }
	RS_PURE_METHOD(GetName, "", "The entity's name (targetname in the level)");

	vec3 GetRotation() const { return Rotation; }
	RS_PURE_METHOD(GetRotation, "", "The entity's rotation (euler angles)");

	vec3 GetScale() const { return Scale; }
	RS_PURE_METHOD(GetScale, "", "The entity's scale");

	std::string GetEntityClass() const { return ClassName; }
	RS_PURE_METHOD(GetEntityClass, "", "The entity's class name in the level (door, trigger ...)");
	RS_PURE_METHOD(HasTag, "tag", "True when the entity carries this tag");

	// The engine's own level I/O (Door "open", Spawner "spawn", ...): a script can send the same actions the level editor's targets send.
	void Fire(std::string action) { OnAction(action); }
	RS_METHOD(Fire, "action", "Sends a level action (like open or spawn) to this entity");
	void FireTargets(std::string name, std::string action) { CallActionOnEveryEntityWithName(name, action); }
	RS_METHOD(FireTargets, "name, action", "Sends a level action to every entity with this name");

	//destroys entity here and now if dones't exists in level list.
	virtual void DestroyOnPlace();

	void Serialize(json& target);

	void Deserialize(json& source);

	void LoadAssetsIfNeeded()
	{
		if (AssetsLoaded == false)
		{
			LoadAssets();
			AssetsLoaded = true;

			if (Level::Current->IsEntityTypeLoaded(ClassName) == false)
			{
				Level::Current->AddLoadedEntityType(ClassName);
			}

		}
	}

	bool HasTag(string tag)
	{

		for (auto t : Tags)
		{
			if (tag == t)
			{
				return true;
			}
		}

		return false;
	}

	BoundingBox GetBoundingBox()
	{

		vec3 min = vec3(FLT_MAX);
		vec3 max = vec3(-FLT_MAX);

		for (IDrawMesh* mesh : Drawables)
		{
			if (mesh->IncludeInEntityBounds == false) continue;

			auto bounds = mesh->GetBoundingBox();

			vec3 meshMin = bounds.Min;
			vec3 meshMax = bounds.Max;

			min = glm::min(min, meshMin);
			max = glm::max(max, meshMax);

		}

		if (min == vec3(FLT_MAX) && max == vec3(-FLT_MAX))
		{
			min = Position;
			max = Position;
		}

		return BoundingBox(min, max);
	}

	//bounding boxes that were alerady computed for render. Skips expensive SkeletalMesh bounds computation
	BoundingBox GetFinalizedBoundingBox()
	{

		vec3 min = vec3(FLT_MAX);
		vec3 max = vec3(-FLT_MAX);

		for (IDrawMesh* mesh : Drawables)
		{
			if (mesh->IncludeInEntityBounds == false) continue;

			auto bounds = mesh->GetFinalizedBoundingBox();

			vec3 meshMin = bounds.Min;
			vec3 meshMax = bounds.Max;

			min = glm::min(min, meshMin);
			max = glm::max(max, meshMax);

		}

		if (min == vec3(FLT_MAX) && max == vec3(-FLT_MAX))
		{
			min = Position;
			max = Position;
		}

		return BoundingBox(min, max);
	}

	virtual void OnBodyEntered(Body* body, Entity* entity) {}
	virtual void OnBodyExited(Body* body, Entity* entity) {}

	virtual void OnAction(string action) {}

	static Entity* Spawn(std::string technicalName, bool imOwner = true);

	static void CallActionOnEveryEntityWithName(std::string name, std::string action)
	{

		if (name == "" || Level::Current == nullptr) return;

		auto entities = Level::Current->FindAllEntitiesWithName(name);

		for (Entity* entity : entities)
		{
			entity->OnAction(action);
		}

	}

	static void CallActionOnEntityWithId(std::string id, std::string action)
	{

		if (id == "") return;

		auto entity = Level::Current->FindEntityWithId(id);

		if (entity != nullptr)
		{
			entity->OnAction(action);
		}



	}

	static void PreloadEntityType(std::string technicalName);
	static void PreloadEntityTypeAsync(std::string technicalName);

	//forget in-flight async preloads (call after the thread pool is stopped, e.g. on level close)
	static void ClearPreloadInFlight();

	std::string GetId() override
	{
		return Id;
	}

	void DestroyPhysics();

	// --- ECS ---------------------------------------------------------------
	//
	// Generic escape hatch for components that aren't declared with
	// ECS_COMPONENT below - e.g. something added and removed at runtime
	// rather than being part of this entity's default set:
	//   AddComponent<Stunned>(1.5f);
	//   if (HasComponent<Stunned>()) ...
	//   RemoveComponent<Stunned>();
	//
	// Position/Rotation/Scale/Health above are NOT migrated to components -
	// they stay exactly as they are. Use ECS_COMPONENT/AddComponent for new
	// gameplay data only, not to duplicate what this class already tracks.
	template<typename T, typename... Args>
	T& AddComponent(Args&&... args) { return EcsWorld::AddComponent<T>(m_Handle.entity(), std::forward<Args>(args)...); }

	template<typename T>
	ComponentRef<T> GetComponent() { return ComponentRef<T>(*m_Handle.registry(), m_Handle.entity()); }

	template<typename T>
	bool HasComponent() const { return EcsWorld::HasComponent<T>(m_Handle.entity()); }

	template<typename T>
	void RemoveComponent() { EcsWorld::RemoveComponent<T>(m_Handle.entity()); }

	entt::entity Handle() const { return m_Handle.entity(); }
	const ComponentList& Components() const { return m_Components; }

	void OnLevelRemoved();


protected:

	entt::handle  m_Handle;
	ComponentList m_Components;

	void OnDispose()
	{
		Destroy();
	}

	virtual void LoadAssets()
	{

	}

private:

};

// Type: component type, must already be REGISTER_COMPONENT'd somewhere.
// Name: accessor suffix -> GetName() / HasName(). Reads better than the
// generic GetComponent<T>()/HasComponent<T>() above for a component that's
// a core, always-present part of a specific entity subclass.
// Trailing ... : optional constructor args forwarded to the component's
// constructor (omit for value-initialized defaults).
//
// Requires empty __VA_ARGS__ support (standard in C++20, and already a
// common extension in GCC/Clang/MSVC pre-C++20) since Name-only usage like
// ECS_COMPONENT(AttackCooldown, AttackCooldown) passes zero variadic args.
//
// NOTE: must be invoked at class scope (inside a subclass body), never
// inside a function body.
#define ECS_COMPONENT(Type, Name, ...) \
	public: \
		ComponentRef<Type> Get##Name() { return ComponentRef<Type>(*m_Handle.registry(), m_Handle.entity()); } \
		bool Has##Name() const { return EcsWorld::HasComponent<Type>(m_Handle.entity()); } \
	private: \
		bool m_##Name##_ComponentInit = ( \
			EcsWorld::EmplaceFromTuple<Type>(m_Handle.entity(), std::forward_as_tuple(__VA_ARGS__)), \
			m_Components.Add(entt::type_id<Type>().hash(), #Type), \
			true)