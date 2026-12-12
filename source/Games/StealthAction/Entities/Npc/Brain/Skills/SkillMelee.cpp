#include "SkillMelee.h"

#include "SkillFight.h"

#include "../../NpcBase.h"
#include "../../Director/NpcDirector.h"
#include "../../../Player/Player.hpp"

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

	// Closing in: the target is walked to within this share of the attack range, and run to within this many metres of it.
	constexpr float CloseInShare = 0.6f;
	constexpr float RunCloseInOver = 6.0f;

	// The blade reaches this much past the attack range, and a guard is held while the target is within this much past the ring.
	constexpr float AttackReach = 0.3f;
	constexpr float GuardReach = 1.5f;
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
	MeleeFrame frame(context);
	if (BeginFrame(frame) == false) return;

	PoseForTheTarget(frame);

	// A blow is on: the body runs it (and turns, or does not, as the swing says).
	if (context.body.Melee().Busy())
	{
		mode = MeleePhaseName(context.body.Melee().Phase());
		return;
	}

	if (frame.sees == false)
	{
		WalkToTheLastPlace(frame);
		return;
	}

	NoteBlocking(frame);

	// Only the one the situation gave the token swings; the rest of the ring waits its turn.
	const bool token = frame.ordered == false || frame.order.role == NpcRole::MeleeAttacker;

	if (token)
		FightWithTheBlade(frame);
	else
		WaitForItsTurn(frame);
}

// What this frame works from: the order the Combat situation gave, the subject it is about and what is known of it. False when there
// is nothing to fight about: no order and no concern, or no record of the subject.
bool MeleeSkill::BeginFrame(MeleeFrame& frame)
{
	frame.ordered = NpcDirector::FindOrder(frame.npc.Id, SituationKind::Combat, frame.order, frame.subject);

	if (frame.ordered == false)
	{
		const NpcConcern* top = frame.context.mind.TopConcern();
		if (top == nullptr) return false;
		frame.subject = top->subject;
	}

	const NpcRecord* record = frame.context.mind.memory.Find(frame.subject, NpcRecordKind::Person);
	if (record == nullptr) return false;

	frame.sees = frame.context.mind.Sees(frame.subject);
	frame.believed = record->position;
	frame.distance = Flat(frame.npc.Position, frame.believed);

	return true;
}

// The blade is out and the body is set on the subject: it faces it and looks at where it is taken to be.
void MeleeSkill::PoseForTheTarget(MeleeFrame& frame)
{
	BodyIntent& intent = frame.intent;

	intent.weapon = NpcWeaponState::Sword;
	if (frame.sees)
		intent.FaceEntity(frame.subject);
	intent.hasGaze = true;
	intent.gazePoint = frame.believed;
	intent.glanceAllowed = false;

	mode = "hold";
}

// Somebody the NPC no longer sees: to the place it was last seen.
void MeleeSkill::WalkToTheLastPlace(MeleeFrame& frame)
{
	BodyIntent& intent = frame.intent;

	intent.move = true;
	intent.destination = frame.believed;
	intent.acceptRadius = frame.melee.attackRange;
	intent.gait = NpcGait::Run;
	intent.speed = 0.0f;
	mode = "to the last place";
}

// Whether the target is hiding behind a shield, and since when it has been. The player itself is kept for the swing's view rule.
void MeleeSkill::NoteBlocking(MeleeFrame& frame)
{
	frame.player = dynamic_cast<const Player*>(Level::Current->FindEntityWithId(frame.subject));
	frame.blocking = frame.player != nullptr && IsBlocking(*frame.player);

	if (frame.blocking == false)
		blockingSince = -1.0;
	else if (blockingSince < 0.0)
		blockingSince = frame.now;
}

// The one with the token: it closes in when it is too far, and swings when the target is in view, within reach and in the arc.
void MeleeSkill::FightWithTheBlade(MeleeFrame& frame)
{
	BodyIntent& intent = frame.intent;
	const NpcMeleeTuning& melee = frame.melee;

	const vec3 toTarget = MathHelper::XZ(frame.believed - frame.npc.Position);
	const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(frame.npc.mesh->Rotation));
	const float angle = glm::length(toTarget) > 0.05f
		? glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(forward), glm::normalize(toTarget)), -1.0f, 1.0f))) : 0.0f;

	if (frame.distance > melee.attackRange)
	{
		intent.move = true;
		intent.destination = frame.believed;
		intent.acceptRadius = melee.attackRange * CloseInShare;
		intent.gait = frame.distance > RunCloseInOver ? NpcGait::Run : NpcGait::Walk;
		intent.speed = frame.distance > RunCloseInOver ? 0.0f : melee.approachSpeed;
		mode = "close in";
	}
	else
	{
		mode = "ready";
	}

	const bool go = frame.ordered == false || frame.order.attackGo;
	const bool inReach = frame.distance <= melee.attackRange + AttackReach;
	const bool inView = frame.player == nullptr || FightSkill::OutsideView(*frame.player, frame.npc.Position, melee.viewAngle) == false;

	// A blade in reach swings even when the player is not looking at it (17.8): the situation says so (attackUnseen), or there is no order
	// at all and the blade is within reach. Otherwise the view rule stays.
	const bool outOfView = frame.order.attackUnseen || (frame.ordered == false && inReach);

	if (go && (inView || outOfView) && inReach && angle <= melee.startAngle)
	{
		const bool turtled = blockingSince >= 0.0 && frame.now - blockingSince >= melee.turtleTime;

		std::string attack = "slash";
		if (turtled && frame.context.body.Melee().Ready("kick", frame.now)) attack = "kick";
		else if (frame.blocking && frame.context.body.Melee().Ready("heavy", frame.now)) attack = "heavy";

		if (frame.context.body.Melee().Ready(attack, frame.now))
		{
			intent.attack = attack;
			intent.attackTarget = frame.subject;
			mode = "attack";
		}
	}
}

// Waiting its turn: on its place of the ring, guarded now and then, a feint when trained.
void MeleeSkill::WaitForItsTurn(MeleeFrame& frame)
{
	BodyIntent& intent = frame.intent;
	const NpcMeleeTuning& melee = frame.melee;
	const NpcFactionTraits& traits = frame.traits;
	const double now = frame.now;

	vec3 place;
	if (frame.ordered && frame.order.hasDestination)
	{
		place = frame.order.destination;
	}
	else
	{
		vec3 away = MathHelper::XZ(frame.npc.Position - frame.believed);
		away = glm::length(away) > 0.05f ? glm::normalize(away) : vec3(0.0f, 0.0f, 1.0f);
		place = frame.believed + away * (melee.ringMin + melee.ringMax) * 0.5f;
	}

	if (traits.training >= melee.feintMinTraining && now >= nextFeintAt && feintUntil < now)
	{
		feintUntil = now + melee.feintTime;
		nextFeintAt = now + Random(melee.feintInterval) / std::max(0.1f, traits.training * 2.0f);
		frame.context.body.Melee().NoteFeint();
	}

	if (now < feintUntil)
		place += MathHelper::Normalized(MathHelper::XZ(frame.believed - place)) * melee.feintStep;

	if (now >= nextGuardAt && guardUntil < now && frame.distance < melee.ringMax + GuardReach)
	{
		guardUntil = now + Random(melee.guardTime) * (0.5f + traits.training);
		nextGuardAt = guardUntil + Random(melee.guardPause);
	}

	intent.guard = now < guardUntil;

	if (Flat(frame.npc.Position, place) > 0.5f)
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
