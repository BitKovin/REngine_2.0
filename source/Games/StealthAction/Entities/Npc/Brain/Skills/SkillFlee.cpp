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

	// The run straight away from the danger goes on while it is still this far from where it is headed.
	constexpr float BreakOutReach = 0.8f;

	// One that has got away: it started this flight this share of `farStart` away from the danger, or it is this many metres
	// farther from it than where it started. A way that leads back toward the danger counts as no escape within this dot of it.
	constexpr float GotAwayFraction = 0.7f;
	constexpr float GotAwayFarther = 10.0f;
	constexpr float AwayConeDot = 0.6f;

	// Over this share of the way out of the danger's reach the run slows to a jog.
	constexpr float JogOverShare = 0.75f;

	// It looks this far ahead along the way it runs when it is not looking back.
	constexpr float LookAhead = 6.0f;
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
	FleeFrame frame(context, threat, from);

	// What the crowd's flee field says of this NPC (State::None when it is in no Panic situation).
	frame.member = NpcDirector::FindOrder(frame.npc.Id, SituationKind::Panic, frame.shared, frame.sharedSubject);
	frame.state = frame.member ? frame.shared.flee.state : FleeStep::State::None;

	frame.intent.weapon = NpcWeaponState::Held;
	frame.intent.glanceAllowed = false;

	frame.sees = frame.threat != nullptr && frame.context.mind.Sees(frame.threat->subject);
	if (frame.threat != nullptr && startAway < 0.0f)
		startAway = Flat(frame.npc.Position, from);

	if (RunOnAwayFromTheDanger(frame)) return;

	if (RestWhereTheFieldEnds(frame)) return;

	vec3 way = vec3(0.0f);
	bool jog = false;

	if (frame.state == FleeStep::State::Flow)
	{
		if (FollowTheField(frame, way, jog)) return;
	}
	else if (frame.threat != nullptr && Flat(frame.npc.Position, frame.from) < frame.panic.maxRadius)
	{
		if (RunAwayFromTheDanger(frame, way)) return;
	}
	else if (frame.threat == nullptr && frame.context.mind.HerdDirection(frame.now, way))
	{
		// It knows of nothing to run from, only that the others run: it runs with them.
		stuckAt = -1.0;
		mode = "follow the crowd";
	}

	// No way to go: it stands where it is and faces the danger.
	if (glm::length(way) < 0.01f)
	{
		stuckAt = -1.0;
		frame.intent.hasGaze = frame.threat != nullptr;
		frame.intent.gazePoint = frame.from;
		mode = "rest";
		return;
	}

	RunTheWay(frame, way, jog);
}

// Running on, straight away from the danger (steered: it never takes a way round that could lead past it). True when it is doing so.
bool FleeSkill::RunOnAwayFromTheDanger(FleeFrame& frame)
{
	if (frame.now >= breakOutUntil || Flat(frame.npc.Position, breakOutTo) <= BreakOutReach)
	{
		breakOutUntil = -1.0;
		return false;
	}

	frame.intent.steer = true;
	frame.intent.steerDirection = glm::normalize(MathHelper::XZ(breakOutTo - frame.npc.Position));
	frame.intent.gait = NpcGait::Run;
	frame.intent.speed = frame.tuning.fleeSpeed;
	frame.intent.hasGaze = frame.threat != nullptr;
	frame.intent.gazePoint = frame.from;
	mode = "break out";
	return true;
}

// Where the field ends it stands, facing the danger, out of sight if it can be: it moves only when the danger comes (in view, or
// near). True when it is standing there.
bool FleeSkill::RestWhereTheFieldEnds(FleeFrame& frame)
{
	if (frame.state != FleeStep::State::Arrived && frame.state != FleeStep::State::Trapped && frame.state != FleeStep::State::Outside)
		return false;

	stuckAt = -1.0;

	if (frame.threat != nullptr && (frame.sees || Flat(frame.npc.Position, frame.from) < frame.panic.nearRadius) && BreakOut(frame.context, frame.from))
		return true;

	rested = true;
	frame.intent.hasGaze = frame.threat != nullptr;
	frame.intent.gazePoint = frame.from;
	if (frame.threat != nullptr)
		frame.intent.FacePosition(frame.from);
	mode = frame.state == FleeStep::State::Trapped ? "hiding" : "rest";
	return true;
}

// Along the field of the crowd. True when it has stood or run on instead and the frame is settled.
bool FleeSkill::FollowTheField(FleeFrame& frame, vec3& way, bool& jog)
{
	way = frame.shared.flee.direction;

	// One that has got away (it has rested, it started this flight most of `farStart` from him, or it is well farther from him than where it
	// started) goes on only away from him, never back toward him for a better hiding place when the shooting goes on and the field changes:
	// a way that leads back to the shooter is no escape to a frightened person. It stays where it is instead, or runs on straight away from
	// him when he sees it or is near.
	if (HasItGotAway(frame) && frame.threat != nullptr && Flat(frame.npc.Position, frame.from) > 0.5f && glm::dot(way, glm::normalize(MathHelper::XZ(frame.from - frame.npc.Position))) > AwayConeDot)
	{
		stuckAt = -1.0;
		if ((frame.sees || Flat(frame.npc.Position, frame.from) < frame.panic.nearRadius) && BreakOut(frame.context, frame.from))
			return true;
		frame.intent.hasGaze = true;
		frame.intent.gazePoint = frame.from;
		frame.intent.FacePosition(frame.from);
		mode = "rest";
		return true;
	}

	// Not getting anywhere (a crowd in a doorway, a prop in the way): it runs straight away from the danger for a moment.
	if (BreakOutWhenStuck(frame)) return true;

	// The last part of the way, out of the shooter's sight, is a jog.
	jog = frame.sees == false && frame.shared.flee.exposed == false && frame.shared.flee.away > JogOverShare * frame.shared.flee.far;
	mode = jog ? "jog" : "run";

	return false;
}

// One that has got away: it has rested, it started this flight most of `farStart` from the danger, or it is well farther from it than
// where it started.
bool FleeSkill::HasItGotAway(FleeFrame& frame)
{
	return rested || startAway >= GotAwayFraction * frame.panic.farStart || (startAway >= 0.0f && Flat(frame.npc.Position, frame.from) >= startAway + GotAwayFarther);
}

// Not getting anywhere (a crowd in a doorway, a prop in the way): it runs straight away from the danger for a moment. True when it has
// done so and the frame is settled.
bool FleeSkill::BreakOutWhenStuck(FleeFrame& frame)
{
	if (stuckAt < 0.0 || Flat(frame.npc.Position, stuckFrom) > frame.panic.stuckSpeed * frame.panic.stuckTime)
	{
		stuckAt = frame.now;
		stuckFrom = frame.npc.Position;
		return false;
	}

	if (frame.now - stuckAt < frame.panic.stuckTime) return false;

	stuckAt = -1.0;
	return frame.threat != nullptr && BreakOut(frame.context, frame.from);
}

// With no field yet and the danger close by but not on top of it, a civilian that has only just started to run stands and turns to
// it. True when it is standing there. Otherwise `way` is straight away from the danger.
bool FleeSkill::RunAwayFromTheDanger(FleeFrame& frame, vec3& way)
{
	stuckAt = -1.0;

	// The field of the crowd is not solved yet (it takes about `resolveInterval`): rather than dash off the wrong way, at the start of the
	// flight a civilian the danger is not close to stands still and turns to it, and runs away once the startle is over. One that is close
	// runs at once: straight away is the right way there.
	const bool close = Flat(frame.npc.Position, frame.from) < frame.panic.nearRadius;
	if (close == false && frame.now - flightStartedAt < frame.panic.startleTime)
	{
		frame.intent.hasGaze = true;
		frame.intent.gazePoint = frame.from;
		frame.intent.FacePosition(frame.from);
		mode = "startle";
		return true;
	}

	way = MathHelper::XZ(frame.npc.Position - frame.from);
	mode = "run away";

	return false;
}

// Along `way`, at the pace it has earned, and looking back at the danger over its shoulder now and then.
void FleeSkill::RunTheWay(FleeFrame& frame, const vec3& way, bool jog)
{
	frame.intent.steer = true;
	frame.intent.steerDirection = glm::normalize(way);
	frame.intent.gait = NpcGait::Run;
	frame.intent.speed = jog ? frame.pursuit.searchSpeed : frame.tuning.fleeSpeed;

	// Now and then it looks back at the danger over its shoulder (the head only), else ahead.
	if (frame.threat != nullptr && frame.now >= nextGlanceAt)
	{
		glanceUntil = frame.now + frame.panic.glanceTime;
		nextGlanceAt = frame.now + Random(frame.panic.glanceInterval[0], frame.panic.glanceInterval[1]);
	}

	frame.intent.hasGaze = true;
	frame.intent.gazePoint = frame.threat != nullptr && frame.now < glanceUntil ? frame.from : frame.npc.Position + frame.intent.steerDirection * LookAhead;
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
