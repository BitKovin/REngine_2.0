#include "SkillMelee.h"

#include "SkillFight.h"

#include "../NpcBase.h"
#include "../Director/NpcDirector.h"
#include "../../Player/Player.hpp"

#include <Level.hpp>
#include <RandomHelper.h>

#include <algorithm>
#include <cmath>

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	float Random(const std::array<float, 2>& range)
	{
		return range[0] + (range[1] - range[0]) * RandomHelper::RandomFloat();
	}

	bool IsBlocking(const Player& player)
	{
		return (player.currentWeapon != nullptr && player.currentWeapon->Blocking)
			|| (player.currentOffhandWeapon != nullptr && player.currentOffhandWeapon->Blocking);
	}
}

float MeleeSkill::Want(const NpcContext& context) const
{
	const NpcMeleeTuning& melee = context.profile.melee;
	if (melee.attacks.count("slash") == 0) return 0.0f;

	NpcOrder order;
	std::string subject;
	float want = 0.0f;

	if (NpcDirector::FindOrder(context.npc.Id, SituationKind::Combat, order, subject))
	{
		if (order.role == NpcRole::AlarmRunner || order.role == NpcRole::Thrower) return 0.0f;
		want = order.role == NpcRole::Released ? 45.0f : 70.0f;
	}
	else if (context.mind.SeesHostile())
	{
		const NpcConcern* top = context.mind.TopConcern();
		if (top == nullptr) return 0.0f;
		subject = top->subject;
		want = 70.0f;
	}
	else
	{
		return 0.0f;
	}

	// A gunman with a blade draws it when the hostile is close and puts it away when it is not.
	if (context.profile.fight.shoots)
	{
		const NpcRecord* record = context.mind.memory.Find(subject, NpcRecordKind::Person);
		if (record == nullptr || melee.drawSwordUnder <= 0.0f) return 0.0f;

		const float limit = drawn ? melee.sheatheOver : melee.drawSwordUnder;
		if (Flat(context.npc.Position, record->position) > limit) return 0.0f;

		want += 1.0f;
	}

	return want;
}

void MeleeSkill::Stop(NpcContext& context)
{
	drawn = false;
	guardUntil = -1.0;
	feintUntil = -1.0;
	mode = "idle";
}

void MeleeSkill::Update(NpcContext& context)
{
	const NpcMeleeTuning& melee = context.profile.melee;
	const NpcFactionTraits& traits = NpcFactionTable::TraitsOf(context.npc.GetFractionTag());
	NpcMind& mind = context.mind;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;
	const double now = context.now;

	NpcOrder order;
	std::string subject;
	const bool ordered = NpcDirector::FindOrder(npc.Id, SituationKind::Combat, order, subject);

	if (ordered == false)
	{
		const NpcConcern* top = mind.TopConcern();
		if (top == nullptr) return;
		subject = top->subject;
	}

	const NpcRecord* record = mind.memory.Find(subject, NpcRecordKind::Person);
	if (record == nullptr) return;

	const bool sees = mind.Sees(subject);
	const vec3 believed = record->position;
	const float distance = Flat(npc.Position, believed);

	intent.weapon = NpcWeaponState::Sword;
	intent.facing = BodyFacing::Point;
	intent.facingPoint = believed;
	intent.hasGaze = true;
	intent.gazePoint = believed;
	intent.glanceAllowed = false;

	mode = "hold";

	// A blow is on: the body runs it (and turns, or does not, as the swing says).
	if (context.body.Melee().Busy())
	{
		mode = MeleePhaseName(context.body.Melee().Phase());
		return;
	}

	// Somebody the NPC no longer sees: to the place it was last seen.
	if (sees == false)
	{
		intent.move = true;
		intent.destination = believed;
		intent.acceptRadius = melee.attackRange;
		intent.gait = NpcGait::Run;
		intent.speed = 0.0f;
		mode = "to the last place";
		return;
	}

	const Player* player = dynamic_cast<const Player*>(Level::Current->FindEntityWithId(subject));
	const bool blocking = player != nullptr && IsBlocking(*player);
	if (blocking == false)
		blockingSince = -1.0;
	else if (blockingSince < 0.0)
		blockingSince = now;

	const bool token = ordered == false || order.role == NpcRole::MeleeAttacker;

	if (token)
	{
		const vec3 toTarget = MathHelper::XZ(believed - npc.Position);
		const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation));
		const float angle = glm::length(toTarget) > 0.05f
			? glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(forward), glm::normalize(toTarget)), -1.0f, 1.0f))) : 0.0f;

		if (distance > melee.attackRange)
		{
			intent.move = true;
			intent.destination = believed;
			intent.acceptRadius = melee.attackRange * 0.6f;
			intent.gait = distance > 6.0f ? NpcGait::Run : NpcGait::Walk;
			intent.speed = distance > 6.0f ? 0.0f : melee.approachSpeed;
			mode = "close in";
		}
		else
		{
			mode = "ready";
		}

		const bool go = ordered == false || order.attackGo;
		const bool inView = player == nullptr || FightSkill::OutsideView(*player, npc.Position, melee.viewAngle) == false;

		if (go && inView && distance <= melee.attackRange + 0.3f && angle <= melee.startAngle)
		{
			const bool turtled = blockingSince >= 0.0 && now - blockingSince >= melee.turtleTime;

			std::string attack = "slash";
			if (turtled && context.body.Melee().Ready("kick", now)) attack = "kick";
			else if (blocking && context.body.Melee().Ready("heavy", now)) attack = "heavy";

			if (context.body.Melee().Ready(attack, now))
			{
				intent.attack = attack;
				intent.attackTarget = subject;
				mode = "attack";
			}
		}

		return;
	}

	// Waiting its turn: on its place of the ring, guarded now and then, a feint when trained.
	vec3 place;
	if (ordered && order.hasDestination)
	{
		place = order.destination;
	}
	else
	{
		vec3 away = MathHelper::XZ(npc.Position - believed);
		away = glm::length(away) > 0.05f ? glm::normalize(away) : vec3(0.0f, 0.0f, 1.0f);
		place = believed + away * (melee.ringMin + melee.ringMax) * 0.5f;
	}

	if (traits.training >= melee.feintMinTraining && now >= nextFeintAt && feintUntil < now)
	{
		feintUntil = now + melee.feintTime;
		nextFeintAt = now + Random(melee.feintInterval) / std::max(0.1f, traits.training * 2.0f);
		context.body.Melee().NoteFeint();
	}

	if (now < feintUntil)
		place += MathHelper::Normalized(MathHelper::XZ(believed - place)) * melee.feintStep;

	if (now >= nextGuardAt && guardUntil < now && distance < melee.ringMax + 1.5f)
	{
		guardUntil = now + Random(melee.guardTime) * (0.5f + traits.training);
		nextGuardAt = guardUntil + Random(melee.guardPause);
	}

	intent.guard = now < guardUntil;

	if (Flat(npc.Position, place) > 0.5f)
	{
		intent.move = true;
		intent.destination = place;
		intent.acceptRadius = 0.4f;
		intent.gait = NpcGait::Walk;
		intent.speed = melee.ringSpeed;
		mode = now < feintUntil ? "feint" : "circle";
	}
	else
	{
		mode = intent.guard ? "guard" : "wait";
	}
}
