#pragma once

// Blows (NPC_AI_DESIGN.md §17.8). One NPC's melee moves: a slow, readable wind-up, a commit after which it no longer turns, a
// blade that sweeps an arc in front of it for a moment, and a recovery that is open to punishment. The skills ask for an attack
// through the BodyIntent; this class runs it, and also holds the guard stance that stops frontal blows.
//
// The times of a swing come from the attack data, in real seconds, so a swing is the same whether or not the model is on
// screen.

#include "../NpcTuning.h"

#include <atomic>
#include <map>
#include <string>

class NpcBase;
struct BodyIntent;

enum class MeleePhase : int
{
	Idle,
	Windup,      // turns toward the target, slowly
	Commit,      // no longer turns: the blow is on its way
	Active,      // the blade is live
	Recovery     // open to punishment
};

inline const char* MeleePhaseName(MeleePhase phase)
{
	switch (phase)
	{
	case MeleePhase::Windup: return "windup";
	case MeleePhase::Commit: return "commit";
	case MeleePhase::Active: return "active";
	case MeleePhase::Recovery: return "recovery";
	default: return "idle";
	}
}

// What the tests check the rules of 17.8 by.
struct NpcMeleeStats
{
	int attacks = 0;
	int hits = 0;                  // blows that reached the target
	int blockedByTarget = 0;       // ... that the target blocked
	int parried = 0;               // ... that the target parried
	int blockedHits = 0;           // blows the NPC itself stopped with its guard
	int guardBreaks = 0;
	int guards = 0;                // times it raised its guard
	double lastStart = -1.0e9;
	float yawDriftAfterCommit = 0.0f;   // the most the body turned between the commit and the end of the swing (degrees)
};

class NpcMelee
{
public:

	void Setup(const NpcProfile* newProfile) { profile = newProfile; }

	MeleePhase Phase() const { return phase; }
	bool Busy() const { return phase != MeleePhase::Idle; }
	bool Committed() const { return phase == MeleePhase::Commit || phase == MeleePhase::Active; }
	const std::string& Attack() const { return attackKey; }

	// The NPC has this attack and its cooldown has run out.
	bool Ready(const std::string& attack, double now) const;

	// Starts the attack the intent asks for, runs the one under way, and shapes the intent the body applies: no walking while
	// a blow is on, turning at the wind-up rate and then not at all. Worker thread.
	void Update(NpcBase& npc, BodyIntent& intent, double now);

	// A hit that stuns: the blow is dropped.
	void Cancel(NpcBase& npc);

	// The target parried the blow: the NPC is stunned (read once).
	bool TakeParried() { return parried.exchange(false); }

	// ── The guard (main thread: it is asked when a blow arrives) ───────────────────────────────────────────────────────

	bool Guarding() const { return guarding; }

	enum class Block { None, Blocked, Broken };

	// A blow of `damage` arrives from the front while the guard is up: stopped, or it breaks the guard (the third blocked hit, or
	// one heavy hit).
	Block TryBlock(float damage);

	const NpcMeleeStats& Stats() const { return stats; }

private:

	const NpcProfile* profile = nullptr;

	MeleePhase phase = MeleePhase::Idle;
	std::string attackKey;
	const NpcMeleeAttack* attack = nullptr;
	double startedAt = 0.0;
	float commitAt = 0.0f;           // seconds into the blow: it no longer turns...
	float activeFrom = 0.0f;         // ...the blade can land...
	float activeTo = 0.0f;
	float endAt = 0.0f;              // ...and the clip is over
	std::string targetId;
	bool hitDone = false;
	bool hasPreviousTip = false;
	vec3 previousTip = vec3();
	float commitYaw = 0.0f;
	std::map<std::string, double> nextUse;

	std::atomic<bool> parried{ false };
	std::atomic<bool> guarding{ false };
	std::atomic<int> blockedInGuard{ 0 };

	NpcMeleeStats stats;

	void Start(NpcBase& npc, const BodyIntent& intent, double now);
	void TimeTheBlow(NpcBase& npc);
	void Sweep(NpcBase& npc, double activeFraction);
	void Land(NpcBase& npc, const vec3& point, const std::string& bone);
};
