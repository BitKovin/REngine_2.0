#include "NpcDodge.h"

#include "../NpcBase.h"
#include "../../Player/Player.hpp"
#include "../../Player/Weapons/WeaponFirearm.h"

#include <Level.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <RandomHelper.h>

#include <algorithm>
#include <cmath>

// The player holds a gun and looks at the NPC: within the cone of the dodge data and the range. (The NPC reads the camera only
// while it sees the player: the muzzle of a gun pointed at it is something it can see.)
bool NpcDodge::AimsAt(const Entity* target, const vec3& at, float range, float cone)
{
	const Player* player = dynamic_cast<const Player*>(target);
	if (player == nullptr || dynamic_cast<const WeaponFirearm*>(player->currentWeapon) == nullptr) return false;

	const vec3 eye = player->Position + vec3(0.0f, 0.7f, 0.0f);
	const vec3 toPoint = at - eye;
	const float distance = glm::length(toPoint);
	if (distance < 0.5f || distance > range) return false;

	const float cosine = glm::dot(glm::normalize(MathHelper::GetForwardVector(player->cameraRotation)), toPoint / distance);
	return glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f))) <= cone;
}

// A floor point to the side of the line to the player, either side, with a clear way to it. False when there is none.
bool NpcDodge::Begin(NpcContext& context, const std::string& subject)
{
	const NpcDodgeTuning& tuning = context.profile.fight.dodge;
	const NpcBase& npc = context.npc;

	const Entity* player = Level::Current->FindEntityWithId(subject);
	if (player == nullptr) return false;

	const vec3 toPlayer = MathHelper::XZ(player->Position - npc.Position);
	if (glm::length(toPlayer) < 0.1f) return false;

	const vec3 side = glm::normalize(glm::cross(toPlayer, vec3(0.0f, 1.0f, 0.0f)));
	const float first = RandomHelper::RandomFloat() < 0.5f ? 1.0f : -1.0f;

	for (const float sign : { first, -first })
	{
		const int cell = NavGrid::FindCell(npc.Position + side * sign * tuning.distance, 1.5f);
		if (cell < 0) continue;

		const vec3 floor = NavGrid::GetCell(cell).floor;
		const vec3 lift(0.0f, 0.6f, 0.0f);
		if (Physics::LineTrace(npc.Position, floor + lift, BodyType::World).hasHit) continue;

		destination = floor;
		return true;
	}

	return false;
}

bool NpcDodge::Update(NpcContext& context, const std::string& subject, bool sees)
{
	const NpcFightTuning& fight = context.profile.fight;
	const NpcDodgeTuning& tuning = fight.dodge;
	const double now = context.now;
	BodyIntent& intent = context.intent;

	if (phase == Phase::None)
	{
		const NpcFactionTraits& traits = NpcFactionTable::TraitsOf(context.npc.GetFractionTag());
		if (tuning.enabled == false || traits.training < tuning.minTraining) return false;

		if (sees == false || context.body.Melee().Committed() || AimsAt(Level::Current->FindEntityWithId(subject), context.npc.Position, tuning.range, tuning.aimCone) == false)
		{
			aimedSince = -1.0;
			return false;
		}

		if (aimedSince < 0.0)
			aimedSince = now;

		if (now - aimedSince < tuning.aimTime || now - lastDodge < tuning.cooldown) return false;
		if (Begin(context, subject) == false) return false;

		phase = Phase::Tell;
		until = now + tuning.tell;
		lastDodge = now;
		aimedSince = -1.0;
		++dodges;
	}

	// Facing the player all through, like the fight does.
	intent.facing = BodyFacing::Point;
	if (const Entity* player = Level::Current->FindEntityWithId(subject))
		intent.facingPoint = player->Position;
	intent.weapon = NpcWeaponState::Ready;
	intent.glanceAllowed = false;

	if (phase == Phase::Tell)
	{
		intent.crouch = true;

		if (now >= until)
		{
			phase = Phase::Step;
			until = now + tuning.distance / std::max(0.1f, tuning.speed) + 0.15f;
		}
		return true;
	}

	if (now >= until)
	{
		phase = Phase::None;
		return false;
	}

	intent.action = "slide";
	intent.move = true;
	intent.destination = destination;
	intent.acceptRadius = 0.3f;
	intent.gait = NpcGait::Run;
	intent.speed = tuning.speed;
	return true;
}
