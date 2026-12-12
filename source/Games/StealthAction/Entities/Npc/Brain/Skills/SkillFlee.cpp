#include "SkillFlee.h"

#include "../Body/NpcDodge.h"

#include "../../AlarmPoint.h"
#include "../../NpcBase.h"
#include "../../Director/NpcDirector.h"
#include "../../Spatial/PostQuery.h"

#include <Level.hpp>
#include <RandomHelper.h>

#include <algorithm>

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	float Random(float min, float max)
	{
		return min + (max - min) * RandomHelper::RandomFloat();
	}
}

float FleeSkill::Want(const NpcContext& context) const
{
	return context.mind.Morale() == NpcMorale::Broken && context.mind.Surrendered() == false ? 90.0f : 0.0f;
}

void FleeSkill::Start(NpcContext& context)
{
	const NpcPanicTuning& panic = NpcSituationTuning::Get().panic;

	if (context.profile.morale.panics == false)
		context.mind.Bark("morale_break");
	hasPlace = false;
	plannedAt = -1.0e9;
	breakOutUntil = -1.0;
	flightStartedAt = context.now;
	rested = false;
	startAway = -1.0f;
	nextGlanceAt = context.now + Random(panic.glanceInterval[0], panic.glanceInterval[1]);
	glanceUntil = -1.0;
}

// The place to run to: an alarm point nobody has rung within reach (for a guard that rings alarms), else a floor point out of
// the hostile's sight and far from it, not behind it, near the runner. False when there is none.
bool FleeSkill::Plan(NpcContext& context, const vec3& threat)
{
	const NpcMoraleTuning& tuning = context.profile.morale;
	const NpcAlarmTuning& alarm = NpcSituationTuning::Get().alarm;
	const NpcBase& npc = context.npc;
	const NpcDirector* director = NpcDirector::Get();

	plannedAt = context.now;

	if (context.profile.alarmRunner && director != nullptr)
	{
		const AlarmPoint* best = nullptr;
		float bestDistance = alarm.maxRunDistance;

		for (const AlarmPoint* point : AlarmPoint::All())
		{
			// Not through the hostile: a bell on its side of the room is no way out.
			const float distance = Flat(npc.Position, point->Position);
			if (distance < bestDistance && director->AlarmActive(*point, context.now) == false
				&& Flat(point->Position, threat) > Flat(npc.Position, threat))
			{
				bestDistance = distance;
				best = point;
			}
		}

		if (best != nullptr)
		{
			atBell = true;
			bell = best->Position;
			place = best->StandingPlace();
			return true;
		}
	}

	atBell = false;

	const std::vector<int> cells = PostQuery::CellsAround(npc.Position, tuning.fleeSearch, 2.5f);

	return PostQuery::Find(cells, PostQuery::FleeSelector(npc.Position, threat, tuning.fleeMinDistance), place);
}

void FleeSkill::Update(NpcContext& context)
{
	const NpcMoraleTuning& tuning = context.profile.morale;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;
	NpcMind& mind = context.mind;

	const NpcRecord* threat = mind.Danger(context.now);
	const vec3 from = threat != nullptr ? threat->position : npc.Position + MathHelper::GetForwardVector(npc.mesh->Rotation);

	// Cornered, or a hostile close by with a gun on it: it gives up (17.10).
	if (threat != nullptr)
	{
		const bool aimedAt = Flat(npc.Position, threat->position) <= tuning.aimedDistance && mind.Sees(threat->subject)
			&& NpcDodge::AimsAt(Level::Current->FindEntityWithId(threat->subject), npc.Position, tuning.aimedDistance + 1.0f, tuning.aimedCone);

		if (aimedAt)
		{
			mind.SetSurrendered(true);
			return;
		}
	}

	if (tuning.panics)
	{
		RunFromDanger(context, threat, from);
		return;
	}

	const bool lost = hasPlace && atBell == false && context.now - plannedAt > 1.5 && Flat(npc.Position, place) > 1.0f && Flat(place, from) < tuning.fleeMinDistance * 0.5f;
	if ((hasPlace == false && context.now - plannedAt > 1.0) || lost)
		hasPlace = Plan(context, from);

	// Nowhere to run: a gunman with the hostile about gives up, with nobody about it keeps its head down.
	if (hasPlace == false)
	{
		intent.crouch = true;
		intent.glanceAllowed = false;
		mode = "cower";

		if (context.now - mind.LastHostileTime() <= tuning.spareAfter)
			mind.SetSurrendered(true);
		return;
	}

	intent.weapon = NpcWeaponState::Held;
	intent.hasGaze = true;
	intent.gazePoint = place;
	intent.glanceAllowed = false;

	const float distance = Flat(npc.Position, place);
	const NpcAlarmTuning& alarm = NpcSituationTuning::Get().alarm;

	if (atBell && distance <= alarm.arriveRadius)
	{
		mode = "ring the bell";
		ring.Tick(context, bell, threat != nullptr ? threat->subject : std::string());
		return;
	}

	if (distance > 0.8f)
	{
		intent.move = true;
		intent.destination = place;
		intent.acceptRadius = 0.6f;
		intent.gait = NpcGait::Run;
		intent.speed = tuning.fleeSpeed;
		mode = atBell ? "run to the bell" : "run";
	}
	else
	{
		mode = "hide";
		intent.crouch = true;
	}
}

// Where a standing civilian goes when the danger is on it (in its sight, or near): straight away from it for a few seconds. False when there is no
// ground to go to.
bool FleeSkill::BreakOut(NpcContext& context, const vec3& from)
{
	const NpcPanicTuning& panic = NpcSituationTuning::Get().panic;

	vec3 ground;
	if (PostQuery::GroundAway(context.npc.Position, from, panic.breakOutStep, ground) == false) return false;

	breakOutTo = ground;
	breakOutUntil = context.now + panic.breakOutTime;
	return true;
}

// A civilian's flight (14.1, 25.22): a crowd in a panic. It runs the way the flee field of its Panic situation says (one field for the whole crowd:
// away from the danger, out of its sight, never past it), slows to a jog over the last part when the shooter cannot see it, and glances back now and
// then. It stands where the field ends, facing the danger: "rest" far away, "hiding" where it could not get away. It never crouches. When the
// shooter comes into its sight or close, or it cannot get on, it runs on straight away from it for a few seconds and takes the field again. With no
// field yet it stands still and turns to the danger for a moment, then runs straight away from it; with no danger known (it caught the panic of
// the others) it runs the way they run.
void FleeSkill::RunFromDanger(NpcContext& context, const NpcRecord* threat, const vec3& from)
{
	const NpcMoraleTuning& tuning = context.profile.morale;
	const NpcPursuitTuning& pursuit = context.profile.pursuit;
	const NpcPanicTuning& panic = NpcSituationTuning::Get().panic;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;
	const double now = context.now;

	NpcOrder shared;
	std::string sharedSubject;
	const bool member = NpcDirector::FindOrder(npc.Id, SituationKind::Panic, shared, sharedSubject);
	const FleeStep::State state = member ? shared.flee.state : FleeStep::State::None;

	intent.weapon = NpcWeaponState::Held;
	intent.glanceAllowed = false;

	const bool sees = threat != nullptr && context.mind.Sees(threat->subject);
	if (threat != nullptr && startAway < 0.0f)
		startAway = Flat(npc.Position, from);

	// Running on, straight away from it (steered: it never takes a way round that could lead past it).
	if (now < breakOutUntil && Flat(npc.Position, breakOutTo) > 0.8f)
	{
		intent.steer = true;
		intent.steerDirection = glm::normalize(MathHelper::XZ(breakOutTo - npc.Position));
		intent.gait = NpcGait::Run;
		intent.speed = tuning.fleeSpeed;
		intent.hasGaze = threat != nullptr;
		intent.gazePoint = from;
		mode = "break out";
		return;
	}
	breakOutUntil = -1.0;

	// Where the field ends it stands, facing the danger, out of sight if it can be: it moves only when the danger comes (in view, or near).
	if (state == FleeStep::State::Arrived || state == FleeStep::State::Trapped || state == FleeStep::State::Outside)
	{
		stuckAt = -1.0;

		if (threat != nullptr && (sees || Flat(npc.Position, from) < panic.nearRadius) && BreakOut(context, from))
			return;

		rested = true;
		intent.hasGaze = threat != nullptr;
		intent.gazePoint = from;
		if (threat != nullptr)
			intent.FacePosition(from);
		mode = state == FleeStep::State::Trapped ? "hiding" : "rest";
		return;
	}

	vec3 way = vec3(0.0f);
	bool jog = false;

	if (state == FleeStep::State::Flow)
	{
		way = shared.flee.direction;

		// One that has got away (it has rested, it started this flight most of `farStart` from him, or it is well farther from him than where it
		// started) goes on only away from him, never back
		// toward him for a better hiding place when the shooting goes on and the field changes: a way that leads back to the shooter is no escape
		// to a frightened person. It stays where it is instead, or runs on straight away from him when he sees it or is near.
		const bool gotAway = rested || startAway >= 0.7f * panic.farStart || (startAway >= 0.0f && Flat(npc.Position, from) >= startAway + 10.0f);
		if (gotAway && threat != nullptr && Flat(npc.Position, from) > 0.5f && glm::dot(way, glm::normalize(MathHelper::XZ(from - npc.Position))) > 0.6f)
		{
			stuckAt = -1.0;
			if ((sees || Flat(npc.Position, from) < panic.nearRadius) && BreakOut(context, from))
				return;
			intent.hasGaze = true;
			intent.gazePoint = from;
			intent.FacePosition(from);
			mode = "rest";
			return;
		}

		// Not getting anywhere (a crowd in a doorway, a prop in the way): it runs straight away from the danger for a moment.
		if (stuckAt < 0.0 || Flat(npc.Position, stuckFrom) > panic.stuckSpeed * panic.stuckTime)
		{
			stuckAt = now;
			stuckFrom = npc.Position;
		}
		else if (now - stuckAt >= panic.stuckTime)
		{
			stuckAt = -1.0;
			if (threat != nullptr && BreakOut(context, from))
				return;
		}

		// The last part of the way, out of the shooter's sight, is a jog.
		jog = sees == false && shared.flee.exposed == false && shared.flee.away > 0.75f * shared.flee.far;
		mode = jog ? "jog" : "run";
	}
	else if (threat != nullptr && Flat(npc.Position, from) < panic.maxRadius)
	{
		stuckAt = -1.0;

		// The field of the crowd is not solved yet (it takes about `resolveInterval`): rather than dash off the wrong way, at the start of the
		// flight a civilian the danger is not close to stands still and turns to it, and runs away once the startle is over. One that is close
		// runs at once: straight away is the right way there.
		const bool close = Flat(npc.Position, from) < panic.nearRadius;
		if (close == false && now - flightStartedAt < panic.startleTime)
		{
			intent.hasGaze = true;
			intent.gazePoint = from;
			intent.FacePosition(from);
			mode = "startle";
			return;
		}

		way = MathHelper::XZ(npc.Position - from);
		mode = "run away";
	}
	else if (threat == nullptr && context.mind.HerdDirection(now, way))
	{
		// It knows of nothing to run from, only that the others run: it runs with them.
		stuckAt = -1.0;
		mode = "follow the crowd";
	}

	if (glm::length(way) < 0.01f)
	{
		stuckAt = -1.0;
		intent.hasGaze = threat != nullptr;
		intent.gazePoint = from;
		mode = "rest";
		return;
	}

	intent.steer = true;
	intent.steerDirection = glm::normalize(way);
	intent.gait = NpcGait::Run;
	intent.speed = jog ? pursuit.searchSpeed : tuning.fleeSpeed;

	// Now and then it looks back at the danger over its shoulder (the head only), else ahead.
	if (threat != nullptr && now >= nextGlanceAt)
	{
		glanceUntil = now + panic.glanceTime;
		nextGlanceAt = now + Random(panic.glanceInterval[0], panic.glanceInterval[1]);
	}

	intent.hasGaze = true;
	intent.gazePoint = threat != nullptr && now < glanceUntil ? from : npc.Position + intent.steerDirection * 6.0f;
}

float SurrenderSkill::Want(const NpcContext& context) const
{
	return context.mind.Morale() == NpcMorale::Broken && context.mind.Surrendered() ? 90.0f : 0.0f;
}

void SurrenderSkill::Update(NpcContext& context)
{
	BodyIntent& intent = context.intent;
	const NpcRecord* threat = context.mind.Danger(context.now);

	if (context.now - lastBark > 4.0)
	{
		context.mind.Bark("surrender");
		lastBark = context.now;
	}

	// Weapon down, hands up, eyes on the one it gave up to.
	intent.weapon = NpcWeaponState::Holstered;
	intent.scared = true;
	intent.glanceAllowed = false;

	if (threat != nullptr)
	{
		if (context.mind.Sees(threat->subject))
			intent.FaceEntity(threat->subject);
		intent.hasGaze = true;
		intent.gazePoint = threat->position;
	}
}
