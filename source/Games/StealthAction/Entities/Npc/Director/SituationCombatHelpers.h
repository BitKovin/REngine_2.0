#pragma once

// The few helpers that more than one part of the combat situation uses: the flat distance between two places, the
// count of a role in the squad, the traits of a faction and of the squad, the walk between two places, and whether
// a fighter has a blade out.

#include "NpcSituation.h"

#include "../Npc.h"

#include <MathHelper.hpp>
#include <Navigation/Navigation.hpp>

#include <algorithm>

namespace
{
	inline const glm::vec3 Up(0.0f, 1.0f, 0.0f);

	inline float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	inline int CountRole(const std::vector<SituationMember>& members, NpcRole role)
	{
		return static_cast<int>(std::count_if(members.begin(), members.end(), [&](const SituationMember& m) { return m.order.role == role; }));
	}

	inline const NpcFactionTraits& TraitsOf(const Npc& npc)
	{
		return NpcFactionTable::TraitsOf(npc.GetFractionTag());
	}

	// The traits of the squad: what its members are like on the whole.
	inline NpcFactionTraits SquadTraits(const std::vector<const Npc*>& npcs)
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
	inline bool PathLength(const glm::vec3& from, const glm::vec3& to, float& length)
	{
		bool reached = false;
		const std::vector<glm::vec3> path = NavigationSystem::FindSimplePath(from, to, 1.0f, &reached, false);
		if (reached == false || path.empty()) return false;

		length = glm::distance(from, path.front());
		for (size_t i = 1; i < path.size(); ++i)
			length += glm::distance(path[i - 1], path[i]);
		return true;
	}

	// A blade fighter takes its place on the ring and waits for its swing; a gunman with a sword out is one too.
	inline bool IsBlade(const Npc& npc)
	{
		return npc.GetProfile().melee.attacks.count("slash") > 0 && (npc.GetProfile().fight.shoots == false || npc.MeleeDrawn());
	}

	// The blade reaches this much past its attack range - the same share MeleeSkill's AttackReach uses - so a fighter within it is "in
	// reach" of the target and gets to swing whatever the player looks at (17.8).
	inline constexpr float ReachMargin = 0.3f;

	// Whether a blade fighter can reach `where` from where it stands: within its attack range plus the margin.
	inline bool InReach(const Npc& npc, const glm::vec3& where)
	{
		return Flat(npc.Position, where) <= npc.GetProfile().melee.attackRange + ReachMargin;
	}
}
