#include "CombatRanged.h"
#include "CombatPlaces.h"
#include "../NpcBase.h"

#include "../../Player/Player.hpp"
#include "../../Player/Weapons/Projectiles/Bullet.h"
#include "../../Enemy/Enemies/NpcHelper.h"
#include "../Investigations/NpcAlert.h"

#include <Physics.h>
#include <RandomHelper.h>

static const int magazineSize = 8;
static const float bulletSpeed = 50.0f;

static float GetRandom(float min, float max)
{
	return mix(min, max, RandomHelper::RandomFloat());
}

void CombatRanged::Enter()
{
	AttackCombatBase::Enter();

	shotsInMagazine = magazineSize;
}

void CombatRanged::Fight(float deltaTime)
{
	aimsAtTarget = false;

	if (KeepDistance()) return;

	GoToPlace();

	if (facesTarget == false || IsDucking() || reloadDelay.Wait()) return;

	Entity* target = owner->GetTarget();

	if (owner->SeesTarget() && target)
		ShootAtTarget(target, deltaTime);
	else if (unseenTime < 3.0f)
		Suppress();
}

void CombatRanged::StopFight()
{
	facesTarget = false;
	aimsAtTarget = false;

	duckDelay = Delay();
	aimDelay.AddDelay(0.8f);
}

// The player gets a moment and a warning shot before he can be hit.
void CombatRanged::OnTargetFound()
{
	aimDelay.AddDelay(1.0f);
	isFirstShot = true;
}

// ── The target is too close ──────────────────────────────────────────────────

bool CombatRanged::KeepDistance()
{
	if (kickTime.Wait()) return true; // the kick is not over
	if (owner->SeesTarget() == false) return false;

	if (GetTargetDistance() < 1.5f && kickDelay.Wait() == false)
	{
		Kick();
		return true;
	}

	if (GetTargetDistance() > 4.0f || IsInHurry()) return false;

	vec3 place;

	if (FindPlaceToBackOff(owner->Position, owner->currentTarget.lastSeenPosition, 3.0f, place) == false) return false;

	duckDelay = Delay();
	aimDelay.AddDelay(0.7f); // he can't shoot while he steps back
	facesTarget = true;

	owner->WalkTo(place, 0.6f);
	return true;
}

void CombatRanged::Kick()
{
	owner->PlayActionAnimation("sword_kick");

	const float duration = owner->GetActionAnimationRemainingTime();

	kickTime.AddDelay(duration);
	kickDelay.AddDelay(3.0f);
	owner->movementLockDelay.AddDelay(duration);

	duckDelay = Delay();
	aimDelay.AddDelay(duration + 0.7f);
	facesTarget = true;
}

void CombatRanged::OnAnimationEvent(const AnimationEvent& event)
{
	if (event.eventName == "attack_kick")
		kickLands = true;
}

void CombatRanged::LateUpdate()
{
	if (kickLands)
	{
		kickLands = false;
		LandKick();
	}

	AttackCombatBase::LateUpdate();
}

// It goes through a block and pushes the player away.
void CombatRanged::LandKick()
{
	Physics::HitResult hit;

	if (HitsTarget(1.4f, 20.0f, hit) == false) return;

	DamageTarget(5.0f, hit);

	Player* player = dynamic_cast<Player*>(hit.entity);

	if (player == nullptr) return;

	const vec3 away = MathHelper::Normalized(MathHelper::XZ(player->Position - owner->Position));
	player->controller.SetVelocity(away * 7.0f + vec3(0, 2.0f, 0));
}

// ── His place ────────────────────────────────────────────────────────────────

void CombatRanged::GoToPlace()
{
	const bool canStay = owner->SeesTarget() && IsTargetInAttackRange() && order.role != CombatRole::WalkUp;

	if (order.hasPlace)
		GoTo(order.place);
	else if (canStay)
		GoTo(owner->Position);
	else
		GoTo(owner->currentTarget.lastSeenPosition);

	if (CanDuck() == false)
		StopDucking();
}

void CombatRanged::GoTo(const vec3& place)
{
	const float placeDistance = distance(MathHelper::XZ(place), MathHelper::XZ(owner->Position));

	isAtPlace = owner->WalkTo(place, 0.7f);
	facesTarget = isAtPlace || (placeDistance < 5.0f && IsInHurry() == false); // he does not run backwards or sideways

	if (owner->CantGetCloser())
		report.needsNewPlace = true;
}

// He stands up to reload, so that the player gets a chance.
bool CombatRanged::CanDuck()
{
	return isAtPlace && order.isBehindCover && reloadDelay.Wait() == false;
}

void CombatRanged::Duck()
{
	const float duration = GetRandom(3.0f, 5.0f);

	duckDelay.AddDelay(duration);
	aimDelay.AddDelay(duration + 0.3f);
}

void CombatRanged::StopDucking()
{
	if (IsDucking() == false) return;

	duckDelay = Delay();
	aimDelay.AddDelay(0.3f);
}

void CombatRanged::OnHurt()
{
	AttackCombatBase::OnHurt();
	StopDucking();
}

// ── Shooting ─────────────────────────────────────────────────────────────────

void CombatRanged::ShootAtTarget(Entity* target, float deltaTime)
{
	aimsAtTarget = true;

	const vec3 aimPoint = GetAimPoint(target);

	if (IsReadyToShoot(aimPoint) == false) return;

	if (IsLineBlocked(aimPoint))
	{
		blockedTime += deltaTime;

		if (blockedTime > 1.5f)
		{
			report.isShotBlocked = true;
			blockedTime = 0.0f;
		}
		return;
	}

	blockedTime = 0.0f;

	const bool hits = RandomHelper::RandomFloat() < GetHitChance(target);

	if (hits)
		hitDelay.AddDelay(1.0f);

	isFirstShot = false;

	Shoot(hits ? aimPoint : aimPoint + GetMissOffset(aimPoint));
}

// The target hid a moment ago: he shoots at that place, so that it stays there.
void CombatRanged::Suppress()
{
	const vec3 place = owner->currentTarget.lastSeenPosition;

	auto wall = Physics::LineTrace(owner->weaponMesh->Position, place, BodyType::World);
	const bool isWorthIt = wall.hasHit == false || distance(wall.position, place) < 2.5f;

	if (isWorthIt == false) return;

	aimsAtTarget = true;

	if (IsReadyToShoot(place) == false) return;

	shotsInBurst = 2; // no burst and no ducking, he keeps it down until somebody looks
	Shoot(place + GetMissOffset(place));
	attackDelay.AddDelay(0.45f);
}

bool CombatRanged::IsReadyToShoot(const vec3& point)
{
	if (aimDelay.Wait() || attackDelay.Wait() || owner->IsStaggering()) return false;
	if (length(owner->controller->GetVelocity()) > 3.3f) return false;

	const vec3 forward = MathHelper::GetForwardVector(owner->mesh->Rotation);
	const vec3 toPoint = MathHelper::Normalized(MathHelper::XZ(point - owner->Position));

	return dot(forward, toPoint) > cos(glm::radians(20.0f));
}

// By a wall or by a friend.
bool CombatRanged::IsLineBlocked(const vec3& point) const
{
	const vec3 gun = owner->weaponMesh->Position;

	if (IsShotBlocked(gun, point)) return true;

	auto hit = Physics::SphereTrace(gun, point, 0.1f, BodyType::GroupHitTest, {}, { owner });

	return hit.hasHit && hit.entity->Id != owner->currentTarget.id && dynamic_cast<NpcBase*>(hit.entity) != nullptr;
}

void CombatRanged::Shoot(const vec3& point)
{
	SpawnBullet(point);

	NpcAlert::Scare(Danger{ owner->currentTarget.id, owner->currentTarget.lastSeenPosition }, owner->Position, 25.0f);

	shotsInMagazine--;
	shotsInBurst--;

	if (shotsInMagazine <= 0)
	{
		shotsInMagazine = magazineSize;
		reloadDelay.AddDelay(1.5f);
		owner->PlayPhrace(owner->vo_reloading);
	}

	if (shotsInBurst > 0)
	{
		attackDelay.AddDelay(0.28f);
		return;
	}

	shotsInBurst = 2 + RandomHelper::RandomInt() % 3;
	attackDelay.AddDelay(GetRandom(0.8f, 1.5f));

	if (CanDuck())
		Duck();
}

void CombatRanged::SpawnBullet(const vec3& point)
{
	owner->animator->weapon_pendingAttack = true;

	Bullet* bullet = (Bullet*)Entity::Spawn("bullet");
	bullet->LoadAssets();
	bullet->Position = owner->weaponMesh->Position;
	bullet->Rotation = MathHelper::FindLookAtRotation(vec3(), owner->GetReaction()->AimDisturbance() * (point - owner->Position)); // a hit on his arm throws the shot off
	bullet->Speed = bulletSpeed;
	bullet->OwnerTag = owner->GetFractionTag();
	bullet->Damage = 5;
	bullet->owner = owner;
	bullet->Start();
}

// Where the target will be when the bullet arrives.
vec3 CombatRanged::GetAimPoint(Entity* target) const
{
	vec3 position = target->Position;

	if (Player* player = dynamic_cast<Player*>(target))
		position = player->controller.GetSmoothPosition() - (vec3(0, 1.0f, 0) * player->controller.height * 0.5f) + vec3(0, 1.0f, 0) * player->controller.GetCameraHeight() - vec3(0, 0.6f, 0);

	const float flightTime = distance(owner->Position, target->Position) / bulletSpeed;

	return position + NpcHelper::GetVelocity(target) * flightTime;
}

// 0 for the shots that are only there to scare the player.
float CombatRanged::GetHitChance(Entity* target)
{
	if (order.aimsToHit == false || isFirstShot) return 0.0f;
	if (target == Player::Instance && hitDelay.Wait()) return 0.0f;

	float chance = 0.65f;

	const float targetSpeed = length(NpcHelper::GetVelocity(target));

	if (targetSpeed > 4.0f)
		chance *= 0.45f; // runs
	else if (targetSpeed > 0.5f)
		chance *= 0.8f;

	const float farAway = glm::clamp((GetTargetDistance() - 10.0f) / 15.0f, 0.0f, 1.0f);

	return chance * mix(1.0f, 0.6f, farAway);
}

// Next to the target, on the left or on the right.
vec3 CombatRanged::GetMissOffset(const vec3& point) const
{
	const vec3 forward = MathHelper::Normalized(point - owner->Position);
	const vec3 right = MathHelper::Normalized(glm::cross(forward, vec3(0, 1, 0)));

	const float side = RandomHelper::RandomFloat() < 0.5f ? -1.0f : 1.0f;

	return right * side * GetRandom(0.8f, 1.6f) + vec3(0, GetRandom(-0.3f, 0.3f), 0);
}

// ─────────────────────────────────────────────────────────────────────────────

std::string CombatRanged::GetFightText() const
{
	std::string text = facesTarget ? "" : "runs, ";

	if (aimsAtTarget) text += "aims, ";
	if (duckDelay.GetRemainTime() > 0.0) text += "ducks, ";
	if (reloadDelay.GetRemainTime() > 0.0) text += "reloads, ";

	return text + std::to_string(shotsInMagazine) + " shots left";
}

nlohmann::json CombatRanged::Serialize()
{
	nlohmann::json data = AttackCombatBase::Serialize();
	SERIALIZE_FIELD(data, shotsInMagazine);
	SERIALIZE_FIELD(data, shotsInBurst);
	SERIALIZE_FIELD(data, isFirstShot);
	SERIALIZE_FIELD(data, aimDelay);
	SERIALIZE_FIELD(data, duckDelay);
	SERIALIZE_FIELD(data, reloadDelay);
	SERIALIZE_FIELD(data, hitDelay);
	SERIALIZE_FIELD(data, kickDelay);
	return data;
}

void CombatRanged::Deserialize(nlohmann::json& data)
{
	AttackCombatBase::Deserialize(data);
	DESERIALIZE_FIELD(data, shotsInMagazine);
	DESERIALIZE_FIELD(data, shotsInBurst);
	DESERIALIZE_FIELD(data, isFirstShot);
	DESERIALIZE_FIELD(data, aimDelay);
	DESERIALIZE_FIELD(data, duckDelay);
	DESERIALIZE_FIELD(data, reloadDelay);
	DESERIALIZE_FIELD(data, hitDelay);
	DESERIALIZE_FIELD(data, kickDelay);
}
