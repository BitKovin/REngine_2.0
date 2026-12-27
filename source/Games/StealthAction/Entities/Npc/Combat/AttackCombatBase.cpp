#include "AttackCombatBase.h"
#include "NpcCombatCoordinator.h"
#include "../NpcBase.h"

void AttackCombatBase::Enter()
{
	CombatBase::Enter();
	StopFight();

	unseenTime = 100.0f; // the target is new to him

	order = CombatOrder();
	report = CombatReport();
}

void AttackCombatBase::Update(float deltaTime)
{
	if (owner->SeesTarget())
	{
		if (unseenTime > 2.5f)
			OnTargetFound();

		unseenTime = 0.0f;
		owner->currentInvestigation = nullptr; // the fight is more important, he does not come back to it
	}
	else
	{
		unseenTime += deltaTime;
	}

	if (order.isTargetLost && owner->SeesTarget() == false)
	{
		StopFight();
		owner->TargetLost();
	}
	else if (order.role == CombatRole::Check)
	{
		StopFight();
		CheckLastSeenPlace(deltaTime);
	}
	else if (order.role == CombatRole::Search)
	{
		StopFight();
		report.search = lookAround.Search(*owner, order.search, deltaTime);
	}
	else
	{
		checkTime = 0.0f;
		Fight(deltaTime);
	}
}

void AttackCombatBase::LateUpdate()
{
	if (owner->IsInCombat() == false || owner->isStunned())
	{
		order = CombatOrder(); // he does not report, so somebody else gets what he had to do
		report = CombatReport();
		return;
	}

	const TargetInfo& target = owner->currentTarget;

	report.npcId = owner->Id;
	report.fraction = owner->GetFractionTag();
	report.targetId = target.id;

	report.position = owner->Position;
	report.seesTarget = target.sees;
	report.targetPosition = target.lastSeenPosition;
	report.targetVelocity = target.lastSeenVelocity;
	report.lastSeenTime = target.lastSeenTime;

	report.usesSword = UsesSword();
	report.isSwinging = IsSwinging();
	report.isBusy = IsBusy();

	order = NpcCombatCoordinator::Get()->Report(report);
	report = CombatReport();
}

// He goes where the target was seen last and looks around there for a moment.
void AttackCombatBase::CheckLastSeenPlace(float deltaTime)
{
	const bool arrived = owner->WalkTo(order.place, 1.0f) || owner->CantGetCloser();

	checkTime = arrived ? checkTime + deltaTime : 0.0f;

	report.foundNobody = checkTime > 0.5f;
}

bool AttackCombatBase::IsTargetInAttackRange() const
{
	return GetTargetDistance() < attackRange;
}

float AttackCombatBase::GetTargetDistance() const
{
	return distance(MathHelper::XZ(owner->currentTarget.lastSeenPosition), MathHelper::XZ(owner->Position));
}

bool AttackCombatBase::IsTargetInFront(float angle) const
{
	const Entity* target = owner->GetTarget();

	if (target == nullptr) return false;

	const vec3 forward = MathHelper::GetForwardVector(owner->mesh->Rotation);
	const vec3 toTarget = MathHelper::Normalized(MathHelper::XZ(target->Position - owner->Position));

	return dot(forward, toTarget) > cos(glm::radians(angle));
}

// Not when it stepped out of the way, or when somebody stands in between.
bool AttackCombatBase::HitsTarget(float reach, float angle, Physics::HitResult& hit) const
{
	if (IsTargetInFront(angle) == false) return false;

	const Entity* target = owner->GetTarget();

	const vec3 start = owner->Position + vec3(0, 0.3f, 0);
	const vec3 toTarget = MathHelper::Normalized(MathHelper::XZ(target->Position - owner->Position));

	hit = Physics::SphereTrace(start, start + toTarget * reach, 0.35f, BodyType::GroupHitTest, {}, { owner });

	return hit.hasHit && hit.entity == target;
}

void AttackCombatBase::DamageTarget(float damage, const Physics::HitResult& hit)
{
	const vec3 direction = MathHelper::FastNormalize(hit.shapePosition - owner->Position);

	hit.entity->OnPointDamage(damage, hit.shapePosition, direction, hit.hitboxName, owner, owner);
}

std::string AttackCombatBase::GetDebugText() const
{
	std::string text = std::string("Combat: ") + GetCombatRoleName(order.role) + ", " + GetFightText();

	if (order.aimsToHit) text += ", aims to hit";
	if (order.maySwing) text += ", may swing";
	if (order.isBehindCover) text += ", has cover";

	return text + ", unseen for " + std::to_string(unseenTime);
}

nlohmann::json AttackCombatBase::Serialize()
{
	nlohmann::json data = CombatBase::Serialize();
	SERIALIZE_FIELD(data, attackDelay);
	return data;
}

void AttackCombatBase::Deserialize(nlohmann::json& data)
{
	CombatBase::Deserialize(data);
	DESERIALIZE_FIELD(data, attackDelay);
}
