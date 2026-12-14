#pragma once

// What a neutral NPC can see a stranger do (the old crimes): the worst one decides how fast its awareness of him fills, and
// whether he becomes a hostile or a matter for words. Nobody else fills the meter of an NPC that is neutral to him.
enum class Crime : int
{
	None,
	Trespassing,       // where he may not be (the player's trespassing tag, a restricted zone): words first
	WeaponHolding,     // a weapon drawn where that is not allowed: words first
	WeaponFireSound,   // beside a shot it heard a moment ago
	WeaponFireAttack,  // near where it was shot at from
	NearBody,          // beside a body it can see, or carrying one
	WeaponFire         // seen doing violence
};

// How fast the meter fills for the crime (1: as fast as for a known hostile).
inline float CrimeDetectionSpeed(Crime crime)
{
	switch (crime)
	{
	case Crime::WeaponFire:
	case Crime::NearBody: return 5.0f;
	case Crime::WeaponFireAttack: return 3.0f;
	case Crime::WeaponFireSound: return 1.5f;
	case Crime::WeaponHolding: return 1.0f;
	case Crime::Trespassing: return 0.63f;
	default: return 0.0f;
	}
}

// Whether the crime makes him a hostile at once (the others are for words while the NPC is calm).
inline bool CrimeIsViolent(Crime crime)
{
	return crime >= Crime::WeaponFireSound;
}
