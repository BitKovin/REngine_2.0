#include "Panic.h"
#include "../NpcBase.h"
#include "../Combat/CombatPlaces.h"
#include "../Combat/NpcCombatCoordinator.h"
#include "../Investigations/NpcAlert.h"
#include "../../Player/Player.hpp"
#include "../../Player/Weapons/WeaponFirearm.h"

#include <RandomHelper.h>

static constexpr float calmTime = 20.0f; // after the last sign of the danger
static constexpr float closeDistance = 12.0f; // he does not stay this near to the danger
static constexpr float farDistance = 25.0f; // whoever begins to run so far away does not come nearer any more

static float GetFlatDistance(const vec3& a, const vec3& b)
{
	return distance(MathHelper::XZ(a), MathHelper::XZ(b));
}

static bool IsPlayerAimingAt(const vec3& point)
{
	const Player* player = Player::Instance;

	if (player == nullptr || dynamic_cast<const WeaponFirearm*>(player->currentWeapon) == nullptr) return false;

	const vec3 toPoint = point - (player->Position + vec3(0, 0.7f, 0));

	if (length(toPoint) > 10.0f) return false;

	return dot(MathHelper::Normalized(toPoint), MathHelper::GetForwardVector(player->cameraRotation)) > cos(glm::radians(15.0f));
}

// ── Fear ─────────────────────────────────────────────────────────────────────

void Panic::Scare(const Danger& newDanger, bool wasTold)
{
	if (owner->CanPanic() == false) return;

	const bool isSame = danger.id == newDanger.id;

	if (IsScared())
	{
		if (newDanger.isBody && danger.isBody == false) return; // the one who hurts people is worse
		if (newDanger.isBody && isSame) return; // looking at it does not scare him again
	}

	const double shotTime = isSame ? std::max(danger.shotTime, newDanger.shotTime) : newDanger.shotTime;

	danger = newDanger;
	danger.shotTime = shotTime;
	danger.noticedTime = Time::GameTime;

	timeLeft = calmTime;

	if (IsScared()) return;

	this->wasTold = wasTold;
	reactionTime = 0.25f + 0.03f * GetFlatDistance(owner->Position, danger.position) + 0.35f * RandomHelper::RandomFloat();
}

void Panic::UpdateFear()
{
	if (owner->CanPanic() == false) return;

	UpdateDanger();

	if (IsScared() == false)
	{
		CatchPanic();
		return;
	}

	if (isActive == false)
	{
		reactionTime -= Time::DeltaTimeF;

		if (reactionTime > 0.0f) return;

		Start();
	}

	timeLeft -= Time::DeltaTimeF;

	if (timeLeft <= 0.0f)
	{
		isActive = false;
		canTellGuard = false;
		return;
	}

	canTellGuard = IsNextToGuard() && seesDanger == false && owner->HasNewsForGuard();

	way = NpcCombatCoordinator::Get()->Report(PanicReport{ owner->Id, owner->Position, danger });
}

void Panic::Start()
{
	isActive = true;
	reactionTime = -1.0f;

	runningTime = 0.0f;
	startDistance = GetFlatDistance(owner->Position, danger.position);
	hasHidden = false;
	way = FleeWay();

	// What he was looking at does not matter any more. What scared him he still tells a guard.
	if (owner->currentInvestigation && owner->currentInvestigation->reason > InvestigationReason::Scream)
	{
		owner->currentInvestigation = nullptr;
		owner->report_to_guard = false;
	}

	if (wasTold) return;

	NpcBase::globalPhraceDelay = Delay(); // he does not wait until the others have spoken
	owner->PlayPhrace(owner->vo_scream);
	NpcAlert::Send(InvestigationReason::Scream, danger.position, danger.id, owner->observer->position, 15.0f);
}

// He sees somebody else who panics.
void Panic::CatchPanic()
{
	for (const auto& seen : owner->observer->visibleTargets)
	{
		if (seen->HasTag("panicking") == false) continue;

		const NpcBase* other = dynamic_cast<const NpcBase*>(Level::Current->FindEntityWithId(seen->ownerId));

		if (other == nullptr || other->panic->isActive == false || other->panic->timeLeft < 5.0f) continue;

		Scare(other->panic->danger, true);
		timeLeft = other->panic->timeLeft; // not longer than the other one, else they would scare each other for ever
		return;
	}
}

// Where the danger is, and if it is still there.
void Panic::UpdateDanger()
{
	seesDanger = false;

	for (const auto& seen : owner->observer->visibleTargets)
	{
		const bool isTarget = owner->IsDealingWithTarget() && seen->ownerId == owner->currentTarget.id;
		const bool isAiming = Player::Instance && seen->ownerId == Player::Instance->Id && IsPlayerAimingAt(owner->observer->position);

		if (isTarget || isAiming)
			Scare(Danger{ seen->ownerId, seen->position });

		if (seen->ownerId != danger.id) continue;

		danger.isBody = seen->HasTag("dead");
		danger.position = seen->position;
		danger.noticedTime = Time::GameTime;
		seesDanger = danger.isBody == false;
	}

	if (IsScared() == false) return;

	const NpcCombatCoordinator* coordinator = NpcCombatCoordinator::Find();

	if (seesDanger || (coordinator && coordinator->IsAnybodyAfter(danger.id)))
		timeLeft = calmTime;
}

// While he is scared he does not go and look for a guard, he only tells the one who is next to him.
bool Panic::IsNextToGuard()
{
	owner->FindClosestGuard();

	const NpcBase* guard = owner->GetClosestGuard();

	return guard && guard->Id != danger.id && GetFlatDistance(owner->Position, guard->Position) < 6.0f;
}

// ── Running ──────────────────────────────────────────────────────────────────

void Panic::Enter()
{
	owner->movementLockDelay = Delay(); // he does not finish what he was doing

	straightTime = 0.0f;
	stuckTime = 0.0f;
	stuckPosition = owner->Position;
}

void Panic::Update(float deltaTime)
{
	slowsDown = false;

	if (isActive == false)
	{
		action = "is startled";
		LookAtDanger();
		return;
	}

	runningTime += deltaTime;

	if (RunStraight(deltaTime)) return;

	vec3 direction;

	if (GetDirection(direction) == false)
	{
		if (IsDangerClose() && StartRunningStraight()) return;

		Hide();
		return;
	}

	if (IsStuck(deltaTime) && StartRunningStraight()) return;

	slowsDown = way.isAlmostSafe && seesDanger == false;
	action = slowsDown ? "slows down" : "runs";

	owner->RunAlong(direction);
	LookBack(deltaTime);
}

bool Panic::GetDirection(vec3& direction) const
{
	const vec3 away = MathHelper::Normalized(MathHelper::XZ(owner->Position - danger.position));

	if (way.kind == FleeWay::Kind::NoMap)
	{
		direction = away;
		return IsDangerClose() || runningTime > 0.8f; // he waits a moment for the map, better than to run the wrong way
	}

	direction = way.direction;

	if (way.kind != FleeWay::Kind::Run) return false;

	// Nobody who has got away runs back past the danger, even when it is safer there.
	return HasGotAway() == false || dot(direction, away) > -0.6f;
}

bool Panic::HasGotAway() const
{
	return hasHidden || startDistance > farDistance || GetFlatDistance(owner->Position, danger.position) > startDistance + 10.0f;
}

bool Panic::IsDangerClose() const
{
	return seesDanger || GetFlatDistance(owner->Position, danger.position) < closeDistance;
}

// There is a crowd in the door, or something in his way.
bool Panic::IsStuck(float deltaTime)
{
	stuckTime += deltaTime;

	if (GetFlatDistance(owner->Position, stuckPosition) > 0.6f)
	{
		stuckPosition = owner->Position;
		stuckTime = 0.0f;
	}

	return stuckTime > 1.5f;
}

// The map does not help him here: he runs a few metres straight away from the danger.
bool Panic::StartRunningStraight()
{
	if (FindPlaceToBackOff(owner->Position, danger.position, 8.0f, straightTarget) == false) return false;

	straightTime = 3.0f;
	stuckTime = 0.0f;

	return RunStraight(0.0f);
}

bool Panic::RunStraight(float deltaTime)
{
	straightTime -= deltaTime;

	if (straightTime <= 0.0f || GetFlatDistance(owner->Position, straightTarget) < 0.8f)
	{
		straightTime = 0.0f;
		return false;
	}

	action = "runs straight away";
	owner->RunAlong(MathHelper::XZ(straightTarget - owner->Position));

	return true;
}

// Over his shoulder, now and then.
void Panic::LookBack(float deltaTime)
{
	lookBackTime -= deltaTime;

	if (lookBackTime < 0.0f)
		owner->GlanceAt(danger.position);

	if (lookBackTime < -0.7f)
		lookBackTime = 3.0f + 3.0f * RandomHelper::RandomFloat();
}

void Panic::Hide()
{
	action = way.kind == FleeWay::Kind::Trapped ? "can't get away" : way.kind == FleeWay::Kind::NoMap ? "looks for a way" : "hides";

	if (way.kind != FleeWay::Kind::NoMap)
		hasHidden = true;

	stuckTime = 0.0f;
	LookAtDanger();
}

void Panic::LookAtDanger()
{
	owner->desiredLookVector = MathHelper::XZ(danger.position - owner->Position);
	owner->GlanceAt(danger.position);
}

// ── Save ─────────────────────────────────────────────────────────────────────

nlohmann::json Panic::Serialize()
{
	nlohmann::json data;

	SERIALIZE_FIELD(data, danger);
	SERIALIZE_FIELD(data, wasTold);
	SERIALIZE_FIELD(data, reactionTime);
	SERIALIZE_FIELD(data, isActive);
	SERIALIZE_FIELD(data, timeLeft);
	SERIALIZE_FIELD(data, startDistance);
	SERIALIZE_FIELD(data, hasHidden);

	return data;
}

void Panic::Deserialize(nlohmann::json& data)
{
	DESERIALIZE_FIELD(data, danger);
	DESERIALIZE_FIELD(data, wasTold);
	DESERIALIZE_FIELD(data, reactionTime);
	DESERIALIZE_FIELD(data, isActive);
	DESERIALIZE_FIELD(data, timeLeft);
	DESERIALIZE_FIELD(data, startDistance);
	DESERIALIZE_FIELD(data, hasHidden);
}

std::string Panic::GetDebugText() const
{
	return std::string("Panic: ") + action + ", calm in " + std::to_string((int)timeLeft) + " s";
}
