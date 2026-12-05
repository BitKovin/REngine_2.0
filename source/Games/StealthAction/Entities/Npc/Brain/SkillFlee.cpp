#include "SkillFlee.h"

#include "NpcDodge.h"

#include "../AlarmPoint.h"
#include "../NpcBase.h"
#include "../Director/NpcDirector.h"
#include "../Spatial/PostQuery.h"

#include <Level.hpp>

#include <algorithm>

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}
}

float FleeSkill::Want(const NpcContext& context) const
{
	return (context.mind.Morale() == NpcMorale::Broken && context.mind.Surrendered() == false) || cowering ? 90.0f : 0.0f;
}

void FleeSkill::Start(NpcContext& context)
{
	if (context.profile.morale.panics == false)
		context.mind.Bark("morale_break");
	hasPlace = false;
	plannedAt = -1.0e9;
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

	// Cowering (14.1): down until the danger has been far away for a while.
	if (cowering)
	{
		// The danger is far from where it was last seen, or it has not been seen for the safe time: either way it is not here (a cornered NPC
		// that knows only where the danger was seen last would otherwise cower for good).
		const bool gone = threat == nullptr || Flat(npc.Position, from) >= tuning.cowerReleaseDistance
			|| context.now - threat->lastSeen > NpcPerceptionTuning::Get().fear.safeAfter;
		if (gone)
		{
			if (farSince < 0.0)
				farSince = context.now;
			if (context.now - farSince >= tuning.cowerReleaseTime)
			{
				cowering = false;
				hasPlace = false;
				plannedAt = -1.0e9;

				// Its nerve is back (the fear faded while it was down): there is nothing to run from, and no reason to look for a place that a
				// cornered NPC would not find, which would put it down again.
				if (mind.Morale() != NpcMorale::Broken)
					return;
			}
		}
		else
		{
			farSince = -1.0;
		}

		if (cowering)
		{
			intent.crouch = true;
			intent.glanceAllowed = false;
			intent.hasGaze = threat != nullptr;
			intent.gazePoint = from;
			mode = "cower";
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

	// Nowhere to run: a panicked civilian cowers, a gunman with the hostile about gives up, with nobody about it keeps its head down.
	if (hasPlace == false)
	{
		intent.crouch = true;
		intent.glanceAllowed = false;
		mode = "cower";

		if (tuning.panics)
		{
			cowering = true;
			farSince = -1.0;
		}
		else if (context.now - mind.LastHostileTime() <= tuning.spareAfter)
		{
			mind.SetSurrendered(true);
		}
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

// A civilian's flight (14.1, 25.15): the way the flee field of its Panic situation says (one field for the whole crowd, down to a target
// calculated far from the danger and out of its sight, never past it), then crouched out of sight where it arrives, down where there is no way
// out or where it cannot get on, beyond the reach of the field (far from it all) crouched where it stands, and, with no field yet, straight
// away from the danger. With no danger known (it caught the panic of the others) it runs the way they run.
void FleeSkill::RunFromDanger(NpcContext& context, const NpcRecord* threat, const vec3& from)
{
	const NpcMoraleTuning& tuning = context.profile.morale;
	const NpcPanicTuning& panic = NpcSituationTuning::Get().panic;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	NpcOrder shared;
	std::string sharedSubject;
	const bool member = NpcDirector::FindOrder(npc.Id, SituationKind::Panic, shared, sharedSubject);
	const FleeStep::State state = member ? shared.flee.state : FleeStep::State::None;

	intent.weapon = NpcWeaponState::Held;
	intent.glanceAllowed = false;

	if (state == FleeStep::State::Cornered)
	{
		cowering = true;
		farSince = -1.0;
		intent.crouch = true;
		mode = "cower";
		return;
	}

	if (state == FleeStep::State::Arrived || state == FleeStep::State::Outside)
	{
		stuckAt = -1.0;
		intent.crouch = true;
		intent.hasGaze = threat != nullptr;
		intent.gazePoint = from;
		mode = "hide";
		return;
	}

	vec3 way = vec3(0.0f);

	if (state == FleeStep::State::Flow)
	{
		way = shared.flee.direction;

		// Not getting anywhere (a crowd in a doorway, a prop in the way): it hides where it stands.
		if (stuckAt < 0.0 || Flat(npc.Position, stuckFrom) > panic.stuckSpeed * panic.stuckTime)
		{
			stuckAt = context.now;
			stuckFrom = npc.Position;
		}
		else if (context.now - stuckAt >= panic.stuckTime)
		{
			stuckAt = -1.0;
			cowering = true;
			farSince = -1.0;
			intent.crouch = true;
			mode = "cower";
			return;
		}

		mode = "run";
	}
	else if (threat != nullptr && Flat(npc.Position, from) < panic.maxRadius)
	{
		stuckAt = -1.0;
		way = MathHelper::XZ(npc.Position - from);
		mode = "run away";
	}
	else if (threat == nullptr && context.mind.HerdDirection(context.now, way))
	{
		// It knows of nothing to run from, only that the others run: it runs with them.
		stuckAt = -1.0;
		mode = "follow the crowd";
	}

	if (glm::length(way) < 0.01f)
	{
		stuckAt = -1.0;
		intent.crouch = true;
		mode = "hide";
		return;
	}

	intent.steer = true;
	intent.steerDirection = glm::normalize(way);
	intent.gait = NpcGait::Run;
	intent.speed = tuning.fleeSpeed;
	intent.hasGaze = true;
	intent.gazePoint = npc.Position + intent.steerDirection * 6.0f;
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
