// The hunt for a player (NPC_AI_DESIGN.md 10.1): the status of every subject the NPCs are after, how those
// statuses are linked and merged, and the step that moves them.

#include "CombatCoordinator.h"

#include "../AlarmPoint.h"
#include "../AreaZone.h"
#include "../NpcBase.h"
#include "../NpcPerf.h"
#include "../../Player/Player.hpp"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <LevelObjectFactory.h>
#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <Time.hpp>

#include <imgui/imgui.h>

#include <tracy/tracy/Tracy.hpp>

#include <algorithm>
#include <cmath>
#include <functional>

// ── The hunt for a player (10.1) ────────────────────────────────────────────────────────────────────────────────

const TargetStatus* CombatCoordinator::StatusFor(const std::string& npcId, const std::string& subject) const
{
	for (const TargetStatus& status : statuses)
	{
		if (status.subject == subject && status.Has(npcId))
			return &status;
	}
	return nullptr;
}

TargetStatus* CombatCoordinator::MutableStatusFor(const std::string& npcId, const std::string& subject)
{
	return const_cast<TargetStatus*>(StatusFor(npcId, subject));
}

const TargetStatus* CombatCoordinator::StatusOfSubject(const std::string& subject) const
{
	const TargetStatus* best = nullptr;
	for (const TargetStatus& status : statuses)
	{
		if (status.subject == subject && (best == nullptr || status.phase < best->phase))
			best = &status;
	}
	return best;
}

bool CombatCoordinator::SubjectActive(const std::string& subject) const
{
	if (subject.empty()) return false;
	if (StatusOfSubject(subject) != nullptr) return true;

	// A member of a hunt is still about too: a guard that is still fighting or hunting the player (14.2).
	for (const TargetStatus& status : statuses)
		if (status.Has(subject)) return true;

	for (const auto& situation : situations)
	{
		if (situation->Kind() != SituationKind::Combat) continue;
		const CombatSituation* combat = dynamic_cast<const CombatSituation*>(situation.get());
		if (combat == nullptr || combat->Live() == false) continue;

		// The target of the fight, or one of the fighters in it: a witness that only hears the shots fears the guard who fires, and the fight goes
		// on while he does.
		if (situation->Subject() == subject) return true;
		for (const SituationMember& member : situation->Members())
			if (member.npcId == subject) return true;
	}
	return false;
}

// The status a Combat or Search situation of this NPC belongs to when it is after a player (10.1). A fighter with none starts its own; a plain
// search (an alarm, no fight yet) and every other subject have none.
int CombatCoordinator::StatusIdForJoin(const NpcBase& npc, SituationKind kind, const std::string& subject, double now)
{
	if ((kind != SituationKind::Combat && kind != SituationKind::Search) || dynamic_cast<const Player*>(Level::Current->FindEntityWithId(subject)) == nullptr)
		return 0;

	if (const TargetStatus* status = StatusFor(npc.Id, subject))
		return status->id;

	if (kind == SituationKind::Search) return 0;

	TargetStatus status;
	status.id = nextStatusId++;
	status.subject = subject;
	status.since = status.newsAt = now;
	status.members.push_back(npc.Id);
	statuses.push_back(std::move(status));
	return statuses.back().id;
}

bool CombatCoordinator::Engaged(const std::string& npcId, const std::string& subject) const
{
	return IsMember(npcId, SituationKind::Combat, subject) || IsMember(npcId, SituationKind::Search, subject);
}

void CombatCoordinator::CombatSubjectsOf(const std::string& npcId, std::vector<std::string>& out) const
{
	out.clear();

	for (const TargetStatus& status : statuses)
	{
		if (status.phase == TargetPhase::Combat && status.Has(npcId) && Engaged(npcId, status.subject))
			out.push_back(status.subject);
	}
}

bool CombatCoordinator::HuntsFor(const std::string& npcId, const std::string& subject) const
{
	return std::any_of(statuses.begin(), statuses.end(), [&](const TargetStatus& status)
		{ return status.subject == subject && status.phase == TargetPhase::Hunting && status.Has(npcId); });
}

// The players that are being fought anywhere in the level: the subjects of every status that is still in the Combat phase, whoever
// is a member of it. A civilian that is panicking over one of them is pinned on him too (NpcMind::PinCombatOfPanicking).
void CombatCoordinator::SubjectsInCombat(std::vector<std::string>& out) const
{
	out.clear();

	for (const TargetStatus& status : statuses)
		if (status.phase == TargetPhase::Combat)
			out.push_back(status.subject);
}

// Contact: news of a hostile player that one NPC gave another (a shout, a report, the radio, the bell) puts them under one status.
// A sender that is not after the player (a civilian's scream) links nothing.
void CombatCoordinator::LinkStatuses(const NpcMessage& message, const NpcBase& receiver)
{
	std::string subject;
	for (const NpcRecord& record : message.records)
	{
		if (record.kind == NpcRecordKind::Person && record.detail == "hostile" && dynamic_cast<const Player*>(Level::Current->FindEntityWithId(record.subject)) != nullptr)
		{
			subject = record.subject;
			break;
		}
	}
	if (subject.empty()) return;

	TargetStatus* from = MutableStatusFor(message.senderId, subject);
	if (from == nullptr) return;

	TargetStatus* to = MutableStatusFor(receiver.Id, subject);
	if (to == from) return;

	if (to == nullptr)
	{
		from->members.push_back(receiver.Id);
		return;
	}

	// Two statuses that were apart are one: the more urgent phase, the older fight, the newer news.
	if (to->phase < from->phase)
	{
		from->phase = to->phase;
		from->since = to->since;
	}

	if (from->phase == TargetPhase::Combat)
		from->lostSince = from->lostSince < 0.0 || to->lostSince < 0.0 ? -1.0 : std::min(from->lostSince, to->lostSince);
	from->newsAt = std::max(from->newsAt, to->newsAt);

	for (const std::string& member : to->members)
	{
		if (from->Has(member) == false)
			from->members.push_back(member);
	}

	const int gone = to->id;
	MergeSituations(gone, from->id);
	statuses.erase(std::remove_if(statuses.begin(), statuses.end(), [&](const TargetStatus& status) { return status.id == gone; }), statuses.end());
}

// The situations of a status that was joined into another become the other's: where both have one of a kind, the one with the fresher belief
// takes the members of the other (their roles kept where the role is free, 10.1); where only the gone one has it, it changes owner.
void CombatCoordinator::MergeSituations(int gone, int kept)
{
	for (const auto& situation : situations)
	{
		if (situation->StatusId() != gone) continue;

		NpcSituation* same = FindSituationMutable(situation->Kind(), situation->Subject(), kept);
		if (same == nullptr)
		{
			situation->SetStatusId(kept);
			continue;
		}

		const NpcRecord* theirs = Freshest(*situation);
		const NpcRecord* ours = Freshest(*same);

		NpcSituation* keep = same;
		NpcSituation* drop = situation.get();
		if (theirs != nullptr && (ours == nullptr || theirs->time > ours->time))
			std::swap(keep, drop);

		keep->Absorb(*drop);
		keep->SetStatusId(kept);
		drop->Members().clear();
	}
}

// Combat, while the target is in view or not lost, and for `combatHold` after he is lost; Hunting after that; Rest (the status ends) after
// `huntTime` without a sign. A sight of the player starts the fight again (a sound or report of him ends the hold: he is not lost).
void CombatCoordinator::StepStatuses(double now)
{
	const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;
	const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
	const float identify = NpcPerceptionTuning::Get().meter.identify;

	for (TargetStatus& status : statuses)
	{
		status.members.erase(std::remove_if(status.members.begin(), status.members.end(),
			[&](const std::string& npcId) { return FindActing(npcId) == nullptr; }), status.members.end());

		// Who is after the player decides what the hunt is; the ones that were only told count when they take it up.
		bool engaged = false;
		bool seen = false;
		double news = -1.0e9;

		for (const std::string& npcId : status.members)
		{
			const NpcBase* npc = FindActing(npcId);
			if (npc == nullptr || Engaged(npcId, status.subject) == false) continue;

			engaged = true;
			// Once it is lost, a glimpse is not the fight again: it has to be made out (the red half of the meter).
			seen |= npc->GetMind().Sees(status.subject) && (status.phase == TargetPhase::Combat || npc->GetMind().MeterValue(status.subject) >= identify);

			if (const NpcRecord* record = npc->GetMind().memory.Find(status.subject, NpcRecordKind::Person))
				news = std::max(news, record->time);
		}

		if (engaged == false)
		{
			status.members.clear();
			continue;
		}

		status.newsAt = std::max(status.newsAt, news);

		const CombatSituation* fight = dynamic_cast<const CombatSituation*>(FindSituation(SituationKind::Combat, status.subject, status.id));
		const double emptyAt = fight != nullptr ? fight->EmptyAt() : -1.0e9;

		// While a check of the place is under way (a checker of any Combat situation of this status on its way, 17.7), the time
		// does not run out.
		bool checking = false;
		for (const std::unique_ptr<NpcSituation>& situation : situations)
		{
			if (situation->Kind() != SituationKind::Combat || situation->StatusId() != status.id) continue;
			checking |= static_cast<const CombatSituation*>(situation.get())->Checking();
		}

		status.seen = seen;
		status.lost = seen == false && ((now - status.newsAt >= combat.unconfirmedTime && checking == false) || emptyAt >= status.newsAt);

		if (seen && status.phase != TargetPhase::Combat)
		{
			status.phase = TargetPhase::Combat;
			status.since = now;
		}

		switch (status.phase)
		{
		case TargetPhase::Combat:
			if (status.lost == false)
				status.lostSince = -1.0;
			else if (status.lostSince < 0.0)
				status.lostSince = now;

			if (status.lostSince >= 0.0 && now - status.lostSince >= tuning.combatHold)
			{
				status.phase = TargetPhase::Hunting;
				status.since = now;
			}
			break;

		case TargetPhase::Hunting:
			if (now - std::max(status.since, status.newsAt) >= tuning.huntTime)
				status.members.clear();
			break;
		}
	}

	statuses.erase(std::remove_if(statuses.begin(), statuses.end(), [](const TargetStatus& status) { return status.members.empty(); }), statuses.end());
}

void CombatCoordinator::StepSituations(double now, float dt)
{
	for (auto& situation : situations)
	{
		// Off means off: whoever cannot act holds no role (§4.1 rule 4).
		std::vector<std::string> gone;
		for (const SituationMember& member : situation->Members())
		{
			if (FindActing(member.npcId) == nullptr)
				gone.push_back(member.npcId);
		}
		for (const std::string& npcId : gone)
			situation->Leave(npcId);

		if (situation->Finished() || situation->Members().empty())
			continue;

		situation->Step(*this, now, dt);
	}

	// A situation that is over tells whoever is left in it that the subject is settled.
	for (auto& situation : situations)
	{
		if (situation->Finished() == false && situation->Members().empty() == false) continue;

		for (const SituationMember& member : situation->Members())
		{
			if (NpcBase* npc = FindActing(member.npcId))
			{
				NpcEnded ended;
				ended.kind = situation->Kind();
				ended.subject = situation->Subject();
				npc->mind.inbox.ended.push_back(std::move(ended));
			}
		}
	}

	situations.erase(std::remove_if(situations.begin(), situations.end(), [](const std::unique_ptr<NpcSituation>& situation)
	{
		return situation->Finished() || situation->Members().empty();
	}), situations.end());
}
