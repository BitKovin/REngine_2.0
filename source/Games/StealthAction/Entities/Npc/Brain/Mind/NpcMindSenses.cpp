// How the world gets into the mind (NPC_AI_DESIGN.md 4.1 and 6.1): sight, scent, hearing and touch, the
// hazards, the bodies, the objects and the company it makes sense of, and the last place a target was seen.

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
	const hashed_string TagBody("body");
	const hashed_string TagObject("object");
	const hashed_string TagHazard("hazard");
	const hashed_string TagOfficer("officer");
	const hashed_string TagAuthority("authority");
	const hashed_string TagVip("vip");

	const hashed_string TagPossessed("possessed");
	const hashed_string TagPanicking("panicking");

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

	const Npc* FindNpc(const std::string& id)
	{
		return Level::Current != nullptr ? dynamic_cast<const Npc*>(Level::Current->FindEntityWithId(id)) : nullptr;
	}
}

void NpcMind::SenseSight(const Observer& observer, float dt, double now, const NpcPerceptionTuning& tuning)
{
	for (const SightResult& result : observer.sightResults)
	{
		if (result.target == nullptr) continue;

		// Smell and aura go through disguises: they find what is under them (5.3, 16.4).
		if (result.sense != SenseKind::Sight)
		{
			SenseTrue(result, dt, now, tuning);
			continue;
		}

		const ObservationTarget& target = *result.target;

		if (target.HasTag(TagBody)) { SenseBody(result, dt, now, tuning); continue; }
		if (target.HasTag(TagObject)) { SenseObject(result, now, tuning); continue; }
		if (target.HasTag(TagHazard)) { SenseHazard(result, now); continue; }

		inView.push_back(target.ownerId);

		if (target.npc)
			CheckCopy(target.ownerId, now);

		// Somebody to size up (a hostile, a stranger, a face that is not what it seems), or a friend.
		Persona persona;
		if (PersonaOf(target, persona) == false)
		{
			if (target.npc)
				SenseCompany(result, dt, now, tuning);
			continue;
		}

		SenseSubject(result, persona, false, dt, now, tuning);
	}
}

// Who somebody in sight looks like (16.1): a hostile or a possessed body of its own, the player under the face of somebody it can know
// of (the director says whose face it is: what the face is, is no secret to the one who looks at it), or a stranger. False for a friend and
// for anything that is no person.
bool NpcMind::PersonaOf(const ObservationTarget& target, Persona& persona)
{
	const std::string& id = target.ownerId;
	persona = Persona();
	persona.id = id;

	if (target.npc)
	{
		const Npc* npc = FindNpc(id);
		if (npc == nullptr) return false;

		const bool hostile = NpcDirector::RelationOf(faction, npc->GetFractionTag()) == NpcRelation::Hostile;
		if (hostile == false && IdentityIs(id, "possessed") == false) return false;

		persona.known = npc;
		persona.faction = npc->GetFractionTag();
		return true;
	}

	if (IsPlayer(id) == false) return false;

	const NpcDirector* director = NpcDirector::Get();
	if (director != nullptr)
	{
		const std::string& face = director->ApparentOf(id);
		if (face != id)
		{
			if (const Npc* npc = FindNpc(face))
			{
				persona.id = face;
				persona.known = npc;
				persona.faction = npc->GetFractionTag();
			}
		}
	}

	return true;
}

// What it makes of somebody in sight, and how its awareness of it fills (6.2): the part of sensing that is the same for the player, a hostile
// of another faction, a body that is not what it seems, and what smell and aura find.
void NpcMind::SenseSubject(const SightResult& result, Persona& persona, bool revealed, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const NpcMeterTuning& meterTuning = tuning.meter;
	const ObservationTarget& target = *result.target;
	const std::string& subject = target.ownerId;

	NpcMeter& meter = MeterOf(subject);
	meter.persona = persona.id;

	// The face it wears is remembered: the real person seen later gives it away (16.4); an acquaintance greets it (16.3).
	if (persona.known != nullptr && persona.id != subject)
		NoteWorn(persona.id, now);
	Greet(persona, target, result.distance, now);

	// What it makes of this one where it stands decides how suspicious it looks (§6.3).
	const AreaZone* zone = AreaZone::At(target.position);
	Stance stance;
	if (revealed)
		stance.suspicion = NpcFactionTable::Get().suspicion.hostile;
	else
		stance = Judge(meter, persona, target, zone, now);

	// 0.48 x strength x motion x state x acuity x suspiciousness (§6.2).
	const float fill = meterTuning.fillRate * result.strength * MotionFactor(target.motion, meterTuning)
		* meterTuning.stateMul[static_cast<int>(alert)] * profile->acuity * stance.suspicion;

	meter.value = std::min(1.0f, meter.value + fill * dt);

	// A matter for words fills to yellow: red is for the one who does not listen (the confront skill, 15.3).
	// Seen putting it right (or back after a moment out of sight) after a warning: coming back within the window is a fight.
	const auto warning = warned.find(subject);
	if (warning != warned.end() && (stance.offence[0] == '\0' || now - meter.lastSight > 1.0))
		warning->second.left = true;

	meter.offence = stance.offence;
	if (meter.offence.empty() == false)
		meter.value = std::min(meter.value, meterTuning.suspect);

	// A person it knows, behaving oddly, fills to red: an acquaintance asks first and waits for the answer; otherwise, or when the answer
	// is more of the same, the face is false (16.3).
	if (stance.legit && meter.value >= meterTuning.identify)
	{
		if (persona.acquainted && meter.asked == false)
		{
			meter.asked = true;
			meter.value = meterTuning.suspect;
			Bark("greet_check");
		}
		else
		{
			MarkIdentity(persona.id, "blown", now);
		}
	}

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

// A dog's nose follows what its quarry left on the ground (5.3): the newest bit of the trail that lies within reach of the nose, for a hostile it
// does not see now, is where that one went, and so where the dog looks next. Smell is honest: it is the real path, with no disguise in it.
void NpcMind::SenseScent(double now)
{
	const NpcDirector* director = NpcDirector::Get();
	if (profile->smell <= 0.0f || director == nullptr) return;

	for (const NpcRecord& known : std::vector<NpcRecord>(memory.Records()))
	{
		if (known.kind != NpcRecordKind::Person || known.detail != "hostile" || InView(known.subject)) continue;

		vec3 where;
		double laid = 0.0;
		if (director->ScentNear(known.subject, position, profile->smell, now, where, laid) == false || laid <= known.time) continue;

		NpcRecord record = known;
		record.position = where;
		record.time = laid;
		record.source = NpcRecordSource::Smelled;
		record.certainty = std::min(known.certainty, 0.8f);
		memory.Remember(record);
	}
}

// What the senses that go through disguises find (5.3): a face that is false, a body that is somebody else's, and the player under it all,
// who is what he is whatever he looks like.
void NpcMind::SenseTrue(const SightResult& result, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const ObservationTarget& target = *result.target;
	const std::string& subject = target.ownerId;

	if (target.HasTag(TagPossessed))
		MarkIdentity(subject, "possessed", now);

	if (target.npc || IsPlayer(subject) == false) return;

	if (const NpcDirector* director = NpcDirector::Get())
	{
		const std::string& face = director->ApparentOf(subject);
		if (face != subject)
			MarkIdentity(face, "blown", now);
	}

	// The aura says what it is; the smell says only that it is a stranger, to be judged as one.
	Persona persona;
	persona.id = subject;
	SenseSubject(result, persona, result.sense == SenseKind::Aura, dt, now, tuning);
}

// What the player in view does to the fear of this NPC (14.1): a weapon drawn, a gun aimed at it, violence. The rules are the
// profile's; a guard has none of them.
void NpcMind::SenseStranger(const SightResult& result, NpcMeter& meter, const AreaZone* zone, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const NpcFearRules& rules = profile->fear;
	const ObservationTarget& target = *result.target;

	bool threatening = false;

	// What is no crime here frightens nobody either (15.3): a weapon drawn, a blow struck, in a zone that allows it.
	const bool weaponAllowed = zone != nullptr && zone->Allows("brandish");
	const bool violenceAllowed = zone != nullptr && zone->Allows("assault");
	const bool carryAllowed = zone != nullptr && zone->Allows("bodyCarry");

	if (target.HasTag(TagIllegalWeapon) && weaponAllowed == false && (rules.weaponDrawn > 0.0f || rules.weaponDrawnRate > 0.0f))
	{
		armedSeen = true;
		threatening = true;

		// Once when it comes into view, and by the second while it stays.
		if (armedSeenBefore == false)
			fear += rules.weaponDrawn;
		fear += rules.weaponDrawnRate * dt;
	}

	if (rules.aimed > 0.0f && NpcDodge::AimsAt(Level::Current->FindEntityWithId(target.ownerId), position, rules.aimedDistance, rules.aimedCone))
	{
		aimedAt = true;
		threatening = true;
		fear = std::max(fear, rules.aimed);
	}

	// What it is afraid of is the stranger where it stands (a hostile it knows of says more, and is not overwritten).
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
	if (rules.violence > 0.0f && target.HasTag(TagViolence) && violenceAllowed == false)
	{
		FearViolence(target.ownerId, target.position, now);
		meter.value = std::max(meter.value, tuning.meter.identify);
	}

	// A blow seen is a crime of the one who struck it, whoever sees it (15.4); so is a body carried (13.1), and the carrier is known at once.
	if (target.HasTag(TagViolence) && violenceAllowed == false)
		RecordCrime("assault", meter.persona, target.position, now);

	if (target.HasTag(TagCarrying) && carryAllowed == false)
	{
		fear = std::max(fear, rules.violence);
		meter.value = std::max(meter.value, tuning.meter.identify);
		RecordCrime("bodyCarry", meter.persona, target.position, now);
	}

	fear = std::min(fear, 1.0f);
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
		const bool ally = causer != nullptr && causer->npc && NpcDirector::RelationOf(faction, FactionOf(heard.causerId)) == NpcRelation::Friend;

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

			// A blast is heard from far, a shot from within the alarm range; what it makes of it is for when the reaction is due (14.1).
			const bool blast = heard.severity == static_cast<int>(NpcSoundType::Explosion);
			if (blast ? Flat(where, position) <= profile->react.explosionRange : Flat(where, position) <= profile->fear.alarmRange)
				React(blast ? ReactionKind::Blast : ReactionKind::Gunshot, where, subject, 0.0f, now);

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
	if (surrendered || reportDue || morale == NpcMorale::Broken) return; // one that gave up or ran watches no more
	if (profile->smell > 0.0f) return; // a dog follows the trail, it does not watch him go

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

	CheckCopy(subject, now);

	// A hostile that is down is no more a hostile, and its body is not found (a fight is not a crime scene for the one who was in it).
	if (NpcDirector::RelationOf(faction, FactionOf(subject)) == NpcRelation::Hostile)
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

	// What it feels is the same in a fight; what it does about it is not: there a body is only noted.
	if (info.officer)
		fear += profile->morale.officerKilled;
	fear = std::min(1.0f, fear + (info.Drained() ? profile->fear.bodyDrained : profile->fear.body));

	if (profile->witness)
		reportDue = true;

	// The VIP of a bodyguard lies dead: the whole area is on alert (14.3).
	const NpcRecord* ally = memory.Find(meter.subject, NpcRecordKind::Ally);
	if (info.state == NpcBodyState::Dead && ally != nullptr && ally->detail == "vip")
		RequestAreaEvent(NpcAreaEvent::Alarm, record.position, now);

	if (alert == NpcAlert::Combat) return;

	AddConcern(NpcConcernType::Body, meter.subject, now);

	// Dead: a shout. Out cold: nobody else needs to hear, a guard goes to wake it (13.1).
	if (info.state == NpcBodyState::Dead)
	{
		Call(record, now);
		Bark(info.Drained() ? "body_drained" : "body_dead");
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

// ── Objects ─────────────────────────────────────────────────────────────────────────────────────────────────────

// A door or an item in view: its state is remembered, and a state that is not the one it saw last is worth a look (13.3).
void NpcMind::SenseObject(const SightResult& result, double now, const NpcPerceptionTuning& tuning)
{
	const ObservationTarget& target = *result.target;

	std::string state;
	for (const hashed_string& tag : target.tags)
	{
		if (tag.str().rfind("state:", 0) == 0)
			state = tag.str().substr(6);
	}

	if (state.empty()) return;

	const NpcRecord* old = memory.Find(target.ownerId, NpcRecordKind::Object);
	const bool changed = old != nullptr && old->detail != state;

	NpcRecord record;
	record.subject = target.ownerId;
	record.kind = NpcRecordKind::Object;
	record.position = target.SightPoint();
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.detail = state;
	memory.Remember(record);

	if (changed == false) return;

	// The first thing it saw of the place is how it is; a change is an event of its own that lasts a while.
	NpcRecord event;
	event.subject = "changed:" + target.ownerId;
	event.kind = NpcRecordKind::Event;
	event.position = record.position;
	event.time = now;
	event.lastSeen = now;
	event.source = NpcRecordSource::Saw;
	event.detail = "changed:" + state;
	event.lifetime = tuning.objects.changedLifetime;
	memory.Remember(event);

	Emit(NpcMindEventType::Noticed, event.subject, event.position);
	AddConcern(NpcConcernType::Curious, event.subject, now);
}

// ── Company ─────────────────────────────────────────────────────────────────────────────────────────────────────

// Another NPC in view: it may be somebody to tell what the NPC knows (7), and, when it is of the NPC's squad, somebody whose
// being around is noticed (13.3).
void NpcMind::SenseCompany(const SightResult& result, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const ObservationTarget& target = *result.target;
	if (NpcDirector::RelationOf(faction, FactionOf(target.ownerId)) != NpcRelation::Friend) return;

	++alliesSeen;

	if (target.HasTag(TagPanicking))
	{
		++panickersSeen;
		panickerAt = target.position;

		Panicker* panicker = nullptr;
		for (Panicker& candidate : panickers)
		{
			if (candidate.id == target.ownerId)
				panicker = &candidate;
		}

		if (panicker == nullptr)
		{
			panickers.emplace_back();
			panicker = &panickers.back();
			panicker->id = target.ownerId;
			panicker->position = target.position;
			panicker->sampledAt = now;
		}
		else if (now - panicker->sampledAt >= 0.25)
		{
			panicker->heading = MathHelper::XZ(target.position - panicker->position) / static_cast<float>(now - panicker->sampledAt);
			panicker->position = target.position;
			panicker->sampledAt = now;
		}

		panicker->seen = now;
	}

	if (target.HasTag(TagOfficer) && result.distance <= profile->morale.officerRadius)
		officerNear = true;

	// Where the guards and the VIP it covers are, as far as it has seen (14.2, 14.3).
	const bool authority = target.HasTag(TagAuthority);
	const bool vip = target.HasTag(TagVip);

	if (authority || vip)
	{
		NpcRecord ally;
		ally.subject = target.ownerId;
		ally.kind = NpcRecordKind::Ally;
		ally.position = target.position;
		ally.time = now;
		ally.lastSeen = now;
		ally.source = NpcRecordSource::Saw;
		ally.detail = vip ? "vip" : "guard";
		memory.Remember(ally);
	}

	// A VIP in front of its bodyguard is not missing.
	if (vip)
		Resolve(target.ownerId);

	if (profile->reports && result.distance <= NpcSituationTuning::Get().messages.report.radius)
		Report(target.ownerId, authority, target.position, now);

	if (squad.empty() || target.HasTag(squadTag) == false || result.distance > tuning.missing.earshot) return;

	Companion* companion = nullptr;
	for (Companion& candidate : companions)
	{
		if (candidate.id == target.ownerId)
			companion = &candidate;
	}

	if (companion == nullptr)
	{
		companions.emplace_back();
		companion = &companions.back();
		companion->id = target.ownerId;
	}

	companion->company = std::min(companion->company + dt, tuning.missing.companyTime * 2.0f);
	companion->vip = vip;
	companion->lastSensed = now;
	companion->position = target.position;
}

// A squadmate that was around for a while and has gone quiet, while the NPC looks at the place it was: where did it go? (13.3)
void NpcMind::UpdateMissing(const Observer& observer, double now, const NpcPerceptionTuning& tuning)
{
	const NpcMissingTuning& missing = tuning.missing;

	for (Companion& companion : companions)
	{
		const float silent = companion.vip ? missing.vipSilentTime : missing.silentTime;
		if (companion.company < missing.companyTime || now - companion.lastSensed < silent || now < companion.nextAllowed) continue;

		// Not where it was a moment ago, and the NPC can tell: the place is in front of it, within reach of its eyes.
		const vec3 place = companion.position;
		if (glm::length(MathHelper::XZ(observer.position - place)) > missing.areaRadius) continue;
		if (observer.ZoneAt(place) == VisionZone::None) continue;
		if (Physics::LineTrace(observer.position, place, BodyType::WorldOpaque).hasHit) continue;

		companion.company = 0.0f;
		companion.nextAllowed = now + missing.cooldown;

		// A body of it that the NPC knows about answers the question.
		if (memory.Find(companion.id, NpcRecordKind::Body)) continue;

		NpcRecord record;
		record.subject = companion.id;
		record.kind = NpcRecordKind::Person;
		record.position = place;
		record.time = companion.lastSensed;
		record.lastSeen = companion.lastSensed;
		record.source = NpcRecordSource::Saw;
		record.certainty = 0.6f;
		record.detail = "missing";
		memory.Remember(record);

		// A missing VIP is an alarm: its bodyguards search (14.3). A squadmate is only looked for.
		AddConcern(companion.vip ? NpcConcernType::Alarm : NpcConcernType::Curious, companion.id, now);
		Bark("missing_ally");
	}

	// The ones that are long gone and were dealt with are forgotten.
	companions.erase(std::remove_if(companions.begin(), companions.end(),
		[&](const Companion& companion) { return companion.company <= 0.0f && now - companion.lastSensed > missing.cooldown * 2.0f; }), companions.end());
}
