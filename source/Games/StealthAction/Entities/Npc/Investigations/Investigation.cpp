#include "Investigation.h"

#include "../NpcBase.h"
#include "../Spatial/SearchMap.h"

#include <Physics.h>

#include <cmath>
#include <cstdio>

namespace
{
	float FlatDistance(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	bool ClearView(const vec3& from, const vec3& to)
	{
		return Physics::LineTrace(from, to, BodyType::World).hasHit == false;
	}
}

void Investigation::Start(InvestigationReason startReason, const vec3& place, const std::string& subject, double newsTime, double now)
{
	reason = startReason;
	target = place;
	plannedPoint = place;
	causer = subject;
	news = newsTime;
	phase = Phase::Orient;
	startedAt = now;
	phaseStartedAt = now;
	barked = false;
}

void Investigation::Retarget(const vec3& place, double newsTime)
{
	target = place;
	news = std::max(news, newsTime);
}

void Investigation::EnterPhase(NpcContext& context, Phase next)
{
	phase = next;
	phaseStartedAt = context.now;

	if (next == Phase::Approach)
	{
		plannedPoint = target;
		noticedEye = context.body.EyePosition();
	}

	if (next == Phase::LookAround)
	{
		lookBase = LookDirection(context);
		sweeping = false;
	}
}

// Where the head sweeps round: toward the cells near the place that its eyes could not see when it set off (the way the target could
// have gone, round the corner it peeked from, 11.4), else toward the place.
vec3 Investigation::LookDirection(NpcContext& context) const
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;
	const vec3 eye = context.body.EyePosition();

	SearchMap map;
	if (map.SeedRadius(target, context.profile.investigate.lookReach, search))
	{
		// The cell nearest to the place that was out of sight then: the way the target could have gone.
		int nearest = -1;
		for (int cell = 0; cell < map.Count(); ++cell)
		{
			if (ClearView(noticedEye, map.Floor(cell) + vec3(0.0f, search.clearHeight, 0.0f))) continue;

			if (nearest < 0 || FlatDistance(map.Floor(cell), target) < FlatDistance(map.Floor(nearest), target))
				nearest = cell;
		}

		if (nearest >= 0)
		{
			const vec3 toGaze = MathHelper::XZ(map.Floor(nearest) - eye);
			if (glm::length(toGaze) > 0.1f)
				return glm::normalize(toGaze);
		}
	}

	const vec3 toPoint = MathHelper::XZ(target - context.npc.Position);
	return glm::length(toPoint) > 0.1f
		? glm::normalize(toPoint)
		: MathHelper::XZ(MathHelper::GetForwardVector(context.npc.mesh->Rotation));
}

bool Investigation::Update(NpcContext& context)
{
	const NpcInvestigateTuning& tuning = context.profile.investigate;
	BodyIntent& intent = context.intent;

	if (barked == false)
	{
		context.mind.Bark("investigate_start");
		barked = true;
	}

	if (context.now - startedAt > tuning.giveUpAfter)
		return false;

	intent.hasGaze = true;
	intent.gazePoint = target;
	intent.weapon = NpcWeaponState::Held;

	switch (phase)
	{
	case Phase::Orient:
		if (context.now - phaseStartedAt >= tuning.reactionTime)
			EnterPhase(context, Phase::Approach);
		break;

	case Phase::Approach:
	{
		// News of somewhere else: the eyes it sets off with are the ones it has now.
		if (FlatDistance(target, plannedPoint) > tuning.retargetDistance)
			EnterPhase(context, Phase::Approach);

		intent.move = true;
		intent.destination = target;
		// The path follower measures against the navigation mesh point nearest to the goal and with positions that are a path query old, so
		// it is only asked for a tight acceptance (a goal off the mesh ends the walk at the mesh's edge); "close enough" is this frame's own
		// distance to the place itself.
		intent.acceptRadius = 0.3f;
		intent.speed = tuning.speed;

		if (context.body.Arrived() || FlatDistance(context.npc.Position, target) <= tuning.arriveRadius)
			EnterPhase(context, Phase::LookAround);
		break;
	}

	case Phase::LookAround:
	{
		// With its detection of the one it came for at yellow or more it looks at him and does not look round; it begins to look round
		// only while that detection is below notice, and goes on with it once begun.
		const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
		const float detection = context.mind.MeterValue(causer);
		if (detection >= meter.suspect)
			sweeping = false;
		else if (sweeping == false && detection < meter.notice)
			sweeping = true;

		if (sweeping == false)
		{
			phaseStartedAt = context.now;
			break;
		}

		const float progress = static_cast<float>((context.now - phaseStartedAt) / tuning.lookAroundTime);
		intent.gazePoint = SweepGazePoint(context.body, lookBase, std::sin(progress * glm::two_pi<float>()) * tuning.lookAroundYaw);

		if (progress >= 1.0f)
		{
			context.mind.Bark("investigate_clear");
			return false;
		}
		break;
	}
	}

	return true;
}

json Investigation::Serialize(double now) const
{
	json data;
	data["reason"] = static_cast<int>(reason);
	data["target"] = target;
	data["causer"] = causer;
	data["newsAge"] = now - news;
	data["phase"] = static_cast<int>(phase);
	data["startedAge"] = now - startedAt;
	data["phaseAge"] = now - phaseStartedAt;
	data["plannedPoint"] = plannedPoint;
	data["lookBase"] = lookBase;
	data["noticedEye"] = noticedEye;
	data["barked"] = barked;
	return data;
}

void Investigation::Deserialize(const json& data, double now)
{
	reason = static_cast<InvestigationReason>(data.value("reason", 0));
	target = data.value("target", vec3());
	causer = data.value("causer", std::string());
	news = now - data.value("newsAge", 0.0);
	phase = static_cast<Phase>(data.value("phase", 0));
	startedAt = now - data.value("startedAge", 0.0);
	phaseStartedAt = now - data.value("phaseAge", 0.0);
	plannedPoint = data.value("plannedPoint", vec3());
	lookBase = data.value("lookBase", vec3(0.0f, 0.0f, 1.0f));
	noticedEye = data.value("noticedEye", vec3());
	barked = data.value("barked", false);
}

std::string Investigation::Describe(double now) const
{
	const char* phaseName = phase == Phase::Orient ? "orient" : (phase == Phase::Approach ? "approach" : "look around");
	char text[160];
	snprintf(text, sizeof(text), "%s (%s) of %s, %.1fs", phaseName, InvestigationReasonName(reason), causer.c_str(), now - startedAt);
	return text;
}
