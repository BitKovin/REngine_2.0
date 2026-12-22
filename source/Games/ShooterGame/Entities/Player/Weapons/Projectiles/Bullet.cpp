#include "Bullet.h"

#include <algorithm>
#include <Physics.h>

#include <Particle/GlobalParticleSystem.hpp>

#include <Entities/PointLight.h>

#include "../../Player.hpp"

#include "../WeaponFirearm.h"
#include "../../../Enemy/IEnemy.h"
#include "../../../Enemy/Enemies/NpcHumanBase.h"
#include "../../../Npc/NpcBase.h"
#include "../../../Npc/Combat/CombatBehaviorBase.h"
#include "../../../Npc/Combat/CombatTuning.h"
REGISTER_ENTITY(Bullet, "bullet")

Bullet::Bullet()
{
	DestroyOnOwnerDisconnect = true;
}

Bullet::~Bullet()
{
}

void Bullet::Start()
{

	oldPos = Position;

	trail = (ParticleSystem*)Spawn(trailTypeName);
	trail->Position = Position;
	trail->Rotation = Rotation;
	trail->Start();

	if (OwnerTag == "player")
	{
		owner = Player::Instance;
	}


}	

void Bullet::Update()
{

	float travelDistance = Speed * Time::DeltaTimeF;

	traveledDistance += travelDistance;

	vec3 forward = MathHelper::GetForwardVector(Rotation);

	Position += MathHelper::GetForwardVector(Rotation) * travelDistance;

	trail->Position = Position;

}

void Bullet::AsyncUpdate() {
	// Only the physics trace happens here. This runs in parallel across all
	// entities, so nothing below may read/write other entities' state.

	// 1. LineTrace for world hits (0 radius so it doesn't catch on wall corners)
	auto worldHit = Physics::LineTrace(oldPos, Position, BodyType::World);

	// 2. SphereTrace for entities (larger hitbox for forgiving gameplay)
	// We use GroupHitTest for entities, keeping the owner exclusion if owned.
	auto entityHit = isOwned
		? Physics::SphereTrace(oldPos, Position, 0.07f, BodyType::GroupHitTest & ~BodyType::World, {}, { owner })
		: Physics::SphereTrace(oldPos, Position, 0.1f, BodyType::GroupHitTest & ~BodyType::World);

	// 3. Resolve the closest hit
	// NOTE: Change '.fraction' to '.distance' or '.time' if your engine's hit struct uses a different name.
	if (worldHit.hasHit && entityHit.hasHit)
	{
		asyncHit = (worldHit.fraction < entityHit.fraction) ? worldHit : entityHit;
	}
	else
	{
		// Fallback to whichever one actually registered a hit (if any)
		asyncHit = worldHit.hasHit ? worldHit : entityHit;
	}
}

// A bullet that passes close to an NPC without hitting it pins that NPC down
// (COMBAT_AI_DESIGN.md §13.1). Runs on the main thread: it writes other NPCs.
void Bullet::SuppressNearbyNpcs()
{
	constexpr float NearMissRadius = 1.5f;

	const vec3 segment = Position - oldPos;
	const float lengthSquared = glm::dot(segment, segment);
	if (lengthSquared < 0.000001f) return;

	const vec3 middle = (oldPos + Position) * 0.5f;
	const float reach = std::sqrt(lengthSquared) * 0.5f + NearMissRadius;

	for (const auto& observer : AiPerceptionSystem::GetObserversInRadius(middle, reach))
	{
		NpcBase* npc = dynamic_cast<NpcBase*>(observer->ownerPtr);

		if (!npc || npc == owner || npc->GetFractionTag() == OwnerTag) continue;
		if (asyncHit.hasHit && asyncHit.entity == npc) continue; // a hit is the damage code's business

		if (std::find(suppressedNpcIds.begin(), suppressedNpcIds.end(), npc->Id) != suppressedNpcIds.end()) continue;

		const float along = glm::clamp(glm::dot(npc->Position - oldPos, segment) / lengthSquared, 0.0f, 1.0f);
		const vec3 closest = oldPos + segment * along;

		if (glm::distance(closest, npc->Position) >= NearMissRadius) continue;

		npc->OnNearMiss(owner);
		suppressedNpcIds.push_back(npc->Id);
	}
}

void Bullet::LateUpdate()
{

	if (isOwned)
	{
		SuppressNearbyNpcs();

		if (asyncHit.hasHit)
		{

			if (asyncHit.entity == owner)
			{
				oldPos = Position;
				return;
			}

			if (asyncHit.entity->HasTag(OwnerTag) == false)
			{

				TargetHit(asyncHit);

			}



			//Logger::Log(hit.surfaceName);

			//GlobalParticleSystem::SpawnParticleAt("hit_flesh", hit.position, MathHelper::FindLookAtRotation(vec3(0), MathHelper::FastNormalize(Position - oldPos)), vec3(2.0f));



			Position = asyncHit.position;
			trail->Position = asyncHit.position;
			trail->StopAll();
			trail->DestroyWithDelay(0.5f);
			trail = nullptr;
			UpdateEnabled = false;
			Destroy();

			return;
		}
	}
	else
	{
		if (asyncHit.hasHit)
		{
			UpdateEnabled = false;
			Visible = false;
			Position = asyncHit.position;
			trail->Position = asyncHit.position;
			trail->StopAll();
			trail->DestroyWithDelay(0.5f);
			return;
		}

	}



	if (traveledDistance > MaxDistance)
	{
		Visible = false;
		UpdateEnabled = false;
		Destroy();
		trail->Position = Position;// hit.position;
		trail->StopAll();
		trail->DestroyWithDelay(0.5f);
		trail = nullptr;
	}

	oldPos = Position;

}

float Bullet::LaunchedDamage(Entity* target)
{
	if (Player::Instance == nullptr || damageCauser != Player::Instance)
		return Damage;

	// Only a living enemy counts, not a wall or a corpse. The guards (NpcBase) cannot be launched, but the player can.
	NpcHumanBase* npc = dynamic_cast<NpcHumanBase*>(target);
	const bool alive = npc != nullptr ? npc->CanBeKicked() : dynamic_cast<NpcBase*>(target) != nullptr && !target->HasTag("dead");
	if (!alive)
		return Damage;

	const bool enemyLaunched = npc != nullptr && npc->IsLaunched();
	const bool playerLaunched = Player::Instance->launch.IsLaunched();
	if (!enemyLaunched && !playerLaunched)
		return Damage;

	WeaponFirearm* weapon = dynamic_cast<WeaponFirearm*>(sourceWeapon.Resolve());
	if (weapon == nullptr)
		return Damage;

	weapon->OnLaunchedHit(enemyLaunched, playerLaunched);
	return Damage * weapon->params.launchedDamageMultiplier;
}

void Bullet::TargetHit(Physics::HitResult hit)
{

	if (isOwned == false) return;

	hit.entity->OnPointDamage(LaunchedDamage(hit.entity), hit.position, MathHelper::FastNormalize(Position - oldPos), hit.hitboxName, damageCauser, this);

	Logger::Log("Hit surface: " + to_string(hit.surfaceMaterialType) + "   on entity: " + hit.entity->ClassName);

	IEnemy* enemy = dynamic_cast<IEnemy*>(hit.entity);

	if (enemy)
	{
		if (debuffStacks > 0 && debuffOnHit != "")
		{
			enemy->AddDebuffStacks(debuffOnHit, debuffStacks);
		}

	}

	vec3 forward = MathHelper::GetForwardVector(Rotation);
	Physics::AddImpulseAtLocation(hit.hitbody, forward * (Damage + 3) * 10.0f, hit.position);

}

void Bullet::NetSerialize(NetPacket& packet)
{

	packet.WriteVector3(Position);
	packet.WriteVector3(Rotation);

}

void Bullet::NetDeserialize(NetPacket & packet)
{

	Position = packet.ReadVector3();
	Rotation = packet.ReadVector3();

}
