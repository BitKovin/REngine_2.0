// The combat situation, the roles (NPC_AI_DESIGN.md 17.7): who in the squad sees the target again, walks up on
// it, holds the tokens, pushes forward and flanks, and when a role is let go of.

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

// ── Roles ───────────────────────────────────────────────────────────────────────────────────────────────────────

// Losing sight (17.7): while the target is hidden and not yet lost, a member (`regainers`) moves to see the last known place, or round
// its cover (a post in the open at the regain band with a view of it). Let go of when it is seen again or the fight has lost it.
void CombatSituation::AssignRegain(CombatCoordinator& director, double now)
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
			const NpcBase* npc = director.FindActing(member.npcId);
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
void CombatSituation::AssignCheck(CombatCoordinator& director, double now, bool seen, bool moved)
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
			const NpcBase* npc = director.FindActing(member.npcId);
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
void CombatSituation::AssignStandoff(CombatCoordinator& director, double now, bool seen)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	if (seen == false || seenSince < 0.0 || now - seenSince < tuning.checkStandoffAfter || now < standoffAt) return;
	if (CountRole(members, NpcRole::Checker) > 0) return;

	SituationMember* best = nullptr;
	float nearest = 1.0e9f;

	for (SituationMember& member : members)
	{
		const NpcBase* npc = director.FindActing(member.npcId);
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
void CombatSituation::StepChecker(CombatCoordinator& director, double now, bool seen)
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
void CombatSituation::UpdateApproachMap(CombatCoordinator& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	std::vector<const NpcBase*> acting;
	glm::vec3 centre(0.0f);
	for (const SituationMember& member : members)
	{
		if (const NpcBase* npc = director.FindActing(member.npcId))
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
void CombatSituation::TrackExposure(CombatCoordinator& director, double now)
{
	for (SituationMember& member : members)
	{
		const NpcBase* npc = director.FindActing(member.npcId);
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
void CombatSituation::AssignTokens(CombatCoordinator& director, double now)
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

	auto outsideView = [&](const NpcBase& npc) {
		return target != nullptr && FightSkill::OutsideView(*target, npc.Position, npc.GetProfile().fight.offscreenAngle);
	};

	auto candidate = [&](const SituationMember& member, const NpcBase*& npc) {
		npc = director.FindActing(member.npcId);
		return member.order.role == NpcRole::None && now >= member.noTokenUntil && npc != nullptr
			&& npc->GetProfile().fight.shoots && npc->MeleeDrawn() == false && npc->GetMind().Sees(subject);
	};

	auto betterPlaced = [&]() {
		for (const SituationMember& other : members)
		{
			const NpcBase* npc = nullptr;
			if (candidate(other, npc) && outsideView(*npc) == false) return true;
		}
		return false;
	};

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Shooter) continue;

		const NpcBase* npc = director.FindActing(member.npcId);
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
			const NpcBase* npc = nullptr;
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
void CombatSituation::AssignApproach(CombatCoordinator& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	std::vector<const NpcBase*> acting;
	for (const SituationMember& member : members)
	{
		if (const NpcBase* npc = director.FindActing(member.npcId))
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

			const NpcBase* npc = director.FindActing(member.npcId);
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
void CombatSituation::AssignFlank(CombatCoordinator& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	if (unreachable || now < flankReadyAt || CountRole(members, NpcRole::Flanker) >= tuning.flankers) return;
	if (hidden == false && now - openedAt < tuning.flankAfter) return;
	if (approach.Valid() == false || approach.Lanes().size() < 2) return;

	std::vector<const NpcBase*> acting;
	for (const SituationMember& member : members)
	{
		if (const NpcBase* npc = director.FindActing(member.npcId))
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

		const NpcBase* npc = director.FindActing(member.npcId);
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
void CombatSituation::StepFlankers(CombatCoordinator& director, double now)
{
	const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Flanker) continue;

		const NpcBase* npc = director.FindActing(member.npcId);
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
		if (role == NpcRole::AlarmRunner || role == NpcRole::Flanker || role == NpcRole::Released) continue;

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
