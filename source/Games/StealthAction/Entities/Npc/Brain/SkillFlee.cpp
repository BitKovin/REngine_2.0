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

	// The place the Panic situation gave it, so that the ones who run from the same danger do not all run to one place.
	NpcOrder shared;
	std::string sharedSubject;
	if (NpcDirector::FindOrder(npc.Id, SituationKind::Panic, shared, sharedSubject) && shared.hasDestination)
	{
		hasPlace = true;
		atBell = false;
		place = shared.destination;
	}
	else
	{
		const bool lost = hasPlace && atBell == false && context.now - plannedAt > 1.5 && Flat(npc.Position, place) > 1.0f && Flat(place, from) < tuning.fleeMinDistance * 0.5f;
		if ((hasPlace == false && context.now - plannedAt > 1.0) || lost)
			hasPlace = Plan(context, from);
	}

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
		intent.facing = BodyFacing::Point;
		intent.facingPoint = threat->position;
		intent.hasGaze = true;
		intent.gazePoint = threat->position;
	}
}
