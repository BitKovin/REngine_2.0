// The combat situation, the posts: where a member stands and whether its post is still a good one, how the
// ground round the believed place is reached, and what the officer and the individuals do.

#include "NpcSituation.h"
#include "SituationCombatHelpers.h"

#include "NpcDirector.h"
#include "../AlarmPoint.h"
#include "../Npc.h"
#include "../Brain/Skills/SkillFight.h"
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
	bool IsFighterRole(NpcRole role)
	{
		return role == NpcRole::None || role == NpcRole::Shooter || role == NpcRole::Approacher || role == NpcRole::Thrower || role == NpcRole::Regainer;
	}

	// The check of a target that is in view and cannot be hit from where the gun stands: it is sent to a post with a clear line, round the cover (17.7).
	bool ChecksFromPost(const SituationMember& member)
	{
		return member.order.role == NpcRole::Checker && member.blockedCheck;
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
