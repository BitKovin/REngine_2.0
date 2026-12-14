#include "SkillRaiseAlarm.h"

#include "../NpcBase.h"
#include "../Combat/CombatCoordinator.h"

#include <cstdio>

float RaiseAlarmSkill::Want(const NpcContext& context) const
{
	NpcOrder order;
	std::string subject;

	if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Combat, order, subject) == false) return 0.0f;

	// The bell is the job, even in sight of the intruder: the others take care of that.
	return order.role == NpcRole::AlarmRunner && order.hasDestination ? 60.0f : 0.0f;
}

void RaiseAlarmSkill::Update(NpcContext& context)
{
	NpcOrder order;
	std::string subject;
	if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Combat, order, subject) == false) return;

	const NpcAlarmTuning& alarm = NpcSituationTuning::Get().alarm;
	const NpcPursuitTuning& pursuit = context.profile.pursuit;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	intent.weapon = NpcWeaponState::Ready;
	intent.hasGaze = true;
	intent.gazePoint = order.look;

	const float distance = glm::length(MathHelper::XZ(npc.Position - order.destination));

	if (ring.ringing == false && distance > alarm.arriveRadius)
	{
		intent.move = true;
		intent.destination = order.destination;
		intent.acceptRadius = alarm.arriveRadius * 0.8f;
		intent.gait = NpcGait::Run;
		intent.speed = pursuit.chaseSpeed;
		return;
	}

	ring.Tick(context, order.look, subject);
}

void BellRinging::Tick(NpcContext& context, const vec3& bell, const std::string& subject)
{
	const NpcAlarmTuning& alarm = NpcSituationTuning::Get().alarm;

	if (ringing == false)
	{
		ringing = true;
		startedAt = context.now;
	}

	// Asked for again while the first moments of the ring last: a bark another voice or the situation kept down is dropped, and
	// this one is worth saying (less than the speaker's own spacing, so it is said once).
	if (context.now - startedAt < 1.2f)
		context.mind.Bark("alarm_raise");

	// At the bell: facing it is the point of the ring.
	context.intent.FacePosition(bell);

	if (rung || context.now - startedAt < alarm.ringTime) return;

	// Ringing: the director rings the bell and tells the area what the ringer knows of the intruder (roughly).
	rung = true;

	if (const NpcRecord* known = context.mind.memory.Find(subject, NpcRecordKind::Person))
		context.mind.RequestAlarm(bell, *known);
}

json BellRinging::Serialize(double now) const
{
	json data;
	data["ringing"] = ringing;
	data["rung"] = rung;
	data["ringAge"] = now - startedAt;
	return data;
}

void BellRinging::Deserialize(const json& data, double now)
{
	ringing = data.value("ringing", false);
	rung = data.value("rung", false);
	startedAt = now - data.value("ringAge", 0.0);
}

json RaiseAlarmSkill::Serialize(double now) const
{
	return ring.Serialize(now);
}

void RaiseAlarmSkill::Deserialize(const json& data, double now)
{
	ring.Deserialize(data, now);
}

std::string RaiseAlarmSkill::Describe(double now) const
{
	char text[96];
	snprintf(text, sizeof(text), "%s", ring.rung ? "rang the bell" : (ring.ringing ? "ringing the bell" : "running to the bell"));
	return text;
}
