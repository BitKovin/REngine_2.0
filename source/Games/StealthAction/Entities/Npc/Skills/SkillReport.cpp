#include "SkillReport.h"

#include "../NpcBase.h"
#include "../Spatial/PostQuery.h"
#include "../Combat/CombatCoordinator.h"
#include "../Combat/NpcSituation.h"
#include "PanicCrowd.h"

#include <algorithm>

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	// A searcher of a hunt keeps searching: what it knows is already in the situation, and hunters bunched round the place he was lost would
	// otherwise stand telling each other for 2 s at a time, the pair of them, until every pair had spoken (25.21).
	bool InHunt(const NpcContext& context)
	{
		NpcOrder order;
		std::string subject;
		if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false) return false;

		const CombatCoordinator* director = CombatCoordinator::Get();
		const SearchSituation* search = director != nullptr ? dynamic_cast<const SearchSituation*>(director->FindSituationOf(context.npc.Id, SituationKind::Search, subject)) : nullptr;
		return search != nullptr && search->Hunting();
	}

	// A guard came to a civilian in a panic where it rests or hides: in its sight now, within `guardComes`, with no hostile in sight (14.2).
	bool GuardCameToIt(const NpcContext& context)
	{
		const NpcMind& mind = context.mind;
		if (mind.SeesHostile()) return false;
		const NpcRecord* guard = mind.NearestAuthority(context.npc.Position, context.now);
		if (guard == nullptr || context.now - guard->lastSeen > 1.0 || Flat(context.npc.Position, guard->position) > context.profile.report.guardComes) return false;
		if (mind.Talking(context.now)) return true;
		if (mind.ReportDue() == false || mind.HasNews(context.now) == false) return false;
		const FleeStep* step = PanicCrowd::StepFor(context.npc.Id);
		if (step == nullptr) return false;
		const FleeStep::State state = step->state;
		return state == FleeStep::State::Arrived || state == FleeStep::State::Trapped || state == FleeStep::State::Outside;
	}
}

// The report that must be told now: a guard that came to a panicking NPC, or a report being told face to face.
bool ReportSkill::Urgent(const NpcContext& context) const
{
	const NpcMind& mind = context.mind;

	if (InHunt(context)) return false;

	// A civilian in a panic runs from the danger and tells nobody: it reports once it has calmed down (14.2, 25.22). Flee owns it until then.
	// The one exception is a guard that comes to it where it rests or hides: it tells that guard without going anywhere.
	if (mind.Panicking()) return GuardCameToIt(context);

	// Both stand still while a report is told (7); in a fight nobody does.
	if (mind.Talking(context.now) && mind.SeesHostile() == false) return true;

	// The standing report is not urgent; the frightened one was answered above.
	return false;
}

bool ReportSkill::Wants(const NpcContext& context) const
{
	const NpcMind& mind = context.mind;

	if (InHunt(context)) return false;

	// A civilian in a panic runs from the danger and tells nobody: it reports once it has calmed down (14.2, 25.22). Flee owns it until then.
	// The one exception is a guard that comes to it where it rests or hides: it tells that guard without going anywhere.
	if (mind.Panicking()) return GuardCameToIt(context);

	// Both stand still while a report is told (7); in a fight nobody does.
	// A frightened one that has got to a guard stays to tell it: what it has to tell is what it ran for.
	if (mind.Talking(context.now) && mind.SeesHostile() == false) return true;

	if (mind.ReportDue() == false || mind.HasNews(context.now) == false) return false;

	const NpcRecord* guard = mind.NearestAuthority(context.npc.Position, context.now);
	if (guard == nullptr) return false;

	return SafeToReport(context, *guard);
}

// It never goes toward the danger to report (14.2, 25.15). It goes once it is safe (far from the danger and out of its sight for a while), when a
// guard is close enough to come to it, or when the guard is on the way it runs anyway (not nearer the danger, and the straight way to it keeps
// clear of it). What it keeps away from is the danger it knows of, or the culprit of what it saw; a body does not hurt anybody.
bool ReportSkill::SafeToReport(const NpcContext& context, const NpcRecord& guard)
{
	const NpcRecord* danger = context.mind.ReportDanger(context.now);
	if (danger == nullptr) return true;

	const NpcWitnessTuning& tuning = context.profile.report;
	const vec3& position = context.npc.Position;

	const float fromDanger = Flat(position, danger->position);
	const float guardFromDanger = Flat(guard.position, danger->position);
	const float toGuard = Flat(position, guard.position);

	if (toGuard <= tuning.guardComes) return true;

	const bool awayFromIt = guardFromDanger >= std::min(fromDanger, tuning.safeDistance);
	const bool safe = fromDanger >= tuning.safeDistance && context.now - danger->lastSeen >= tuning.safeSightTime;
	const bool onTheWay = toGuard <= tuning.routeReach && guardFromDanger >= fromDanger
		&& PostQuery::AvoidsPoint(position, danger->position, tuning.routeAvoid).score(PostCandidate{ -1, guard.position }) > 0.0f;

	return awayFromIt && (safe || onTheWay);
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
		intent.FacePosition(mind.TalkPoint());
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

	intent.FacePosition(place);
	mode = "wait to be heard";
}
