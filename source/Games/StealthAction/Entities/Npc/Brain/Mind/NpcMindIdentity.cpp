// Who somebody is (NPC_AI_DESIGN.md 6.3 and 16): the greeting, the face a person wears, the copy and the
// possessed, the accusation, and the stance the mind takes on a stranger in view.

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

namespace
{
	const hashed_string TagClimbing("climbing");
}

// An acquaintance greets the person it knows when it comes close, and notes it when that person walks past without stopping (16.3).
void NpcMind::Greet(Persona& persona, const ObservationTarget& target, float distance, double now)
{
	persona.acquainted = persona.known != nullptr && persona.known->IsKnownBySquad(squad);
	if (persona.acquainted == false || alert >= NpcAlert::Alarmed) return;

	const NpcIdentityTuning& tuning = NpcPerceptionTuning::Get().identity;
	Greeting& greeting = greetings[persona.id];

	if (distance <= tuning.greetRadius && now >= greeting.nextAt)
	{
		greeting.started = now;
		greeting.nextAt = now + tuning.greetPause;
		greeting.answered = false;
		Bark("greet");
	}

	const bool waiting = now - greeting.started <= tuning.greetTime;
	if (waiting && (target.motion == TargetMotion::Still || target.motion == TargetMotion::CrouchStill))
		greeting.answered = true;

	persona.unanswered = waiting == false && greeting.answered == false && now < greeting.nextAt;
}

bool NpcMind::IdentityIs(const std::string& id, const char* detail) const
{
	const NpcRecord* record = memory.Find(id, NpcRecordKind::Identity);
	return record != nullptr && record->detail == detail;
}

// What it knows of who somebody is: "blown" (the face or the identity is not what it seems: the one who wears it is a hostile) or "possessed"
// (the body is somebody else's). It is news: what it tells, the others are told too (16.4).
void NpcMind::MarkIdentity(const std::string& id, const char* detail, double now)
{
	if (id.empty()) return;

	NpcRecord record;
	record.subject = id;
	record.kind = NpcRecordKind::Identity;
	record.position = position;
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.detail = detail;
	memory.Remember(record);
}

// The face the player is wearing, seen: if the real person turns up while it is still remembered (awake, or as a body), the face is false (16.4).
void NpcMind::NoteWorn(const std::string& id, double now)
{
	NpcRecord record;
	record.subject = "worn:" + id;
	record.kind = NpcRecordKind::Identity;
	record.position = position;
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.detail = "worn";
	memory.Remember(record);
}

void NpcMind::CheckCopy(const std::string& id, double now)
{
	const NpcRecord* worn = memory.Find("worn:" + id, NpcRecordKind::Identity);
	if (worn == nullptr) return;

	if (now - worn->time <= NpcPerceptionTuning::Get().identity.copyMemory)
		MarkIdentity(id, "blown", now);

	memory.Forget("worn:" + id, NpcRecordKind::Identity);
}

// It saw somebody do what only a hostile does, at a place it could see: it is a hostile for it from now on, where it was seen.
void NpcMind::Accuse(const std::string& subject, const vec3& where, double now)
{
	NpcRecord record;
	record.subject = subject;
	record.kind = NpcRecordKind::Person;
	record.position = where;
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.detail = "hostile";
	memory.Remember(record);

	Escalate(subject);
}

// A power seen (16.5, 16.6): fear (more of it for somebody who does not know what it was), a crime on the name of whoever did it, the area
// on alert, and what it says of who is who. Whoever did it is a hostile for the witness; the host that was entered is the intruder
// for it, and the one that was left is not.
void NpcMind::ReactToPower(const NpcWitnessed& seen, double now)
{
	const NpcPowerTuning& powers = NpcPerceptionTuning::Get().powers;
	const bool knows = NpcDirector::LoreOf(faction) != NpcLore::Ignorant;

	RecordCrime("powerUse", seen.identity, seen.where, now);
	fear = std::min(1.0f, fear + (knows ? powers.fearLore : powers.fearIgnorant));
	Bark(knows ? "vampire" : "unnatural");
	RequestAreaEvent(knows ? NpcAreaEvent::Alarm : NpcAreaEvent::Power, seen.where, now);

	Escalate(seen.culprit);

	switch (seen.power)
	{
	case NpcPower::Possession:
		MarkIdentity(seen.victim, "possessed", now);
		Accuse(seen.victim, seen.where, now);
		Bark("possession_seen");
		break;

	case NpcPower::Release:
		// The one that stands there was a victim: the host is no hostile, and what it thought it knew of it is gone.
		memory.Forget(seen.victim, NpcRecordKind::Identity);
		memory.Forget(seen.victim, NpcRecordKind::Person);
		Forgive(seen.victim);
		break;

	case NpcPower::Likeness:
		MarkIdentity(seen.victim, "blown", now);
		break;

	default:
		MarkIdentity(seen.identity, "blown", now);
		break;
	}
}

// A hostile of another faction that is down (dead or out cold) is a hostile no more, and not a body to be found: a fight is not a crime scene
// for the one who was in it (17.10).
void NpcMind::ConfirmDown(const std::string& subject, double now)
{
	memory.Forget(subject, NpcRecordKind::Person);
	Forgive(subject);
	Resolve(subject);

	// It was the last of what it had on its mind: the alarm is over for it.
	if (concerns.empty())
		FinishSearch(now);

	meters.erase(std::remove_if(meters.begin(), meters.end(), [&](const NpcMeter& meter) { return meter.subject == subject; }), meters.end());
}

// What the NPC makes of a stranger in view (6.3, 6.6): a hostile (a known one, one the faction or its standing makes so, one in a hostile zone
// or where strangers are hostile), a trespasser or somebody with a weapon drawn where that is not allowed (a matter for words), or a
// person it knows who is acting out of character (16.3), or nobody.
NpcMind::Stance NpcMind::Judge(const NpcMeter& meter, const Persona& persona, const ObservationTarget& target, const AreaZone* zone, double now) const
{
	const NpcFactionTable& table = NpcFactionTable::Get();
	const NpcIdentityTuning& identity = NpcPerceptionTuning::Get().identity;

	Stance hostile;
	hostile.suspicion = table.suspicion.hostile;

	const bool known = persona.known != nullptr;
	const bool admitted = known && (zone == nullptr || zone->Type() == AreaZoneType::Public || zone->Admits(*persona.known));

	// Already past yellow: it knows what this is (a person it knows, who is where it may be, is only odd: it is asked, below).
	if (meter.value > NpcPerceptionTuning::Get().meter.suspect && admitted == false) return hostile;

	// A face it knows to be false, or a body it knows to be somebody else's (16.4).
	if (IdentityIs(persona.id, "blown") || IdentityIs(persona.id, "possessed")) return hostile;

	const NpcDirector* director = NpcDirector::Get();
	const float standing = director != nullptr ? director->Reputation(persona.id, faction) : 0.0f;
	if (standing <= table.standing.hostileAt) return hostile;

	if (target.HasTag(TagViolence) && (zone == nullptr || zone->Allows("assault") == false)) return hostile;
	if (target.HasTag(TagCarrying) && (zone == nullptr || zone->Allows("bodyCarry") == false)) return hostile;
	if (known && NpcDirector::RelationOf(faction, persona.faction) == NpcRelation::Hostile) return hostile;
	if (zone != nullptr && zone->Type() == AreaZoneType::Hostile && admitted == false) return hostile;

	Stance stance;

	if (zone != nullptr && zone->Type() == AreaZoneType::Restricted && admitted == false)
	{
		// Trespass is for words while the NPC is calm (6.6); one that is alarmed has no time for them.
		if (alert >= NpcAlert::Alarmed) return hostile;

		stance.suspicion = table.suspicion.restricted;
		stance.offence = "trespass";
	}
	else if (known)
	{
		// Somebody it could know, where it may be: only what it does that is not like it. The signals add up (16.3).
		const Npc& who = *persona.known;
		float odd = 0.0f;

		if (alert < NpcAlert::Alarmed && target.motion == TargetMotion::Run && who.InCharacter("run") == false)
			odd += identity.run;
		if ((target.motion == TargetMotion::CrouchWalk || target.motion == TargetMotion::CrouchStill) && who.InCharacter("crouch") == false)
			odd += identity.crouch;
		if (target.HasTag(TagClimbing) && who.InCharacter("climb") == false)
			odd += identity.climb;
		if (target.HasTag(TagIllegalWeapon) && who.InCharacter("weapon") == false)
			odd += identity.weapon;
		if (persona.unanswered)
			odd += identity.unanswered;

		odd = std::min(odd, identity.cap);
		if (persona.acquainted)
			odd *= identity.acquaintance;
		if (NpcDirector::LoreOf(faction) == NpcLore::Rumoured)
			odd *= identity.rumoured;

		stance.suspicion = std::min(odd, 1.0f);
		stance.legit = true;
	}
	else if (zone == nullptr && NpcFactionTable::TraitsOf(faction).strangers == "hostile" && standing < table.standing.friendlyAt)
	{
		return hostile;
	}
	else if (profile->confront.enabled && target.HasTag(TagIllegalWeapon) && (zone == nullptr || zone->Allows("brandish") == false))
	{
		stance.suspicion = table.suspicion.brandish;
		stance.offence = "brandish";
	}

	// It was warned a moment ago and is at it again: no second warning.
	if (stance.offence[0] != '\0')
	{
		const auto warning = warned.find(target.ownerId);
		if (warning != warned.end() && (warning->second.left || now - meter.lastSight > 1.0) && now - warning->second.time <= profile->confront.returnWindow) return hostile;
	}

	return stance;
}
