#include "SkillChase.h"

#include "../NpcBase.h"
#include "../Combat/CombatCoordinator.h"

#include <cmath>
#include <cstdio>

void ChaseSkill::Reset()
{
	phase = Phase::Run;
	reported = false;
	look.Reset();
}

float ChaseSkill::Want(const NpcContext& context) const
{
	NpcOrder order;
	std::string subject;

	if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false || order.role != NpcRole::Chaser || order.hasDestination == false)
		return 0.0f;

	// In sight of it the NPC fights instead of running after news.
	return context.mind.SeesHostile() ? 0.0f : 50.0f;
}

void ChaseSkill::Update(NpcContext& context)
{
	NpcOrder order;
	std::string subject;
	if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false) return;

	const NpcPursuitTuning& tuning = context.profile.pursuit;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	intent.weapon = NpcWeaponState::Ready;

	const float distance = glm::length(MathHelper::XZ(npc.Position - order.destination));

	// News that moved the chase on (the flood has ended, a new sighting) sends it running again.
	if (phase == Phase::Look && distance > tuning.arriveRadius * 2.0f)
		Reset();

	if (phase == Phase::Run)
	{
		intent.move = true;
		intent.destination = order.destination;
		intent.acceptRadius = tuning.arriveRadius;
		intent.gait = NpcGait::Run;
		intent.speed = tuning.chaseSpeed;

		if (context.body.Arrived() || distance <= tuning.arriveRadius + 0.3f)
		{
			phase = Phase::Look;
			lookStartedAt = context.now;
			look.Begin(context, nullptr, tuning.chaseLookTime);
		}
		return;
	}

	// Nothing here: a look round, then the situation hears about it.
	intent.hasGaze = true;
	intent.gazePoint = look.Gaze(context);

	if (look.Done(context.now) && reported == false)
	{
		reported = true;
		context.mind.Request(NpcRequestType::Progress, SituationKind::Search, subject, NpcProgress::ChaseArrived);
		context.mind.Bark("give_up");
	}
}

json ChaseSkill::Serialize(double now) const
{
	json data;
	data["phase"] = static_cast<int>(phase);
	data["lookAge"] = now - lookStartedAt;
	data["reported"] = reported;
	return data;
}

void ChaseSkill::Deserialize(const json& data, double now)
{
	phase = static_cast<Phase>(data.value("phase", 0));
	lookStartedAt = now - data.value("lookAge", 0.0);
	reported = data.value("reported", false);

	// A look that was going on starts over with the directions chosen again.
	look.Reset();
	if (phase == Phase::Look)
		phase = Phase::Run;
}

std::string ChaseSkill::Describe(double now) const
{
	char text[96];
	snprintf(text, sizeof(text), "%s", phase == Phase::Run ? "running to the end of the chase" : "looking round at the end of the chase");
	return text;
}
