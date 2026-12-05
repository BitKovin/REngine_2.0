// The combat situation (NPC_AI_DESIGN.md 10, 17.4 to 17.7): the fight against one hostile.

#include "NpcSituation.h"

#include "NpcDirector.h"
#include "../AlarmPoint.h"
#include "../Npc.h"
#include "../Brain/SkillFight.h"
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
	const glm::vec3 Up(0.0f, 1.0f, 0.0f);

	float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	int CountRole(const std::vector<SituationMember>& members, NpcRole role)
	{
		return static_cast<int>(std::count_if(members.begin(), members.end(), [&](const SituationMember& m) { return m.order.role == role; }));
	}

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

	const NpcFactionTraits& TraitsOf(const Npc& npc)
	{
		return NpcFactionTable::TraitsOf(npc.GetFractionTag());
	}

	// The traits of the squad: what its members are like on the whole.
	NpcFactionTraits SquadTraits(const std::vector<const Npc*>& npcs)
	{
		NpcFactionTraits sum;
		sum.aggression = sum.organisation = sum.training = sum.tech = 0.0f;

		for (const Npc* npc : npcs)
		{
			const NpcFactionTraits& traits = TraitsOf(*npc);
			sum.aggression += traits.aggression;
			sum.organisation += traits.organisation;
			sum.training += traits.training;
			sum.tech += traits.tech;
		}

		const float count = static_cast<float>(std::max<size_t>(1, npcs.size()));
		sum.aggression /= count;
		sum.organisation /= count;
		sum.training /= count;
		sum.tech /= count;
		return sum;
	}

	// The walk from one place to another, as the navigation finds it (an unreachable place gives false).
	bool PathLength(const glm::vec3& from, const glm::vec3& to, float& length)
	{
		bool reached = false;
		const std::vector<glm::vec3> path = NavigationSystem::FindSimplePath(from, to, 1.0f, &reached, false);
		if (reached == false || path.empty()) return false;

		length = glm::distance(from, path.front());
		for (size_t i = 1; i < path.size(); ++i)
			length += glm::distance(path[i - 1], path[i]);
		return true;
	}

	bool IsFighterRole(NpcRole role)
	{
		return role == NpcRole::None || role == NpcRole::Shooter || role == NpcRole::Approacher || role == NpcRole::Thrower || role == NpcRole::Regainer;
	}

	// The check of a target that is in view and cannot be hit from where the gun stands: it is sent to a post with a clear line, round the cover (17.7).
	bool ChecksFromPost(const SituationMember& member)
	{
		return member.order.role == NpcRole::Checker && member.blockedCheck;
	}

	// A blade fighter takes its place on the ring and waits for its swing; a gunman with a sword out is one too.
	bool IsBlade(const Npc& npc)
	{
		return npc.GetProfile().melee.attacks.count("slash") > 0 && (npc.GetProfile().fight.shoots == false || npc.MeleeDrawn());
	}
}

// ── The step ────────────────────────────────────────────────────────────────────────────────────────────────────

void CombatSituation::Open(NpcDirector& director, double now)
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

void CombatSituation::Step(NpcDirector& director, double now, float dt)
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
		const Npc* npc = director.FindActing(member.npcId);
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

	// The place is as old as the newest news of it (a sight, or a sound, or a word of it, each one confirms it again); not confirmed
	// for `unconfirmedTime`, or looked at and found empty, the target is lost (17.7).
	newsAt = freshest->time;
	lost = seen == false && holding == false && (now - newsAt >= tuning.unconfirmedTime || emptyAt >= newsAt);

	// A sound or a word that puts it far from where it was seen: it moved, somebody goes and looks at once.
	const bool moved = hidden && lost == false && freshest->source != NpcRecordSource::Saw && hasSeenAt && Flat(belief, seenAt) >= tuning.checkMoveDistance;

	UpdateAlarmRunner(director, now, seen);

	live = unseen <= tuning.liveTime || CountRole(members, NpcRole::AlarmRunner) > 0;
	if (live == false) return;

	UpdateReach(director, now);
	TrackOfficer(director, now);
	UpdateApproachMap(director, now);
	TrackExposure(director, now);

	// With the officer gone the squad fights as individuals for a while: nobody holds a role that only one may have (17.10).
	const bool individuals = Individuals(now);
	if (individuals)
		DropExclusiveRoles();

	if (hidden == false)
	{
		for (SituationMember& member : members)
		{
			if (member.order.role == NpcRole::Released)
				member.order.role = NpcRole::None;
		}

		if (individuals == false)
		{
			AssignTokens(director, now);
			AssignApproach(director, now);
		}

		AssignMelee(director, now, individuals);
	}

	if (individuals == false)
	{
		AssignFlank(director, now);
		AssignThrower(director, now, seen);
	}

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

void CombatSituation::OnProgress(NpcDirector& director, const std::string& npcId, NpcProgress progress, double now)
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
		const Npc* npc = director.FindActing(npcId);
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
	else if (progress == NpcProgress::Threw)
	{
		const Npc* npc = director.FindActing(npcId);
		nextThrowAt = now + (npc != nullptr ? npc->GetProfile().fight.throwing.cooldown : 12.0f);
		member->order = NpcOrder();
		member->hasPost = false;
	}
}

// ── The bell ────────────────────────────────────────────────────────────────────────────────────────────────────

// The runner for the bell (17.11, an exclusive role): the member that knows of the intruder and is nearest to an alarm point
// nobody has rung, as long as somebody sees the intruder. It runs while the others fight. The job ends when the bell has been
// rung (by it or by anybody), and with the runner: whoever cannot act holds no role.
void CombatSituation::UpdateAlarmRunner(NpcDirector& director, double now, bool seen)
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
		const Npc* npc = director.FindActing(member.npcId);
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

// ── Roles ───────────────────────────────────────────────────────────────────────────────────────────────────────

// Losing sight (17.7): while the target is hidden and not yet lost, a member (`regainers`) moves to see the last known place, or round
// its cover (a post in the open at the regain band with a view of it). Let go of when it is seen again or the fight has lost it.
void CombatSituation::AssignRegain(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;
	const bool wanted = hidden && lost == false;

	if (wanted == false)
	{
		for (SituationMember& member : members)
		{
			if (member.order.role != NpcRole::Regainer) continue;

			member.order = NpcOrder();
			member.hasPost = false;
			member.replan = true;
		}
		return;
	}

	while (CountRole(members, NpcRole::Regainer) < tuning.regainers)
	{
		SituationMember* best = nullptr;
		float nearest = 1.0e9f;

		for (SituationMember& member : members)
		{
			const Npc* npc = director.FindActing(member.npcId);
			if (npc == nullptr || member.order.role != NpcRole::None || npc->GetProfile().fight.shoots == false || IsBlade(*npc)) continue;

			const float distance = Flat(npc->Position, belief);
			if (distance < nearest)
			{
				nearest = distance;
				best = &member;
			}
		}

		if (best == nullptr) return;

		best->order = NpcOrder();
		best->order.role = NpcRole::Regainer;
		best->hasPost = false;
		best->replan = true;
	}
}

// One member goes and looks (17.7): the target has not been confirmed for `checkAfter`, or a sound or word puts it far from where it was
// seen. It is the nearest that has no job, one with a view-seeking role if it must. At most one at a time.
void CombatSituation::AssignCheck(NpcDirector& director, double now, bool seen, bool moved)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	if (hidden == false || lost || seen) return;
	if (moved == false && now - newsAt < tuning.checkAfter) return;
	if (CountRole(members, NpcRole::Checker) > 0) return;

	SituationMember* best = nullptr;
	float nearest = 1.0e9f;

	for (const NpcRole wanted : { NpcRole::None, NpcRole::Regainer })
	{
		for (SituationMember& member : members)
		{
			const Npc* npc = director.FindActing(member.npcId);
			if (npc == nullptr || member.order.role != wanted || npc->GetProfile().fight.shoots == false) continue;

			const float distance = Flat(npc->Position, belief);
			if (distance < nearest)
			{
				nearest = distance;
				best = &member;
			}
		}

		if (best != nullptr) break;
	}

	if (best == nullptr) return;

	best->order = NpcOrder();
	best->order.role = NpcRole::Checker;
	best->hasPost = false;
	best->blockedCheck = false;
	best->checkStarted = now;
}

// A target that has been in view a long time and has not gone down (its place is a stand-off: the shots do not land, whatever the reason):
// the nearest shooter with no job goes round to a post that has a clear line to it, and fights from there (17.7).
void CombatSituation::AssignStandoff(NpcDirector& director, double now, bool seen)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	if (seen == false || seenSince < 0.0 || now - seenSince < tuning.checkStandoffAfter || now < standoffAt) return;
	if (CountRole(members, NpcRole::Checker) > 0) return;

	SituationMember* best = nullptr;
	float nearest = 1.0e9f;

	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || npc->GetProfile().fight.shoots == false || (member.order.role != NpcRole::None && member.order.role != NpcRole::Shooter)) continue;

		const float distance = Flat(npc->Position, belief);
		if (distance < nearest)
		{
			nearest = distance;
			best = &member;
		}
	}

	if (best == nullptr) return;

	standoffAt = now + tuning.checkStandoffAfter;

	best->order = NpcOrder();
	best->order.role = NpcRole::Checker;
	best->order.closeIn = true;
	best->hasPost = false;
	best->blockedCheck = true;
	best->checkStarted = now;
}

// The checker goes to the believed place, which moves with the news (one that is after a line to a target in view goes to its post); it is let go
// of when the target is in view again (the fight is on), or when it has been at it too long.
void CombatSituation::StepChecker(NpcDirector& director, double now, bool seen)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Checker) continue;

		if ((seen && member.blockedCheck == false) || now - member.checkStarted > tuning.checkMaxTime)
		{
			member.order = NpcOrder();
			member.blockedCheck = false;
			member.hasPost = false;
			member.replan = true;
			continue;
		}

		// The one that is after a line to a target in view goes to the post planned for it (PlanPosts); the one that looks at the place goes to the place.
		if (member.blockedCheck == false)
		{
			member.order.hasDestination = true;
			member.order.destination = belief;
		}

		member.order.hasLook = true;
		member.order.look = belief;
	}
}

// How the ground round the believed place is reached (the lanes a flank goes through), and the lane the squad itself fights
// through: the one facing its centre. Only built when there are enough of them to send somebody round.
void CombatSituation::UpdateApproachMap(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	std::vector<const Npc*> acting;
	glm::vec3 centre(0.0f);
	for (const SituationMember& member : members)
	{
		if (const Npc* npc = director.FindActing(member.npcId))
		{
			acting.push_back(npc);
			centre += npc->Position;
		}
	}

	if (static_cast<int>(acting.size()) < tuning.flankMinMembers) return;

	if (approach.NeedsRebuild(belief, now, tuning.approach))
		approach.Build(belief, belief + Up * 0.4f, now, tuning.approach);

	frontLane = approach.LaneOf(centre / static_cast<float>(acting.size()));
}

// What is seen of whom: how long a member has been in the target's view at an open post, and how long it has had no view of
// the target without a reason (ducking and reloading are reasons).
void CombatSituation::TrackExposure(NpcDirector& director, double now)
{
	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		const NpcFightStats* fight = npc->GetFightStats();
		const bool busy = fight != nullptr && fight->Busy();

		if (npc->GetMind().Sees(subject))
		{
			member.blindSince = -1.0;
			if (member.order.cover == false && member.exposedSince < 0.0)
				member.exposedSince = now;
		}
		else
		{
			member.exposedSince = -1.0;

			if (busy)
				member.blindSince = -1.0;
			else if (member.blindSince < 0.0)
				member.blindSince = now;
		}
	}
}

// The AccurateShot tokens (17.4): the ones that have a view of the target and a post to shoot from hold them. A holder with
// no view for a while loses it (so nobody idles with a token in a place it cannot use it), to one that has a view.
void CombatSituation::AssignTokens(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;
	const int maxTokens = std::max(1, tuning.accurateShooters + NpcDifficulty::Get().extraShooters);

	// A token is no use to a shooter the player is not looking at (it could not aim to hit): it goes to one he is looking at.
	const Entity* target = Level::Current ? Level::Current->FindEntityWithId(subject) : nullptr;

	// The tokens ration what hits a player (17.5). A target that is not one is shot at by everybody who sees it.
	if (dynamic_cast<const Player*>(target) == nullptr)
	{
		for (SituationMember& member : members)
		{
			if (member.order.role == NpcRole::Shooter)
				member.order.role = NpcRole::None;
		}
		return;
	}

	auto outsideView = [&](const Npc& npc) {
		return target != nullptr && FightSkill::OutsideView(*target, npc.Position, npc.GetProfile().fight.offscreenAngle);
	};

	auto candidate = [&](const SituationMember& member, const Npc*& npc) {
		npc = director.FindActing(member.npcId);
		return member.order.role == NpcRole::None && now >= member.noTokenUntil && npc != nullptr
			&& npc->GetProfile().fight.shoots && npc->MeleeDrawn() == false && npc->GetMind().Sees(subject);
	};

	auto betterPlaced = [&]() {
		for (const SituationMember& other : members)
		{
			const Npc* npc = nullptr;
			if (candidate(other, npc) && outsideView(*npc) == false) return true;
		}
		return false;
	};

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Shooter) continue;

		const Npc* npc = director.FindActing(member.npcId);
		const bool unusable = (member.blindSince >= 0.0 && now - member.blindSince >= tuning.tokenStealAfter)
			|| (npc != nullptr && (npc->MeleeDrawn() || (outsideView(*npc) && betterPlaced())));

		if (npc == nullptr || unusable)
		{
			member.order.role = NpcRole::None;
			member.noTokenUntil = now + tuning.tokenStealAfter * 2.0;
		}
	}

	while (CountRole(members, NpcRole::Shooter) < maxTokens)
	{
		SituationMember* best = nullptr;
		float bestScore = 1.0e9f;

		for (SituationMember& member : members)
		{
			const Npc* npc = nullptr;
			if (candidate(member, npc) == false) continue;

			// The ones the player is looking at first, then the ones in the middle of the range they like to shoot from.
			const NpcFightTuning& fight = npc->GetProfile().fight;
			const float score = std::abs(Flat(npc->Position, belief) - (fight.minRange + fight.maxRange) * 0.5f) + (outsideView(*npc) ? 1000.0f : 0.0f);

			if (score < bestScore)
			{
				bestScore = score;
				best = &member;
			}
		}

		if (best == nullptr) break;
		best->order.role = NpcRole::Shooter;
	}
}

// One pushes forward when the faction is aggressive enough and there are enough of them: it takes a post nearer the target,
// in the open if it has to.
void CombatSituation::AssignApproach(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	std::vector<const Npc*> acting;
	for (const SituationMember& member : members)
	{
		if (const Npc* npc = director.FindActing(member.npcId))
			acting.push_back(npc);
	}

	const bool allowed = unreachable == false && static_cast<int>(acting.size()) >= tuning.approachMinMembers
		&& SquadTraits(acting).aggression >= tuning.approachAggression
		&& now - openedAt >= tuning.approachAfter;

	for (SituationMember& member : members)
	{
		if (member.order.role == NpcRole::Approacher && allowed == false)
		{
			member.order.role = NpcRole::None;
			member.replan = true;
		}
	}

	while (allowed && CountRole(members, NpcRole::Approacher) < tuning.approachers)
	{
		SituationMember* best = nullptr;
		float bestDistance = 1.0e9f;

		for (SituationMember& member : members)
		{
			if (member.order.role != NpcRole::None) continue;

			const Npc* npc = director.FindActing(member.npcId);
			if (npc == nullptr || npc->GetProfile().fight.shoots == false) continue;

			const float distance = Flat(npc->Position, belief);
			if (distance < bestDistance)
			{
				bestDistance = distance;
				best = &member;
			}
		}

		if (best == nullptr) break;

		best->order.role = NpcRole::Approacher;
		best->replan = true;
	}
}

// One goes round (17.7): by the way into the target's sight that the squad does not fight through, to a hidden spot just
// short of it and then through the entry, so the target is caught between two lines of fire. The one with the shortest walk
// to such a spot goes (as in The Last of Us); a faction that is not organised fights as individuals. Nobody is sent when the
// target can be reached through one way only.
void CombatSituation::AssignFlank(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	if (unreachable || now < flankReadyAt || CountRole(members, NpcRole::Flanker) >= tuning.flankers) return;
	if (hidden == false && now - openedAt < tuning.flankAfter) return;
	if (approach.Valid() == false || approach.Lanes().size() < 2) return;

	std::vector<const Npc*> acting;
	for (const SituationMember& member : members)
	{
		if (const Npc* npc = director.FindActing(member.npcId))
			acting.push_back(npc);
	}

	if (static_cast<int>(acting.size()) < tuning.flankMinMembers || SquadTraits(acting).organisation < tuning.flankOrganisation) return;

	const std::vector<ApproachLane>& lanes = approach.Lanes();

	SituationMember* best = nullptr;
	int bestLane = -1;
	float bestLength = 1.0e9f;

	for (SituationMember& member : members)
	{
		// Out of the fight with no job (hidden: the ones about to be released too), never the ones holding a token.
		if (member.order.role != NpcRole::None && member.order.role != NpcRole::Released) continue;

		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || npc->GetProfile().fight.shoots == false) continue;

		for (int lane = 0; lane < static_cast<int>(lanes.size()); ++lane)
		{
			if (lane == frontLane) continue;
			if (frontLane >= 0 && approach.AngleBetween(frontLane, lane) < tuning.flankMinAngle) continue;

			float length = 0.0f;
			if (PathLength(npc->Position, lanes[lane].stack, length) && length < bestLength)
			{
				bestLength = length;
				best = &member;
				bestLane = lane;
			}
		}
	}

	if (best == nullptr)
	{
		flankReadyAt = now + 1.0;
		return;
	}

	best->order = NpcOrder();
	best->order.role = NpcRole::Flanker;
	best->order.hasDestination = true;
	best->order.destination = lanes[bestLane].stack;
	best->order.hasLook = true;
	best->order.look = belief;
	best->flankStack = lanes[bestLane].stack;
	best->flankEntry = lanes[bestLane].entry;
	best->flankStage = 0;
	best->flankStarted = now;
	best->hasPost = false;
}

// A flanker goes to the stack spot, then into the target's sight through the entry; it is done when it is there, or when it
// takes too long.
void CombatSituation::StepFlankers(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Flanker) continue;

		const Npc* npc = director.FindActing(member.npcId);
		bool done = npc == nullptr || unreachable || now - member.flankStarted > tuning.flankMaxTime;

		if (done == false && member.flankStage == 0 && Flat(npc->Position, member.flankStack) <= tuning.flankArrive)
			member.flankStage = 1;

		if (done == false && member.flankStage == 1 && Flat(npc->Position, member.flankEntry) <= tuning.flankArrive)
			done = true;

		if (done)
		{
			member.order = NpcOrder();
			member.hasPost = false;
			flankReadyAt = now + tuning.flankCooldown;
			continue;
		}

		member.order.hasDestination = true;
		member.order.destination = member.flankStage == 0 ? member.flankStack : member.flankEntry;
		member.order.look = belief;
	}
}

// Nobody sees the target: the tokens go, and once it is lost whoever has no job is let go of the fight to follow the chase (the search
// situation orders it from there: a few hold the chokes, the rest run to where the flood points). A player is let go at once (his status holds
// Combat meanwhile, 10.1); an NPC target (no status) only when the fight is `npcFightMinTime` old, or two NPCs that lose sight of each other on the way
// in turn the duel into a search.
void CombatSituation::ReleaseOrHold(double now)
{
	const bool release = lost && (statusId != 0 || now - openedAt >= NpcSituationTuning::Get().combat.npcFightMinTime);

	for (SituationMember& member : members)
	{
		const NpcRole role = member.order.role;
		if (role == NpcRole::AlarmRunner || role == NpcRole::Flanker || role == NpcRole::Thrower || role == NpcRole::Released) continue;

		if (release)
		{
			member.order = NpcOrder();
			member.order.role = NpcRole::Released;
			member.hasPost = false;
		}
		else if (role == NpcRole::Shooter || role == NpcRole::Approacher || role == NpcRole::MeleeAttacker)
		{
			member.order.role = NpcRole::None;
		}
	}
}

// ── Posts ───────────────────────────────────────────────────────────────────────────────────────────────────────

// Whether a member's post still does its job (17.7): the target has not moved the cover's worth of angle, the member has not
// stood in the open too long, and it has a view of a target the others see.
bool CombatSituation::PostStillGood(const NpcDirector& director, const SituationMember& member, double now) const
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	const Npc* npc = director.FindActing(member.npcId);
	if (npc == nullptr) return true;

	const NpcFightTuning& fight = npc->GetProfile().fight;
	const NpcFactionTraits& traits = TraitsOf(*npc);

	const bool throwing = member.order.role == NpcRole::Thrower;
	const bool checking = ChecksFromPost(member);
	const bool regaining = member.order.role == NpcRole::Regainer || checking;
	const float minRange = checking ? tuning.checkBand[0] : regaining ? tuning.regainBand[0] : (member.order.role == NpcRole::Approacher ? tuning.approachBand[0] : (throwing ? fight.throwing.minRange : fight.minRange));
	const float maxRange = checking ? tuning.checkBand[1] : regaining ? tuning.regainBand[1] : (member.order.role == NpcRole::Approacher ? tuning.approachBand[1] : (throwing ? fight.throwing.maxRange : fight.maxRange));

	const float distance = Flat(member.post, belief);
	if (distance < minRange * 0.6f || distance > maxRange * 1.3f) return false;

	// A regainer is after a view of a place nobody sees, a checker after a line to it: no cover to be flanked out of, no sight to lose.
	if (regaining) return true;

	// Behind cover the target has moved round: no cover any more.
	if (member.order.cover)
	{
		const glm::vec3 was = MathHelper::XZ(member.postThreat - member.post);
		const glm::vec3 is = MathHelper::XZ(belief - member.post);

		if (glm::length(was) > 0.1f && glm::length(is) > 0.1f)
		{
			const float cosine = glm::dot(glm::normalize(was), glm::normalize(is));
			if (glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f))) > fight.flankedAngle)
				return false;
		}
	}

	if (member.exposedSince >= 0.0 && now - member.exposedSince > NpcByTrait(fight.exposedLimit, traits.aggression))
		return false;

	if (member.blindSince >= 0.0 && now - member.blindSince > fight.blindLimit)
		return false;

	return true;
}

void CombatSituation::PlanPosts(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	const int count = static_cast<int>(members.size());
	if (count == 0) return;

	int budget = tuning.postsPerFrame;

	for (int i = 0; i < count && budget > 0; ++i)
	{
		SituationMember& member = members[(postCursor + i) % count];
		if (IsFighterRole(member.order.role) == false && ChecksFromPost(member) == false) continue;

		const bool planning = lost == false;
		if (planning == false && member.order.role != NpcRole::Thrower) continue;

		const Npc* blade = director.FindActing(member.npcId);
		if (blade != nullptr && IsBlade(*blade)) continue;

		const bool needs = member.hasPost == false || member.replan
			|| (now - member.postedAt >= tuning.postInterval && PostStillGood(director, member, now) == false);
		if (needs == false) continue;

		--budget;
		PlanPost(director, member, now);
	}

	postCursor = (postCursor + 1) % count;
}

// A post for one member (11.2): a cell round the believed place, in the band the member likes to shoot from, with a view of
// the place and cover from it (a faction that is aggressive takes the open too), not behind the target, not where an ally's
// line of fire is, near the member and not near another's post.
bool CombatSituation::PlanPost(NpcDirector& director, SituationMember& member, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	const Npc* npc = director.FindActing(member.npcId);
	if (npc == nullptr) return false;

	const NpcFightTuning& fight = npc->GetProfile().fight;
	const NpcFactionTraits& traits = TraitsOf(*npc);

	const bool checking = ChecksFromPost(member);
	const bool regaining = member.order.role == NpcRole::Regainer || checking;
	const bool pushing = member.order.role == NpcRole::Approacher;
	const bool throwing = member.order.role == NpcRole::Thrower;
	const float minRange = checking ? tuning.checkBand[0] : regaining ? tuning.regainBand[0] : (pushing ? tuning.approachBand[0] : (throwing ? fight.throwing.minRange : fight.minRange));
	const float maxRange = checking ? tuning.checkBand[1] : regaining ? tuning.regainBand[1] : (pushing ? tuning.approachBand[1] : (throwing ? fight.throwing.maxRange : fight.maxRange));

	// A post that is asked to be replaced (a hit, no line of fire from it) is not the one to pick again.
	std::vector<glm::vec3> claimed;
	if (member.hasPost && member.replan)
		claimed.push_back(member.post);

	std::vector<glm::vec3> allies;
	for (const SituationMember& other : members)
	{
		if (&other == &member) continue;

		if (other.hasPost && IsFighterRole(other.order.role))
			claimed.push_back(other.post);

		if (const Npc* ally = director.FindActing(other.npcId))
			allies.push_back(ally->Position);
	}

	const std::vector<int> cells = PostQuery::CellsAround(belief, maxRange * 1.2f, 2.5f);
	const glm::vec3 threatEye = belief + Up * 0.4f;

	// The muzzle of this NPC over the floor of a cell, for the line a checker's post must have to the place. A post that never gave the gun a
	// line (its eyes see over a corner its gun does not clear) is replaced by one that has it when there is one; with none the choice is as it was.
	const float muzzleHeight = npc->MuzzleHeight();
	const NpcFightStats* fightStats = npc->GetFightStats();
	const bool postGaveNoLine = member.hasPost && member.replan && (fightStats == nullptr || fightStats->lastShotTime < member.postedAt);

	const float open = (pushing || regaining) ? 1.0f : (npc->GetMind().Morale() == NpcMorale::Shaken ? 0.0f : NpcByTrait(tuning.openPost, traits.aggression));

	glm::vec3 post;
	bool found = false;

	// Cover as the faction likes it first; in open ground (no cover anywhere) any post that has a view beats none.
	for (const bool needLine : { checking || postGaveNoLine, false })
	{
		if (needLine == false && checking) break;

		for (const float openWorth : { open, std::max(open, 0.3f) })
		{
			PostSelector selector;
			selector.push_back(PostQuery::DistanceBand(belief, minRange, maxRange));
			selector.push_back(PostQuery::NotClaimed(claimed, tuning.postSpacing));
			selector.push_back(PostQuery::AvoidsPoint(npc->Position, belief, std::min(3.0f, minRange * 0.5f)));
			selector.push_back(PostQuery::ClearOfAllies(allies, belief, 0.8f));
			selector.push_back(PostQuery::Near(npc->Position, 15.0f));
			selector.push_back(PostQuery::SightTo(belief));
			if (needLine)
			{
				selector.push_back({ [&](const PostCandidate& candidate)
				{
					return FightSkill::LineBlocked(fight, candidate.floor + Up * muzzleHeight, belief) ? 0.0f : 1.0f;
				}, true });
			}
			selector.push_back(PostQuery::CoverFrom(threatEye, openWorth));

			found = PostQuery::Find(cells, selector, post);
			if (found) break;
		}

		if (found) break;
	}

	member.replan = false;
	member.postedAt = now;

	if (found == false) return false;

	member.hasPost = true;
	member.post = post;
	member.postThreat = belief;
	member.order.hasDestination = true;
	member.order.destination = post;
	member.order.hasLook = true;
	member.order.look = belief;
	member.order.cover = checking == false && PostQuery::HasLowCover(post, threatEye);
	return true;
}

// Back-covering pairs (17.6): the members of an organised faction pair up with the nearest unpaired one within reach; each
// of a pair looks behind the other now and then.
void CombatSituation::AssignPartners(NpcDirector& director)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	std::vector<const Npc*> acting;
	for (const SituationMember& member : members)
	{
		if (const Npc* npc = director.FindActing(member.npcId))
			acting.push_back(npc);
	}

	const bool pairs = SquadTraits(acting).organisation >= tuning.pairOrganisation;

	// A partner that is gone, or too far, is no partner.
	for (SituationMember& member : members)
	{
		if (member.order.partner.empty()) continue;

		const Npc* partner = director.FindActing(member.order.partner);
		const SituationMember* other = FindMember(member.order.partner);
		const Npc* self = director.FindActing(member.npcId);

		if (pairs == false || partner == nullptr || other == nullptr || other->order.partner != member.npcId || self == nullptr
			|| glm::distance(self->Position, partner->Position) > tuning.pairRadius * 2.0f)
		{
			member.order.partner.clear();
		}
	}

	if (pairs == false) return;

	for (SituationMember& member : members)
	{
		if (member.order.partner.empty() == false || member.order.role == NpcRole::AlarmRunner) continue;

		const Npc* self = director.FindActing(member.npcId);
		if (self == nullptr) continue;

		SituationMember* best = nullptr;
		float bestDistance = tuning.pairRadius;

		for (SituationMember& other : members)
		{
			if (&other == &member || other.order.partner.empty() == false || other.order.role == NpcRole::AlarmRunner) continue;

			const Npc* partner = director.FindActing(other.npcId);
			if (partner == nullptr) continue;

			const float distance = glm::distance(self->Position, partner->Position);
			if (distance < bestDistance)
			{
				bestDistance = distance;
				best = &other;
			}
		}

		if (best != nullptr)
		{
			member.order.partner = best->npcId;
			best->order.partner = member.npcId;
		}
	}
}

// ── Reach, officer, individuals ─────────────────────────────────────────────────────────────────────────────────

// Whether the target can be walked to: its believed place is on the navigation grid (not high above it) and somebody has a path
// there. A target that has not been reachable for a while is on a roof, a ledge, up in the air: it is shot at and flushed out,
// not run to (17.7).
void CombatSituation::UpdateReach(NpcDirector& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	if (now < nextReachAt) return;
	nextReachAt = now + tuning.reachInterval;

	bool reachable = false;
	const int cell = NavGrid::FindCell(belief, tuning.unreachableHeight);

	if (cell >= 0)
	{
		const glm::vec3 floor = NavGrid::GetCell(cell).floor;
		const Npc* nearest = nullptr;
		float best = 1.0e9f;

		for (const SituationMember& member : members)
		{
			const Npc* npc = director.FindActing(member.npcId);
			if (npc == nullptr) continue;

			const float distance = Flat(npc->Position, belief);
			if (distance < best)
			{
				best = distance;
				nearest = npc;
			}
		}

		float length = 0.0f;
		reachable = nearest == nullptr || PathLength(nearest->Position, floor, length);
	}

	if (reachable)
	{
		unreachableSince = -1.0;
		unreachable = false;
		return;
	}

	if (unreachableSince < 0.0)
		unreachableSince = now;

	unreachable = now - unreachableSince >= tuning.unreachableAfter;
}

// Killing the officer breaks the squad's order for a while (17.10): noticed when the officer of the fight cannot act any more.
void CombatSituation::TrackOfficer(NpcDirector& director, double now)
{
	if (officerId.empty() == false)
	{
		if (director.FindActing(officerId) == nullptr)
		{
			individualsUntil = now + NpcSituationTuning::Get().combat.officerDownTime;
			officerId.clear();
		}
		return;
	}

	for (const SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc != nullptr && npc->GetProfile().officer)
			officerId = member.npcId;
	}
}

void CombatSituation::DropExclusiveRoles()
{
	for (SituationMember& member : members)
	{
		const NpcRole role = member.order.role;
		if (role == NpcRole::Shooter || role == NpcRole::Approacher || role == NpcRole::Flanker || role == NpcRole::Thrower)
		{
			member.order = NpcOrder();
			member.hasPost = false;
			member.replan = true;
		}
	}
}

// ── Blades ──────────────────────────────────────────────────────────────────────────────────────────────────────

// The MeleeAttack tokens (17.8): the blade fighters nearest to the target that it is looking at, one (two on hard); nobody
// swings at a target that cannot be reached. One token holder at a time is let go: the swings are at least the gap apart and
// no second one starts while one is in its commit. As individuals, every blade fighter swings when it likes.
void CombatSituation::AssignMelee(NpcDirector& director, double now, bool individuals)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;
	const int maxTokens = std::max(1, tuning.meleeAttackers + NpcDifficulty::Get().extraAttackers);

	const Entity* target = Level::Current ? Level::Current->FindEntityWithId(subject) : nullptr;

	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		const bool blade = npc != nullptr && IsBlade(*npc);

		if (member.order.role == NpcRole::MeleeAttacker && (blade == false || unreachable))
			member.order.role = NpcRole::None;

		member.order.attackGo = individuals && member.order.role == NpcRole::MeleeAttacker;

		if (individuals && blade && unreachable == false && member.order.role == NpcRole::None)
		{
			member.order.role = NpcRole::MeleeAttacker;
			member.order.attackGo = true;
		}
	}

	if (individuals || unreachable) return;

	// A holder the player no longer faces, and who is not in a blow, gives its token to a blade he does face: no swing starts off-screen,
	// and the one who would have swung must not hold the fight up from behind him.
	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (member.order.role != NpcRole::MeleeAttacker || npc == nullptr || target == nullptr) continue;
		if (npc->GetBody().Melee().Phase() != MeleePhase::Idle || FightSkill::OutsideView(*target, npc->Position, npc->GetProfile().melee.viewAngle) == false) continue;

		bool facedInstead = false;
		for (const SituationMember& other : members)
		{
			const Npc* candidate = director.FindActing(other.npcId);
			facedInstead |= other.order.role == NpcRole::None && candidate != nullptr && IsBlade(*candidate) && candidate->GetMind().Sees(subject) &&
				FightSkill::OutsideView(*target, candidate->Position, candidate->GetProfile().melee.viewAngle) == false;
		}

		if (facedInstead)
		{
			member.order = NpcOrder();
			member.hasRing = false;
		}
	}

	while (CountRole(members, NpcRole::MeleeAttacker) < maxTokens)
	{
		SituationMember* best = nullptr;
		float bestScore = 1.0e9f;

		for (SituationMember& member : members)
		{
			const Npc* npc = director.FindActing(member.npcId);
			if (member.order.role != NpcRole::None || npc == nullptr || IsBlade(*npc) == false) continue;

			// The ones the player is looking at first (a swing never starts outside his view), then the nearest.
			const bool outside = target != nullptr && FightSkill::OutsideView(*target, npc->Position, npc->GetProfile().melee.viewAngle);
			const float score = Flat(npc->Position, belief) + (outside ? 1000.0f : 0.0f) + (npc->GetMind().Sees(subject) ? 0.0f : 500.0f);

			if (score < bestScore)
			{
				bestScore = score;
				best = &member;
			}
		}

		if (best == nullptr) break;

		best->order = NpcOrder();
		best->order.role = NpcRole::MeleeAttacker;
		best->hasPost = false;
		best->hasRing = false;
	}

	// The next swing: when the gap since the last start has passed and no blow is on its way to landing.
	bool busy = false;
	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || member.order.role != NpcRole::MeleeAttacker) continue;

		const MeleePhase phase = npc->GetBody().Melee().Phase();
		busy |= phase == MeleePhase::Windup || phase == MeleePhase::Commit || phase == MeleePhase::Active;
		nextAttackAt = std::max(nextAttackAt, npc->GetBody().Melee().Stats().lastStart + tuning.attackGap);
	}

	if (busy || now < nextAttackAt) return;

	SituationMember* next = nullptr;
	float nextDistance = 1.0e9f;
	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || member.order.role != NpcRole::MeleeAttacker) continue;

		const float distance = Flat(npc->Position, belief);
		if (distance < nextDistance)
		{
			nextDistance = distance;
			next = &member;
		}
	}

	if (next != nullptr)
		next->order.attackGo = true;
}

// The ring round the target (17.8): each blade fighter that waits its turn has a place on it, 2.5 to 3.5 m from the target, as far
// round from the others as there is room for. A place is kept until the target has moved more than 1.5 m, or somebody
// stands on it: no jitter.
void CombatSituation::AssignRing(NpcDirector& director)
{
	const NpcMeleeTuning* melee = nullptr;

	for (const SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc != nullptr && IsBlade(*npc))
			melee = &npc->GetProfile().melee;
	}

	if (melee == nullptr) return;

	// Where the others stand on the ring now (the attacker's bearing counts too: nobody takes its side).
	std::vector<float> taken;
	for (const SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || IsBlade(*npc) == false) continue;

		if (member.order.role == NpcRole::MeleeAttacker)
		{
			const glm::vec3 away = MathHelper::XZ(npc->Position - belief);
			taken.push_back(glm::degrees(std::atan2(away.x, away.z)));
		}
		else if (member.hasRing)
		{
			taken.push_back(member.ringAngle);
		}
	}

	auto gap = [&](float angle) {
		float smallest = 360.0f;
		for (const float other : taken)
		{
			float difference = std::fabs(std::fmod(angle - other, 360.0f));
			if (difference > 180.0f) difference = 360.0f - difference;
			smallest = std::min(smallest, difference);
		}
		return smallest;
	};

	int index = 0;
	for (SituationMember& member : members)
	{
		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr || IsBlade(*npc) == false) continue;

		++index;

		if (member.order.role == NpcRole::MeleeAttacker || hidden)
		{
			member.hasRing = false;
			member.order.hasDestination = false;
			continue;
		}

		bool blocked = false;
		for (const SituationMember& other : members)
		{
			const Npc* standing = other.npcId == member.npcId ? nullptr : director.FindActing(other.npcId);
			if (member.hasRing && standing != nullptr && Flat(standing->Position, member.order.destination) < 0.8f)
				blocked = true;
		}

		if (member.hasRing && blocked == false && Flat(member.ringCentre, belief) <= 1.5f) continue;

		// The bearing with the most room, tried a step at a time round the circle; its radius alternates within the ring.
		float bestAngle = 0.0f;
		float bestGap = -1.0f;
		for (float angle = 0.0f; angle < 360.0f; angle += 30.0f)
		{
			const float room = gap(angle + 15.0f * static_cast<float>(index % 2));
			if (room > bestGap)
			{
				bestGap = room;
				bestAngle = angle + 15.0f * static_cast<float>(index % 2);
			}
		}

		const float radius = melee->ringMin + (melee->ringMax - melee->ringMin) * static_cast<float>(index % 3) * 0.5f;
		const float radians = glm::radians(bestAngle);
		const glm::vec3 spot = belief + glm::vec3(std::sin(radians), 0.0f, std::cos(radians)) * radius;

		const int cell = NavGrid::FindCell(spot, 1.5f);
		if (cell < 0)
		{
			member.hasRing = false;
			member.order.hasDestination = false;
			continue;
		}

		member.hasRing = true;
		member.ringCentre = belief;
		member.ringAngle = bestAngle;
		member.order.hasDestination = true;
		member.order.destination = NavGrid::GetCell(cell).floor;
		taken.push_back(bestAngle);
	}
}

// ── Throwers ────────────────────────────────────────────────────────────────────────────────────────────────────

// A thrower is sent when the target hides for long enough (it camps) or sits where nobody can walk to (17.7): the one with the
// sticks and the nearest range, as long as nobody of the squad stands where the blast would reach. One throw per cooldown.
void CombatSituation::AssignThrower(NpcDirector& director, double now, bool seen)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Thrower) continue;

		if (director.FindActing(member.npcId) == nullptr || now - member.throwStarted > tuning.throwMaxTime)
		{
			member.order = NpcOrder();
			member.hasPost = false;
		}
	}

	if (now < nextThrowAt || CountRole(members, NpcRole::Thrower) > 0) return;

	SituationMember* best = nullptr;
	float bestScore = 1.0e9f;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::None && member.order.role != NpcRole::Released) continue;

		const Npc* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		const NpcThrowTuning& throwing = npc->GetProfile().fight.throwing;
		const NpcFightStats* stats = npc->GetFightStats();
		if (throwing.enabled == false || (stats != nullptr && stats->throwStock == 0)) continue;

		const bool camping = (hidden && unseenFor >= throwing.campAfter) || (unreachable && seen);
		if (camping == false) continue;

		// Nobody of the squad where the blast would reach.
		bool alliesClear = true;
		for (const SituationMember& other : members)
		{
			const Npc* ally = director.FindActing(other.npcId);
			if (ally != nullptr && Flat(ally->Position, belief) < throwing.blastRadius + throwing.allyMargin)
				alliesClear = false;
		}
		if (alliesClear == false) continue;

		const float score = std::abs(Flat(npc->Position, belief) - (throwing.minRange + throwing.maxRange) * 0.5f);
		if (score < bestScore)
		{
			bestScore = score;
			best = &member;
		}
	}

	if (best == nullptr) return;

	best->order = NpcOrder();
	best->order.role = NpcRole::Thrower;
	best->hasPost = false;
	best->replan = true;
	best->throwStarted = now;
}

// Two fights that were apart are one (10.1): the older fight, the newer sight. The belief is the freshest record among the pooled members at the next step.
void CombatSituation::Absorb(const NpcSituation& other)
{
	NpcSituation::Absorb(other);

	const CombatSituation& fight = static_cast<const CombatSituation&>(other);

	if (fight.hasSeenAt && (hasSeenAt == false || fight.lastSeen > lastSeen))
	{
		hasSeenAt = true;
		seenAt = fight.seenAt;
	}

	openedAt = std::min(openedAt, fight.openedAt);
	lastSeen = std::max(lastSeen, fight.lastSeen);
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
