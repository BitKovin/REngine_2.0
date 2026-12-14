// The combat situation (NPC_AI_DESIGN.md 10, 17.4 to 17.7): the fight against one hostile.
// This file holds the frame of it: the step, the bell and the save.

#include "NpcSituation.h"
#include "SituationCombatHelpers.h"

#include "CombatCoordinator.h"
#include "../AlarmPoint.h"
#include "../NpcBase.h"
#include "../Skills/SkillFight.h"
#include "../../Player/Player.hpp"
#include "../Spatial/PostQuery.h"

#include <Level.hpp>
#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Navigation/Navigation.hpp>
#include <Physics.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
	// The alarm point that stands at a position.
	const AlarmPoint* AlarmAt(const glm::vec3& position)
	{
		for (const AlarmPoint* point : AlarmPoint::All())
		{
			if (glm::distance(point->Position, position) < 1.0f)
				return point;
		}
		return nullptr;
	}
}

// ── The step ────────────────────────────────────────────────────────────────────────────────────────────────────

void CombatSituation::Open(CombatCoordinator& director, double now)
{
	openedAt = now;
	lastSeen = now;
	flankReadyAt = now;
	live = true;
	hidden = false;
}

bool CombatSituation::Believed(glm::vec3& position) const
{
	position = belief;
	return hasBelief;
}

int CombatSituation::TokenHolders() const
{
	return CountRole(members, NpcRole::Shooter);
}

void CombatSituation::Step(CombatCoordinator& director, double now, float dt)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	// Where the fight believes the target is: the freshest record among the members (§4.1 rule 1).
	const NpcRecord* freshest = director.Freshest(*this);
	if (freshest == nullptr)
	{
		finished = true;
		return;
	}

	hasBelief = true;
	belief = freshest->position;

	// The target is in view of somebody, or somebody is holding the fight from behind cover (a duck or a reload just after it
	// was in view is not a loss; one after it has been gone for longer than that is the fight with nobody there).
	bool seen = false;
	bool holding = false;
	for (const SituationMember& member : members)
	{
		const NpcBase* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		seen |= npc->GetMind().Sees(subject);

		const NpcFightStats* fight = npc->GetFightStats();
		holding |= fight != nullptr && fight->Busy() && now - npc->GetMind().LastSeen(subject) <= tuning.releaseAfter;
	}

	if (seen || holding)
		lastSeen = now;

	if (seen)
	{
		hasSeenAt = true;
		seenAt = belief;
		if (seenSince < 0.0) seenSince = now;
	}
	else if (now - lastSeen > tuning.hiddenAfter)
	{
		seenSince = -1.0;
	}

	const double unseen = now - lastSeen;
	unseenFor = unseen;
	hidden = seen == false && holding == false && unseen > tuning.hiddenAfter;

	// A member walks to the last known place to look at it (a Checker that is not a blocked-shot walk-up and has not run out of
	// `checkMaxTime`): a check of the place is under way.
	checking = false;
	for (const SituationMember& member : members)
	{
		if (member.order.role == NpcRole::Checker && member.blockedCheck == false && now - member.checkStarted <= tuning.checkMaxTime)
		{
			checking = true;
			break;
		}
	}

	// The place is as old as the newest news of it (a sight, or a sound, or a word of it, each one confirms it again); not confirmed
	// for `unconfirmedTime`, or looked at and found empty, the target is lost (17.7). The time does not run out while a check of the
	// place is under way: the fight waits for the check to end (Checked, or the place found empty) or for `checkMaxTime`.
	newsAt = freshest->time;
	lost = seen == false && holding == false && ((now - newsAt >= tuning.unconfirmedTime && checking == false) || emptyAt >= newsAt);

	// A sound or a word that puts it far from where it was seen: it moved, somebody goes and looks at once.
	const bool moved = hidden && lost == false && freshest->source != NpcRecordSource::Saw && hasSeenAt && Flat(belief, seenAt) >= tuning.checkMoveDistance;

	UpdateAlarmRunner(director, now, seen);

	live = unseen <= tuning.liveTime || CountRole(members, NpcRole::AlarmRunner) > 0;
	if (live == false) return;

	UpdateReach(director, now);
	UpdateApproachMap(director, now);
	TrackExposure(director, now);

	if (hidden == false)
	{
		for (SituationMember& member : members)
		{
			if (member.order.role == NpcRole::Released)
				member.order.role = NpcRole::None;
		}

		AssignTokens(director, now);
		AssignApproach(director, now);

		AssignMelee(director, now);
	}

	AssignFlank(director, now);

	StepFlankers(director, now);

	AssignRegain(director, now);
	AssignCheck(director, now, seen, moved);
	AssignStandoff(director, now, seen);
	StepChecker(director, now, seen);

	if (hidden)
		ReleaseOrHold(now);

	PlanPosts(director, now);
	AssignRing(director);

	AssignPartners(director);
}

void CombatSituation::OnProgress(CombatCoordinator& director, const std::string& npcId, NpcProgress progress, double now)
{
	SituationMember* member = FindMember(npcId);
	if (member == nullptr) return;

	if (progress == NpcProgress::Reposition)
	{
		member->replan = true;
	}
	else if (progress == NpcProgress::Blocked)
	{
		// Another post first; a second shot blocked soon after sends the shooter itself to walk up on the target (the check, 17.7).
		const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;
		const NpcRole role = member->order.role;

		member->replan = true;

		if (now - member->blockedAt <= tuning.checkBlockedWindow && (role == NpcRole::None || role == NpcRole::Shooter) && CountRole(members, NpcRole::Checker) == 0)
		{
			member->order = NpcOrder();
			member->order.role = NpcRole::Checker;
			member->hasPost = false;
			member->replan = false;
			member->blockedCheck = true;
			member->checkStarted = now;
			member->blockedAt = -1.0e9;
			return;
		}

		member->blockedAt = now;
	}
	else if (progress == NpcProgress::Checked && member->order.role == NpcRole::Checker)
	{
		// A walk up that has its line stays where it is, and shoots from there; a look at the last known place that found nothing is
		// the place found empty.
		const NpcBase* npc = director.FindActing(npcId);
		const bool walkedUp = member->blockedCheck;

		member->order = NpcOrder();
		member->blockedCheck = false;

		if (walkedUp && npc != nullptr)
		{
			member->hasPost = true;
			member->post = npc->Position;
			member->postThreat = belief;
			member->postedAt = now;
			member->order.hasDestination = true;
			member->order.destination = npc->Position;
			member->order.hasLook = true;
			member->order.look = belief;
		}
		else
		{
			member->hasPost = false;
			member->replan = true;
			emptyAt = now;
		}
	}
}

// ── The bell ────────────────────────────────────────────────────────────────────────────────────────────────────

// The runner for the bell (17.11, an exclusive role): the member that knows of the intruder and is nearest to an alarm point
// nobody has rung, as long as somebody sees the intruder. It runs while the others fight. The job ends when the bell has been
// rung (by it or by anybody), and with the runner: whoever cannot act holds no role.
void CombatSituation::UpdateAlarmRunner(CombatCoordinator& director, double now, bool seen)
{
	const NpcAlarmTuning& tuning = NpcSituationTuning::Get().alarm;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::AlarmRunner) continue;

		const AlarmPoint* point = AlarmAt(member.alarmPosition);
		if (point == nullptr || director.AlarmActive(*point, now))
		{
			member.order = NpcOrder();
			member.hasPost = false;
			return;
		}

		member.order.hasDestination = true;
		member.order.destination = point->StandingPlace();
		member.order.hasLook = true;
		member.order.look = point->Position;
		return;
	}

	if (seen == false) return;

	SituationMember* pick = nullptr;
	const AlarmPoint* pickPoint = nullptr;
	float best = tuning.maxRunDistance;

	for (SituationMember& member : members)
	{
		const NpcBase* npc = director.FindActing(member.npcId);
		if (npc == nullptr || npc->GetProfile().alarmRunner == false) continue;

		// It runs for what it knows: an intruder it has seen or been told of.
		const NpcRecord* known = npc->GetMind().memory.Find(subject, NpcRecordKind::Person);
		if (known == nullptr || known->detail != "hostile") continue;

		for (const AlarmPoint* point : AlarmPoint::All())
		{
			if (director.AlarmActive(*point, now)) continue;

			const float distance = Flat(npc->Position, point->Position);
			if (distance < best)
			{
				best = distance;
				pick = &member;
				pickPoint = point;
			}
		}
	}

	if (pick == nullptr) return;

	pick->order = NpcOrder();
	pick->order.role = NpcRole::AlarmRunner;
	pick->order.hasDestination = true;
	pick->order.destination = pickPoint->StandingPlace();
	pick->order.hasLook = true;
	pick->order.look = pickPoint->Position;
	pick->alarmPosition = pickPoint->Position;
	pick->hasPost = false;
}

// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────

json CombatSituation::Serialize(double now) const
{
	json data = NpcSituation::Serialize(now);
	data["openedAge"] = now - openedAt;
	data["seenAge"] = now - lastSeen;
	data["emptyAge"] = now - emptyAt;
	return data;
}

// Posts, tokens' blind times and the approach map are planned again from the members' memories.
void CombatSituation::Deserialize(const json& data, double now)
{
	NpcSituation::Deserialize(data, now);

	openedAt = now - data.value("openedAge", 0.0);
	lastSeen = now - data.value("seenAge", 0.0);
	emptyAt = now - data.value("emptyAge", 1.0e9);
	flankReadyAt = now;
	live = true;
	hidden = false;
}

std::string CombatSituation::Describe(double now) const
{
	char text[160];
	snprintf(text, sizeof(text), "%s %.0fs, target unseen %.0fs, %d members, %d tokens, %d flankers", live ? (hidden ? "hidden" : "engaged") : "over", now - openedAt,
		now - lastSeen, static_cast<int>(members.size()), TokenHolders(), CountRole(members, NpcRole::Flanker));
	return text;
}
