#pragma once

// The few helpers that more than one part of NpcMind uses: the flat distance between two places, and the tags
// that mark a record as an illegal weapon, a violent crime, a body that is carried or a trespasser.

#include <Helpers/JsonHelper.hpp>
#include <MathHelper.hpp>

namespace
{
	inline const hashed_string TagIllegalWeapon("illegal_weapon");
	inline const hashed_string TagViolence("violentCrime");
	inline const hashed_string TagCarrying("carrying_body");
	inline const hashed_string TagTrespassing("trespassing");
	inline const hashed_string TagSuspicious("suspicious");

	inline float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}
}
