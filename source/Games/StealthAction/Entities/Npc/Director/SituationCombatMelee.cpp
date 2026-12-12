// The combat situation, the blades and the throwers: the ring a blade fighter takes its place on and waits for
// its swing, and the one that throws what it has.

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

// ── Blades ──────────────────────────────────────────────────────────────────────────────────────────────────────

// The MeleeAttack tokens (17.8): the blade fighters that can reach the target first, then the ones it is looking at, then the nearest,
// one (two on hard); nobody swings at a target that cannot be reached. A blade in reach always gets to swing, even when the player is
// not looking at it. One token holder at a time is let go: the swings are at least the gap apart and no second one starts while one is
// in its commit. As individuals, every blade fighter swings when it likes.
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

	if (individuals == false && unreachable == false)
	{
		// A holder the player no longer faces, and who is not in a blow, gives its token to a blade he does face: no swing starts off-screen,
		// and the one who would have swung must not hold the fight up from behind him. A blade in reach is the exception - it is at his throat,
		// so it keeps its token unless the blade he faces can reach him too.
		for (SituationMember& member : members)
		{
			const Npc* npc = director.FindActing(member.npcId);
			if (member.order.role != NpcRole::MeleeAttacker || npc == nullptr || target == nullptr) continue;
			if (npc->GetBody().Melee().Phase() != MeleePhase::Idle || FightSkill::OutsideView(*target, npc->Position, npc->GetProfile().melee.viewAngle) == false) continue;

			const bool holderInReach = InReach(*npc, belief);

			bool facedInstead = false;
			for (const SituationMember& other : members)
			{
				const Npc* candidate = director.FindActing(other.npcId);
				if (other.order.role != NpcRole::None || candidate == nullptr || IsBlade(*candidate) == false) continue;
				if (candidate->GetMind().Sees(subject) == false) continue;
				if (FightSkill::OutsideView(*target, candidate->Position, candidate->GetProfile().melee.viewAngle)) continue;
				if (holderInReach && InReach(*candidate, belief) == false) continue;

				facedInstead = true;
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

				// The ones that can reach him first, then the ones the player is looking at, then the nearest.
				const bool outside = target != nullptr && FightSkill::OutsideView(*target, npc->Position, npc->GetProfile().melee.viewAngle);
				const float score = (InReach(*npc, belief) ? 0.0f : 10000.0f) + (outside ? 1000.0f : 0.0f)
					+ (npc->GetMind().Sees(subject) ? 0.0f : 500.0f) + Flat(npc->Position, belief);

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
	}

	// A blade in reach swings whatever the player looks at (17.8): the token holders that are in reach are told so when no holder in reach is
	// in his view (that one swings anyway), and every other member is not.
	bool anyInReachInView = false;
	for (const SituationMember& member : members)
	{
		const Npc* npc = member.order.role == NpcRole::MeleeAttacker ? director.FindActing(member.npcId) : nullptr;
		if (npc == nullptr || InReach(*npc, belief) == false) continue;
		if (target != nullptr && FightSkill::OutsideView(*target, npc->Position, npc->GetProfile().melee.viewAngle) == false)
			anyInReachInView = true;
	}

	for (SituationMember& member : members)
	{
		const Npc* npc = member.order.role == NpcRole::MeleeAttacker ? director.FindActing(member.npcId) : nullptr;
		member.order.attackUnseen = npc != nullptr && InReach(*npc, belief) && anyInReachInView == false;
	}

	if (individuals || unreachable) return;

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
