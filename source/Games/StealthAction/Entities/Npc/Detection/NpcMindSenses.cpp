// How the world gets into the mind (NPC_AI_DESIGN.md 4.1 and 6.1): sight, hearing and touch, the
// hazards, the bodies, the objects and the company it makes sense of, and the last place a target was seen.

#include "NpcMind.h"
#include "NpcMindHelpers.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <Physics.h>

#include "../AreaZone.h"
#include "../NpcBase.h"
#include "../Combat/CombatCoordinator.h"

#include <Entities/Player/Weapons/Projectiles/ThrownProjectileBase.h>

#include "../../Player/Player.hpp"
#include "../../Player/Weapons/WeaponFirearm.h"

#include <RandomHelper.h>

#include <algorithm>
#include <cmath>

namespace
{
	// The player holds a gun and looks at the point: within the cone and the range.
	bool PlayerAimsAt(const Entity* target, const vec3& at, float range, float cone)
	{
		const Player* player = dynamic_cast<const Player*>(target);
		if (player == nullptr || dynamic_cast<const WeaponFirearm*>(player->currentWeapon) == nullptr) return false;

		const vec3 eye = player->Position + vec3(0.0f, 0.7f, 0.0f);
		const vec3 toPoint = at - eye;
		const float distance = glm::length(toPoint);
		if (distance < 0.5f || distance > range) return false;

		const float cosine = glm::dot(glm::normalize(MathHelper::GetForwardVector(player->cameraRotation)), toPoint / distance);
		return glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f))) <= cone;
	}

	const hashed_string TagBody("body");
	const hashed_string TagHazard("hazard");
	const hashed_string TagAuthority("authority");

	const hashed_string TagPanicking("panicking");
	const hashed_string TagInTrouble("in_trouble");

	// What scares a civilian (14.1): a gun aimed at it from this close, within this cone; a gunshot or a blast heard this close.
	constexpr float AimedDistance = 10.0f;
	constexpr float AimedCone = 15.0f;
	constexpr float GunshotPanicRange = 25.0f;
	constexpr float BlastPanicRange = 60.0f;

	float MotionFactor(TargetMotion motion, const NpcMeterTuning& tuning)
	{
		switch (motion)
		{
		case TargetMotion::Still: return tuning.motionStill;
		case TargetMotion::Run: return tuning.motionRun;
		case TargetMotion::CrouchWalk: return tuning.motionCrouchWalk;
		case TargetMotion::CrouchStill: return tuning.motionCrouchStill;
		default: return tuning.motionWalk;
		}
	}

	// The faction of the NPC with this id ("" for anything that is not one).
	std::string FactionOf(const std::string& id)
	{
		if (Level::Current == nullptr) return std::string();

		const NpcBase* npc = dynamic_cast<const NpcBase*>(Level::Current->FindEntityWithId(id));
		return npc != nullptr ? npc->GetFractionTag() : std::string();
	}

	const NpcBase* FindNpc(const std::string& id)
	{
		return Level::Current != nullptr ? dynamic_cast<const NpcBase*>(Level::Current->FindEntityWithId(id)) : nullptr;
	}
}

void NpcMind::SenseSight(const Observer& observer, float dt, double now, const NpcPerceptionTuning& tuning)
{
	for (const SightResult& result : observer.sightResults)
	{
		if (result.target == nullptr) continue;

		const ObservationTarget& target = *result.target;

		if (target.HasTag(TagBody)) { SenseBody(result, dt, now, tuning); continue; }
		if (target.HasTag(TagHazard)) { SenseHazard(result, now); continue; }

		inView.push_back(target.ownerId);

		// Somebody to size up (the player, or an NPC of a faction hostile to its own), or a friend.
		const NpcBase* who = target.npc ? FindNpc(target.ownerId) : nullptr;
		const bool subject = target.npc ? who != nullptr && CombatCoordinator::RelationOf(faction, who->GetFractionTag()) == NpcRelation::Hostile : IsPlayer(target.ownerId);
		if (subject == false)
		{
			if (target.npc)
				SenseCompany(result, now);
			continue;
		}

		SenseSubject(result, who, dt, now, tuning);
	}
}

// What it makes of somebody in sight, and how its awareness of it fills (6.2): the player or a hostile of another faction.
void NpcMind::SenseSubject(const SightResult& result, const NpcBase* who, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const NpcMeterTuning& meterTuning = tuning.meter;
	const ObservationTarget& target = *result.target;
	const std::string& subject = target.ownerId;

	NpcMeter& meter = MeterOf(subject);

	// What it makes of this one where it stands decides how suspicious it looks (§6.3).
	const AreaZone* zone = AreaZone::At(target.position, faction);
	const Stance stance = Judge(meter, who, target, zone, now);

	// A strange-looking person (the "suspicious" tag, a crouched player) within eye range draws the eye (Judge): the meter
	// fills at the usual rate but only up to eyeLevel of the identify level, and silently (no bark, no concern, no HUD).
	const NpcSuspicionTuning& suspicionTuning = NpcFactionTable::Get().suspicion;

	// 0.48 x strength x motion x state x acuity x suspiciousness (§6.2).
	const float fill = meterTuning.fillRate * result.strength * MotionFactor(target.motion, meterTuning)
		* meterTuning.stateMul[static_cast<int>(alert)] * profile->acuity * stance.suspicion;

	const float before = meter.value;
	meter.value = std::min(1.0f, meter.value + fill * dt);

	// Seeing nobody do anything wrong adds nothing: a meter a noise raised runs down as usual while he stands in view, instead of
	// being held where it is (and the guard looking round at him for good).
	if (stance.suspicion <= 0.0f && meter.eyeing == false)
		meter.value = std::max(0.0f, meter.value - meterTuning.decay * dt);

	// Eyeing alone never carries the meter past eyeLevel of the identify level; a higher value (a crime seen before) is left to decay.
	if (meter.eyeing)
		meter.value = std::min(meter.value, std::max(before, suspicionTuning.eyeLevel * meterTuning.identify));

	// A matter for words fills to yellow: red is for the one who does not listen (the confront skill, 15.3).
	// Seen putting it right (or back after a moment out of sight) after a warning: coming back within the window is a fight.
	const auto warning = warned.find(subject);
	if (warning != warned.end() && (stance.offence[0] == '\0' || now - meter.lastSight > 1.0))
		warning->second.left = true;

	meter.offence = stance.offence;
	if (meter.offence.empty() == false)
		meter.value = std::min(meter.value, meterTuning.suspect);

	meter.lastStimulus = now;
	meter.lastSight = now;
	meter.position = result.point;
	meter.source = NpcRecordSource::Saw;
	meter.stimulated = true;
	meter.sensed = true;
	meter.motion = target.motion;
	meter.visibility = target.visibility;

	SenseStranger(result, meter, zone, dt, now, tuning);
}

// What the player in view does that scares a civilian (14.1): a gun aimed at it, violence, a body carried.
void NpcMind::SenseStranger(const SightResult& result, NpcMeter& meter, const AreaZone* zone, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const ObservationTarget& target = *result.target;

	bool threatening = false;

	// What is no crime here frightens nobody either (15.3): a weapon drawn, a blow struck, in a zone that allows it.
	const bool weaponAllowed = zone != nullptr && zone->Allows("brandish");
	const bool violenceAllowed = zone != nullptr && zone->Allows("assault");
	const bool carryAllowed = zone != nullptr && zone->Allows("bodyCarry");

	if (target.HasTag(TagIllegalWeapon) && weaponAllowed == false && profile->panics)
	{
		armedSeen = true;
		threatening = true;
	}

	if (profile->panics && PlayerAimsAt(Level::Current->FindEntityWithId(target.ownerId), position, AimedDistance, AimedCone))
	{
		threatening = true;
		StartPanic(target.position, now);
	}

	// What scares it is the stranger where it stands (a hostile it knows of says more, and is not overwritten).
	const NpcRecord* known = memory.Find(target.ownerId, NpcRecordKind::Person);
	if (threatening && (known == nullptr || known->detail != "hostile"))
	{
		NpcRecord armed;
		armed.subject = target.ownerId;
		armed.kind = NpcRecordKind::Person;
		armed.position = target.position;
		armed.time = now;
		armed.lastSeen = now;
		armed.source = NpcRecordSource::Saw;
		armed.detail = "armed";
		memory.Remember(armed);
	}

	// It saw who did it: the culprit is known at once.
	if (target.HasTag(TagViolence) && violenceAllowed == false)
	{
		StartPanic(target.position, now);
		meter.value = std::max(meter.value, tuning.meter.identify);
	}

	// A blow seen is a crime of the one who struck it, whoever sees it (15.4); so is a body carried (13.1), and the carrier is known at once.
	if (target.HasTag(TagViolence) && violenceAllowed == false)
		RecordCrime("assault", meter.subject, target.position, now);

	if (target.HasTag(TagCarrying) && carryAllowed == false)
	{
		StartPanic(target.position, now);
		meter.value = std::max(meter.value, tuning.meter.identify);
		RecordCrime("bodyCarry", meter.subject, target.position, now);
	}
}

// Somebody bumped into the NPC: it knows what it is at once.
void NpcMind::SenseTouch(const Observer& observer, double now)
{
	for (const SightResult& result : observer.touches)
	{
		if (result.target == nullptr) continue;

		const std::string& subject = result.target->ownerId;
		if (!IsPlayer(subject)) continue;

		NpcMeter& meter = MeterOf(subject);
		meter.value = 1.0f;
		meter.lastStimulus = now;
		meter.lastSight = now;
		meter.position = result.point;
		meter.source = NpcRecordSource::Felt;
		meter.stimulated = true;
		meter.sensed = true;
	}
}

void NpcMind::HearSounds(const Observer& observer, double now, const NpcPerceptionTuning& tuning)
{
	const NpcMeterTuning& meterTuning = tuning.meter;

	for (const HeardSound& heard : observer.heardSounds)
	{
		const std::string name = NpcSounds::Name(static_cast<NpcSoundType>(heard.severity));
		const NpcSoundTuning& sound = tuning.SoundFor(name);

		if (heard.causerId == selfId) continue; // its own shots

		const std::string subject = heard.causerId.empty() ? name : heard.causerId;
		const vec3 where = heard.perceivedPosition;

		// Shots from one of its own is a fight over there (not a suspect to look into, and nothing about where the hostile is):
		// somebody who is not fighting yet goes to look, with the heard place only.
		const std::shared_ptr<ObservationTarget> causer = heard.causerId.empty() ? nullptr : AiPerceptionSystem::GetObserverFromEntityId(heard.causerId);
		const bool ally = causer != nullptr && causer->npc && CombatCoordinator::RelationOf(faction, FactionOf(heard.causerId)) == NpcRelation::Friend;

		NpcRecord record;
		record.subject = "sound:" + name + ":" + subject;
		record.kind = NpcRecordKind::Event;
		record.position = where;
		record.time = now;
		record.source = NpcRecordSource::Heard;
		record.certainty = heard.loudnessAtListener;
		record.detail = name;
		memory.Remember(record);

		Emit(NpcMindEventType::Heard, subject, where);

		if (sound.concern == "alarm" && ally)
		{
			if (alert == NpcAlert::Combat) continue;

			NpcRecord fight;
			fight.subject = "fight:" + subject;
			fight.kind = NpcRecordKind::Person;
			fight.position = where;
			fight.time = now;
			fight.source = NpcRecordSource::Heard;
			fight.certainty = heard.loudnessAtListener;
			fight.detail = "fight";
			memory.Remember(fight);

			AddConcern(NpcConcernType::Alarm, fight.subject, now);
			Bark("heard_shot");

			// Gunfire this close scares a civilian whoever fires (14.1): it runs from the one who shoots.
			if (Flat(where, position) <= GunshotPanicRange)
				StartPanic(where, now);
			continue;
		}

		if (sound.concern == "alarm")
		{
			// Where the one who made it is now, as far as the NPC can tell.
			NpcRecord person;
			person.subject = subject;
			person.kind = NpcRecordKind::Person;
			person.position = where;
			person.time = now;
			person.source = NpcRecordSource::Heard;
			person.certainty = heard.loudnessAtListener;
			person.detail = name;
			memory.Remember(person);

			AddConcern(NpcConcernType::Alarm, subject, now);
			Bark(heard.severity == static_cast<int>(NpcSoundType::Gunshot) ? "heard_shot" : "heard_noise");

			// A blast is heard from far, a shot from within its panic range; both scare a civilian this close (14.1).
			const bool blast = heard.severity == static_cast<int>(NpcSoundType::Explosion);
			if (Flat(where, position) <= (blast ? BlastPanicRange : GunshotPanicRange))
				StartPanic(where, now);

			continue;
		}

		// What it has in view it does not puzzle over by ear: sight decides about that one (a colleague's running steps are no clue to who it is).
		if (std::find(inView.begin(), inView.end(), subject) != inView.end()) continue;

		// A curious sound adds to the awareness of whoever made it; sound alone never gets past yellow full: red is for what it saw.
		NpcMeter& meter = MeterOf(subject);
		const float cap = meter.lastSight > now - meterTuning.hold ? meterTuning.identify : meterTuning.suspect;
		const float fill = heard.loudnessAtListener * meterTuning.soundFill * sound.suspicion * profile->acuity;

		meter.value = std::max(meter.value, std::min(cap, meter.value + fill));
		meter.lastStimulus = now;
		meter.stimulated = true;

		// A sound of the curious kind that is loud enough to be noticed is worth looking into (§12), not only one that
		// takes the awareness all the way to yellow full.
		if (meter.value >= meterTuning.notice)
		{
			meter.curiousSound = true;
			Bark("heard_noise");
		}

		if (meter.sensed == false)
		{
			meter.position = where;
			meter.source = NpcRecordSource::Heard;
		}
	}
}

// The one exception to "only what it perceives" in losing sight of a target (NPC_AI_DESIGN.md 4.1, 17.7): the NPC that saw the target keeps
// its true place for `knowWindow` seconds after it lost it to view, the moment it took to see where it went. After that the place is frozen
// in its memory as the last known one. The place is read from the target, and nothing else of it is.
void NpcMind::TrackKnown(double now, const NpcPerceptionTuning& tuning)
{
	const float window = NpcSituationTuning::Get().combat.knowWindow;

	// Only the ones that fight keep it: a witness tells what it saw, not where he went.
	const auto has = [&](const char* skill) { return std::find(profile->skills.begin(), profile->skills.end(), skill) != profile->skills.end(); };
	if (has("fight") == false && has("melee") == false) return;
	if (reportDue || panicking) return; // one that reports or runs watches no more

	for (NpcMeter& meter : meters)
	{
		if (meter.kind != NpcRecordKind::Person || meter.stimulated || meter.value < tuning.meter.identify || now - meter.lastSight > window) continue;

		const std::shared_ptr<ObservationTarget> target = AiPerceptionSystem::GetObserverFromEntityId(meter.subject);
		if (target == nullptr) continue;

		meter.position = target->SightPoint();
		meter.source = NpcRecordSource::Saw;
		meter.stimulated = true;
	}
}

// ── Hazards ─────────────────────────────────────────────────────────────────────────────────────────────────────────

// Something with a lit fuse in view: where it is, how far its blast reaches and when it goes off (what anybody can see of a stick
// of dynamite). The record is forgotten shortly after it should have gone off.
void NpcMind::SenseHazard(const SightResult& result, double now)
{
	const ObservationTarget& target = *result.target;

	const ThrownProjectileBase* projectile = nullptr;
	if (Level::Current != nullptr)
		projectile = dynamic_cast<const ThrownProjectileBase*>(Level::Current->FindEntityWithId(target.ownerId));
	if (projectile == nullptr || projectile->HazardRadius() <= 0.0f || projectile->fuseRemaining < 0.0f) return;

	NpcRecord record;
	record.subject = target.ownerId;
	record.kind = NpcRecordKind::Hazard;
	record.position = target.position;
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.detail = "explosive";
	record.radius = projectile->HazardRadius();
	record.lifetime = projectile->fuseRemaining + 1.0f;
	memory.Remember(record);

	Emit(NpcMindEventType::Noticed, record.subject, record.position);
}

// ── Bodies ──────────────────────────────────────────────────────────────────────────────────────────────────────

// A body in sight: the awareness of it fills like any other (a body is what it is at once, 6.3), but a body in the dark is
// only made out from close by. What was found already is not found again.
void NpcMind::SenseBody(const SightResult& result, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const NpcBodiesTuning& bodies = tuning.bodies;
	const std::string& subject = result.target->ownerId;

	NpcBodyInfo info;
	if (BodyInfoOf(subject, now, info) == false || info.hidden) return;

	// A hostile that is down is no more a hostile, and its body is not found (a fight is not a crime scene for the one who was in it).
	if (CombatCoordinator::RelationOf(faction, FactionOf(subject)) == NpcRelation::Hostile)
	{
		ConfirmDown(subject, now);
		return;
	}

	if (result.target->lightLevel < bodies.darkLevel && result.distance > bodies.darkSeenDistance) return;

	// Known already, in this state: only where it lies and when it was seen changes (a moved body is found where it is now).
	if (const NpcRecord* known = memory.Find(subject, NpcRecordKind::Body))
	{
		if (known->detail == info.Detail() || (info.state == NpcBodyState::Dead && NpcBodyInfo::StateOfDetail(known->detail) == NpcBodyState::Dead))
		{
			NpcRecord seen = *known;
			seen.position = result.target->position;
			seen.lastSeen = now;
			memory.Remember(seen);
			return;
		}
	}

	const NpcMeterTuning& meterTuning = tuning.meter;
	const float fill = meterTuning.fillRate * result.strength * bodies.fillMotion
		* meterTuning.stateMul[static_cast<int>(alert)] * profile->acuity * bodies.suspicion;

	NpcMeter& meter = MeterOf(subject);
	meter.kind = NpcRecordKind::Body;
	meter.value = std::min(1.0f, meter.value + fill * dt);
	meter.lastStimulus = now;
	meter.lastSight = now;
	meter.position = result.target->position;
	meter.source = NpcRecordSource::Saw;
	meter.stimulated = true;
	meter.sensed = true;
}

// The awareness of a body is full: it is found. The record says what it is, since when and by what; what follows depends on
// where the NPC is (in a fight a body is only noted).
void NpcMind::OnBodyIdentified(const NpcMeter& meter, double now)
{
	NpcBodyInfo info;
	if (BodyInfoOf(meter.subject, now, info) == false) return;

	NpcRecord record;
	record.subject = meter.subject;
	record.kind = NpcRecordKind::Body;
	record.position = meter.position;
	record.time = info.since;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.certainty = 1.0f;
	record.detail = info.Detail();
	memory.Remember(record);

	StartPanic(record.position, now);

	if (profile->witness)
		reportDue = true;

	if (alert == NpcAlert::Combat) return;

	AddConcern(NpcConcernType::Body, meter.subject, now);

	// Dead: a shout. Out cold: nobody else needs to hear, a guard goes to wake it (13.1).
	if (info.state == NpcBodyState::Dead)
	{
		Call(record, now);
		Bark("body_dead");
	}
}

// Out cold and woken: the NPC knows where it went down, and the search round that place is its business too.
void NpcMind::OnWoken(const vec3& where, double now)
{
	NpcBodyInfo info;
	info.state = NpcBodyState::Alive;

	NpcRecord record;
	record.subject = selfId;
	record.kind = NpcRecordKind::Body;
	record.position = where;
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Felt;
	record.certainty = 1.0f;
	record.detail = info.Detail();
	memory.Remember(record);

	AddConcern(NpcConcernType::Alarm, selfId, now);

	// What it saw before it went down is still what it knows: the one it was fighting is still the one to look for.
	if (const NpcRecord* hostile = memory.Freshest(NpcRecordKind::Person))
	{
		if (hostile->detail == "hostile")
			AddConcern(NpcConcernType::Alarm, hostile->subject, now);
	}

	Bark("wake_up");
}

// ── Company ─────────────────────────────────────────────────────────────────────────────────────────────────────

// Another NPC in view: it may be somebody to tell what the NPC knows (7).
void NpcMind::SenseCompany(const SightResult& result, double now)
{
	const ObservationTarget& target = *result.target;
	if (CombatCoordinator::RelationOf(faction, FactionOf(target.ownerId)) != NpcRelation::Friend) return;

	++alliesSeen;

	if (target.HasTag(TagPanicking) && panicking == false)
		StartPanic(target.position, now);

	// A friend down or reeling from a blow: one that does not panic goes to see what happened to him (the old NpcInTrouble).
	if (target.HasTag(TagInTrouble) && profile->panics == false)
	{
		NpcRecord trouble;
		trouble.subject = "trouble:" + target.ownerId;
		trouble.kind = NpcRecordKind::Event;
		trouble.position = target.position;
		trouble.time = now;
		trouble.lastSeen = now;
		trouble.source = NpcRecordSource::Saw;
		trouble.detail = "trouble";
		memory.Remember(trouble);

		AddConcern(NpcConcernType::Curious, trouble.subject, now);
	}

	// Where the guards are, as far as it has seen (14.2).
	const bool authority = target.HasTag(TagAuthority);
	if (authority)
	{
		NpcRecord ally;
		ally.subject = target.ownerId;
		ally.kind = NpcRecordKind::Ally;
		ally.position = target.position;
		ally.time = now;
		ally.lastSeen = now;
		ally.source = NpcRecordSource::Saw;
		ally.detail = "guard";
		memory.Remember(ally);
	}

	if (profile->reports && result.distance <= NpcSituationTuning::Get().messages.report.radius)
		Report(target.ownerId, authority, target.position, now);
}
