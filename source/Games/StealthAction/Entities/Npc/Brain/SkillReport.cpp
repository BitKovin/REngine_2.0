#include "SkillReport.h"

#include "../NpcBase.h"
#include "../Spatial/PostQuery.h"

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}
}

float ReportSkill::Want(const NpcContext& context) const
{
	const NpcMind& mind = context.mind;

	// Both stand still while a report is told (7); in a fight nobody does.
	if (mind.Talking(context.now) && mind.SeesHostile() == false) return 85.0f;

	if (mind.ReportDue() == false || mind.HasNews(context.now) == false) return 0.0f;

	const NpcRecord* guard = mind.NearestAuthority(context.npc.Position, context.now);
	if (guard == nullptr) return 0.0f;

	if (mind.Morale() != NpcMorale::Broken) return 55.0f;

	// In a panic it runs for safety first; a guard closer than what it fears, and not past it, is safety.
	const NpcRecord* danger = mind.Danger(context.now);
	const bool safer = danger != nullptr && Flat(context.npc.Position, guard->position) < Flat(context.npc.Position, danger->position)
		&& PostQuery::AvoidsPoint(context.npc.Position, danger->position, 4.0f).score(PostCandidate{ -1, guard->position }) > 0.0f;

	return safer ? 91.0f : 0.0f;
}

void ReportSkill::Start(NpcContext& context)
{
	if (context.mind.ReportDue() && context.mind.Talking(context.now) == false)
		context.mind.Bark("witness");
}

void ReportSkill::Update(NpcContext& context)
{
	NpcMind& mind = context.mind;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	intent.glanceAllowed = false;

	if (mind.Talking(context.now) && mind.SeesHostile() == false)
	{
		intent.facing = BodyFacing::Point;
		intent.facingPoint = mind.TalkPoint();
		intent.hasGaze = true;
		intent.gazePoint = mind.TalkPoint();
		intent.weapon = mind.alert >= NpcAlert::Wary ? NpcWeaponState::Held : NpcWeaponState::Holstered;
		mode = "talk";
		return;
	}

	const NpcRecord* guard = mind.NearestAuthority(npc.Position, context.now);
	if (guard == nullptr) return;

	const NpcWitnessTuning& tuning = context.profile.report;
	const vec3 place = guard->position;
	const std::string id = guard->subject;
	const bool inSight = context.now - guard->lastSeen < 1.0;

	intent.hasGaze = true;
	intent.gazePoint = place;

	if (Flat(npc.Position, place) > tuning.arriveRadius)
	{
		intent.move = true;
		intent.destination = place;
		intent.acceptRadius = tuning.arriveRadius;
		intent.gait = NpcGait::Run;
		mode = "run to a guard";
		return;
	}

	// There, and nobody is there: the guard has gone on, and it is not where the NPC saw it last.
	if (inSight == false)
	{
		mind.memory.Forget(id, NpcRecordKind::Ally);
		return;
	}

	intent.facing = BodyFacing::Point;
	intent.facingPoint = place;
	mode = "wait to be heard";
}
