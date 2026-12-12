// Fear (NPC_AI_DESIGN.md 14.1 and 6.5): the reactions to a shot, a blast or violence, and the morale of the
// NPC among the hostiles and the friends around it.

#include "NpcMind.h"
#include "NpcMindHelpers.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <Physics.h>

#include "../Body/NpcDodge.h"
#include "../../AreaZone.h"
#include "../../Npc.h"
#include "../../Director/NpcDirector.h"

#include <Entities/Player/Weapons/Projectiles/ThrownProjectileBase.h>

#include <RandomHelper.h>

#include <algorithm>

// ── Reaction ────────────────────────────────────────────────────────────────────────────────────────────────────

// An event it will react to: at once for a role with no delay (a guard), else after `delayBase + delayPerMetre x distance + random(delaySpread)`
// seconds, during which it stands startled and turns to the place (14.1).
void NpcMind::React(ReactionKind kind, const vec3& origin, const std::string& subject, float amount, double now)
{
	const NpcReactTuning& react = profile->react;

	Reaction reaction;
	reaction.kind = kind;
	reaction.origin = origin;
	reaction.subject = subject;
	reaction.amount = amount;

	const double delay = react.delayBase + react.delayPerMetre * Flat(position, origin) + RandomHelper::RandomFloat() * react.delaySpread;
	reaction.due = now + delay;

	if (delay <= 0.0)
	{
		ApplyReaction(reaction, now);
		return;
	}

	if (now >= startledUntil)
		startlePoint = origin;
	startledUntil = std::max(startledUntil, reaction.due);

	reactions.push_back(std::move(reaction));
}

// Violence seen (or told of by a witness) frightens as much as the profile says; once is enough until it has happened.
void NpcMind::FearViolence(const std::string& culprit, const vec3& where, double now)
{
	if (fear >= profile->fear.violence) return;

	for (const Reaction& reaction : reactions)
	{
		if (reaction.kind == ReactionKind::Violence) return;
	}

	React(ReactionKind::Violence, where, culprit, 0.0f, now);
}

void NpcMind::ResolveReactions(double now)
{
	if (reactions.empty()) return;

	std::vector<Reaction> due;
	for (size_t i = 0; i < reactions.size();)
	{
		if (reactions[i].due <= now)
		{
			due.push_back(std::move(reactions[i]));
			reactions.erase(reactions.begin() + static_cast<std::ptrdiff_t>(i));
		}
		else
		{
			++i;
		}
	}

	for (const Reaction& reaction : due)
		ApplyReaction(reaction, now);
}

// What it makes of what happened, by the threat to itself (14.1): the shooter in view, a shot from close by or a blast near it is a panic; a shot or a
// blast that it only heard from farther away is a scare, and it freezes and looks at the place for a moment.
void NpcMind::ApplyReaction(const Reaction& reaction, double now)
{
	const NpcFearRules& rules = profile->fear;
	const NpcReactTuning& react = profile->react;
	const float distance = Flat(position, reaction.origin);

	switch (reaction.kind)
	{
	case ReactionKind::Violence:
		fear = std::max(fear, rules.violence);
		break;

	case ReactionKind::Scream:
		fear = std::min(1.0f, fear + reaction.amount);
		break;

	case ReactionKind::Gunshot:
	{
		const NpcRecord* shooter = reaction.subject.empty() ? nullptr : memory.Find(reaction.subject, NpcRecordKind::Person);
		const bool seen = shooter != nullptr && now - shooter->lastSeen <= react.seenWindow;

		if (seen || (react.nearGunfire > 0.0f && distance <= react.nearGunfire))
		{
			fear = std::max(fear, rules.violence);
		}
		else if (distance <= rules.alarmRange)
		{
			fear = std::min(1.0f, fear + rules.alarmSound);
			frozenUntil = now + react.freezeTime;
			freezePoint = reaction.origin;
		}
		break;
	}

	case ReactionKind::Blast:
		if (react.blastReach > 0.0f && distance <= react.blastReach * react.blastMargin)
		{
			fear = std::max(fear, rules.violence);
		}
		else
		{
			fear = std::min(1.0f, fear + rules.alarmSound);
			frozenUntil = now + react.freezeTime;
			freezePoint = reaction.origin;
		}
		break;
	}
}

bool NpcMind::Startled(double now, vec3& at) const
{
	at = startlePoint;
	return now < startledUntil;
}

bool NpcMind::Frozen(double now, vec3& at) const
{
	at = freezePoint;
	return now < frozenUntil;
}

bool NpcMind::HerdDirection(double now, vec3& direction) const
{
	vec3 sum = vec3(0.0f);

	for (const Panicker& panicker : panickers)
	{
		if (now - panicker.seen <= profile->react.herdMemory && glm::length(panicker.heading) > 0.8f)
			sum += glm::normalize(panicker.heading);
	}

	if (glm::length(sum) < 0.01f) return false;

	direction = glm::normalize(sum);
	return true;
}

// The hostile is its own subject; a sound is the one who made it ("sound:gunshot:<who>"), so what is heard and what is seen of one danger meet.
std::string NpcMind::DangerSubject(const NpcRecord& record)
{
	if (record.kind != NpcRecordKind::Event || record.subject.rfind("sound:", 0) != 0) return record.subject;

	const size_t colon = record.subject.find(':', 6);
	return colon == std::string::npos ? record.subject : record.subject.substr(colon + 1);
}

// ── Morale ──────────────────────────────────────────────────────────────────────────────────────────────────────

// More hostiles in view than friends frighten, an officer close by steadies (6.5); fear that passes the break level breaks the
// nerve (17.10) and falling to the rally level mends it. A hostile that has left a surrendered NPC alone for long enough lets it go.
void NpcMind::UpdateMorale(float dt, double now)
{
	const NpcMoraleTuning& tuning = profile->morale;

	if (hostilesSeen > 1 + alliesSeen)
		fear += tuning.outnumbered * dt;
	if (officerNear)
		fear -= tuning.officerCalm * dt;
	fear = std::clamp(fear, 0.0f, 1.0f);

	if (tuning.fearless)
	{
		morale = NpcMorale::Steady;
		return;
	}

	const NpcMorale before = morale;

	if (fear >= tuning.breakAt)
		morale = NpcMorale::Broken;
	else if (morale == NpcMorale::Broken && fear > tuning.rallyAt)
		morale = NpcMorale::Broken;
	else
		morale = fear >= tuning.shakenAt ? NpcMorale::Shaken : (fear >= tuning.uneasyAt ? NpcMorale::Uneasy : NpcMorale::Steady);

	if (morale == NpcMorale::Broken && before != NpcMorale::Broken && tuning.panics)
		Scream(now);

	// Afraid: when it was, and of what place (14.2): the calm timer and the way it keeps clear of it afterwards.
	if (profile->calm.calmTime > 0.0f && fear >= profile->calm.calmBelow)
	{
		scaredAt = now;

		if (const NpcRecord* danger = Danger(now))
		{
			hasAvoid = true;
			avoidPlace = danger->position;
			avoidAt = now;
		}
		else if (panickersSeen > 0)
		{
			hasAvoid = true;
			avoidPlace = panickerAt;
			avoidAt = now;
		}
	}

	// Let go by the one it gave itself up to: it was spared, and what it knows is for the guards (17.10).
	if (surrendered && (morale != NpcMorale::Broken || now - lastHostileTime > tuning.spareAfter))
	{
		surrendered = false;
		reportDue = true;
	}
}
