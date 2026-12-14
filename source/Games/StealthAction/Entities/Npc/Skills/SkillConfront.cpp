#include "SkillConfront.h"

#include "../AreaZone.h"
#include "../NpcBase.h"
#include "../Combat/CombatCoordinator.h"

#include <Navigation/NavGrid.h>

#include <algorithm>
#include <cstdio>

namespace
{
	float FlatDistance(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	// The stranger can be out of sight this long (a corner) before the warning is not kept any more.
	constexpr double LostAfter = 3.0;

	// Where it saw the stranger and there is nobody there any more: nothing left to speak to.
	constexpr float WhereSeenReach = 1.5f;

	// While it warns it keeps the stranger at the distance the profile says: it walks while it is farther off than this, and counts
	// as keeping it within this much of where it means to stand.
	constexpr float KeepOffDistance = 0.8f;
	constexpr float KeepOffRadius = 0.6f;

	// The matter is for the investigator of its investigate situation only.
	bool IsInvestigator(const NpcContext& context, const std::string& subject)
	{
		NpcOrder order;
		std::string orderSubject;
		return CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Investigate, order, orderSubject) && orderSubject == subject && order.role == NpcRole::Investigator;
	}

	vec3 OnGrid(const vec3& point)
	{
		if (NavGrid::IsReady())
		{
			const int cell = NavGrid::FindCell(point, 3.0f);
			if (cell >= 0)
				return NavGrid::GetCell(cell).floor;
		}
		return point;
	}
}

float ConfrontSkill::Want(const NpcContext& context) const
{
	if (context.profile.confront.enabled == false) return 0.0f;

	const NpcConcern* concern = context.mind.TopConcern();
	if (concern != nullptr && concern->type == NpcConcernType::Confront)
		return IsInvestigator(context, concern->subject) ? 45.0f : 0.0f;

	// Warned, and the matter went with the trespass (he left, or put the weapon away): it stays to see that and to say thanks.
	return Held(concern) ? 45.0f : 0.0f;
}

// After the warning the skill keeps running while the concern is the same person's, or none: the concern is about the offence, and
// the offence is what the warning was to end.
bool ConfrontSkill::Held(const NpcConcern* concern) const
{
	return active && phase == Phase::Warn && (concern == nullptr || concern->subject == subject);
}

void ConfrontSkill::Begin(NpcContext& context, const NpcConcern& concern)
{
	active = true;
	subject = concern.subject;
	phase = Phase::React;
	phaseAt = context.now;
	startedAt = context.now;
	lastSeenAt = context.now;
	finalGiven = false;
	progress = 0.0f;
}

// The matter is over: the stranger left, or put the weapon away, or the NPC found nothing; the situation and the Mind drop it.
void ConfrontSkill::Settle(NpcContext& context)
{
	context.mind.Request(NpcRequestType::Progress, SituationKind::Investigate, subject, NpcProgress::Resolved);
	context.mind.Resolve(subject);

	if (context.mind.TopConcern() == nullptr)
		context.mind.FinishSearch(context.now);

	active = false;
}

void ConfrontSkill::Update(NpcContext& context)
{
	const NpcConfrontTuning& tuning = context.profile.confront;
	NpcMind& mind = context.mind;
	BodyIntent& intent = context.intent;

	const NpcConcern* top = mind.TopConcern();
	const bool matter = top != nullptr && top->type == NpcConcernType::Confront;
	if (matter == false && Held(top) == false)
	{
		active = false;
		return;
	}

	if (matter && (active == false || top->subject != subject))
		Begin(context, *top);

	if (top != nullptr)
		where = mind.ConcernPosition(*top);

	const vec3 point = where;
	const bool sees = mind.Sees(subject);
	const bool offending = sees && mind.OffenceOf(subject).empty() == false;

	if (sees)
		lastSeenAt = context.now;

	intent.hasGaze = true;
	intent.gazePoint = point;
	intent.weapon = context.profile.armed ? NpcWeaponState::Held : NpcWeaponState::Holstered;

	// Stopped doing it where the NPC could see (it left, it put the weapon away): thanked, and settled.
	if (sees && offending == false && phase != Phase::React)
	{
		mind.Bark("confront_thanks");
		mind.Forgive(subject);
		Settle(context);
		return;
	}

	// Waited its fill: the matter is dropped whatever came of it.
	if (context.now - startedAt > tuning.giveUpAfter + tuning.leaveTime)
	{
		Settle(context);
		return;
	}

	switch (phase)
	{
	case Phase::React:
		WaitForTheReaction(context);
		break;

	case Phase::Approach:
		WalkUpToTheStranger(context, point, sees, offending);
		break;

	case Phase::Warn:
		WarnTheStranger(context, point, sees);
		break;
	}
}

// It stands and looks, for the reaction time, and then goes on to the stranger.
void ConfrontSkill::WaitForTheReaction(NpcContext& context)
{
	if (context.now - phaseAt >= context.profile.confront.reactionTime)
	{
		phase = Phase::Approach;
		phaseAt = context.now;
	}
}

// It walks to where it saw the stranger, to speaking distance, and warns it once it is close and still offending.
void ConfrontSkill::WalkUpToTheStranger(NpcContext& context, const vec3& point, bool sees, bool offending)
{
	const NpcConfrontTuning& tuning = context.profile.confront;
	NpcBase& npc = context.npc;
	NpcMind& mind = context.mind;
	BodyIntent& intent = context.intent;

	const bool close = FlatDistance(npc.Position, point) <= tuning.speakDistance;

	if (sees && offending && close)
	{
		phase = Phase::Warn;
		phaseAt = context.now;
		warnedAt = context.now;
		mind.NoteWarning(subject, context.now);
		mind.Bark("confront_warn");
		return;
	}

	// Where it saw the stranger and nobody is there: nothing to speak to.
	if (sees == false && FlatDistance(npc.Position, point) <= WhereSeenReach)
	{
		Settle(context);
		return;
	}

	intent.move = true;
	intent.destination = point;
	intent.acceptRadius = tuning.speakDistance * 0.5f;
	intent.speed = tuning.speed;
}

// It has warned: it counts the time down, keeps the stranger in sight, and stands between it and the way out.
void ConfrontSkill::WarnTheStranger(NpcContext& context, const vec3& point, bool sees)
{
	const NpcConfrontTuning& tuning = context.profile.confront;
	NpcBase& npc = context.npc;
	NpcMind& mind = context.mind;
	BodyIntent& intent = context.intent;

	const double elapsed = context.now - warnedAt;
	progress = static_cast<float>(std::clamp(elapsed / tuning.leaveTime, 0.0, 1.0));

	if (finalGiven == false && elapsed >= tuning.leaveTime - tuning.finalWarnAt)
	{
		finalGiven = true;
		mind.Bark("confront_final");
	}

	// Out of sight for a while: where it was seen last is where to look.
	if (context.now - lastSeenAt > LostAfter)
	{
		phase = Phase::Approach;
		phaseAt = context.now;
		return;
	}

	if (elapsed >= tuning.leaveTime && sees)
	{
		// It stayed. A guard fights; staff tell a guard what they saw (14.2).
		if (tuning.escalates)
		{
			mind.Escalate(subject);
			active = false;
		}
		else
		{
			mind.MarkReportDue();
			Settle(context);
		}
		return;
	}

	const vec3 stand = StandOffTheStranger(context, point);

	if (sees)
	{
		intent.FaceEntity(subject);
		intent.facingHolds = true; // it keeps its eyes on the person it questions while it keeps up with him
	}

	if (FlatDistance(npc.Position, stand) > KeepOffDistance)
	{
		intent.move = true;
		intent.destination = stand;
		intent.acceptRadius = KeepOffRadius;
		intent.speed = tuning.speed;
	}
}

// Where it stands while it warns: between the stranger and the way out when that is a restricted place, else just behind the
// stranger at the distance the profile says. The escort shows the way.
vec3 ConfrontSkill::StandOffTheStranger(NpcContext& context, const vec3& point)
{
	const NpcConfrontTuning& tuning = context.profile.confront;

	vec3 stand = point;
	const AreaZone* zone = AreaZone::At(point, context.profile.faction);
	const vec3 toMe = MathHelper::XZ(context.npc.Position - point);

	if (zone != nullptr && zone->Type() == AreaZoneType::Restricted)
	{
		const vec3 toExit = MathHelper::XZ(zone->ExitPoint(point) - point);
		if (glm::length(toExit) > 0.5f)
			stand = point + glm::normalize(toExit) * tuning.followDistance;
	}
	else if (glm::length(toMe) > 0.1f)
	{
		stand = point + glm::normalize(toMe) * tuning.followDistance;
	}

	return OnGrid(stand);
}

json ConfrontSkill::Serialize(double now) const
{
	json data;
	data["active"] = active;
	data["subject"] = subject;
	data["phase"] = static_cast<int>(phase);
	data["startedAge"] = now - startedAt;
	data["phaseAge"] = now - phaseAt;
	data["warnedAge"] = now - warnedAt;
	data["lastSeenAge"] = now - lastSeenAt;
	data["finalGiven"] = finalGiven;
	data["progress"] = progress;
	data["where"] = where;
	return data;
}

void ConfrontSkill::Deserialize(const json& data, double now)
{
	active = data.value("active", false);
	subject = data.value("subject", std::string());
	phase = static_cast<Phase>(data.value("phase", 0));
	startedAt = now - data.value("startedAge", 0.0);
	phaseAt = now - data.value("phaseAge", 0.0);
	warnedAt = now - data.value("warnedAge", 0.0);
	lastSeenAt = now - data.value("lastSeenAge", 0.0);
	finalGiven = data.value("finalGiven", false);
	progress = data.value("progress", 0.0f);
	where = data.value("where", vec3());
}

std::string ConfrontSkill::Describe(double now) const
{
	if (active == false) return "idle";

	const char* name = phase == Phase::React ? "react" : (phase == Phase::Approach ? "approach" : "warn");
	char text[160];
	snprintf(text, sizeof(text), "%s of %s, %.1fs, warning %.0f%%", name, subject.c_str(), now - startedAt, progress * 100.0f);
	return text;
}
