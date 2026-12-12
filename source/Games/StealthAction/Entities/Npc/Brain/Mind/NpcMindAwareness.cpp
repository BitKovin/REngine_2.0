// How the awareness meters move (NPC_AI_DESIGN.md 6.2 and 6.6): the thresholds they cross, the alert they
// raise, the meters that decay, and the combat the NPC is pinned in.

#include "NpcMind.h"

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

bool NpcMind::CanFight() const
{
	const auto has = [&](const char* skill) { return std::find(profile->skills.begin(), profile->skills.end(), skill) != profile->skills.end(); };
	return (has("fight") || has("melee")) && morale != NpcMorale::Broken && surrendered == false;
}

// In Combat with a subject: the alert is Combat, his meter is full, the NPC knows him to be a hostile and has a threat concern about him (25.20).
// The clock says since when, for the share.
void NpcMind::UpdateCombatClock(double now, const NpcPerceptionTuning& tuning)
{
	for (NpcMeter& meter : meters)
	{
		const bool inCombat = alert == NpcAlert::Combat && meter.kind == NpcRecordKind::Person && meter.value >= tuning.meter.identify && IsHostile(meter.subject)
			&& std::any_of(concerns.begin(), concerns.end(), [&](const NpcConcern& concern) { return concern.type == NpcConcernType::Threat && concern.subject == meter.subject; });

		if (inCombat == false)
			meter.combatSince = -1.0;
		else if (meter.combatSince < 0.0)
			meter.combatSince = now;
	}
}

// A fighter that has been in Combat with a target for more than `share.combatAfter` seconds passes him on: what it knows of him goes out as a message
// every `share.interval` seconds, and the director gives it to the friendly fighters in sight of it within `share.radius` (NpcDirector::Deliver). Only news
// that somebody saw lately is passed (the join window of a fight): the ones that pass a fight back and forth do not keep it going once he is gone.
void NpcMind::UpdateShare(double now)
{
	const NpcShareTuning& share = NpcSituationTuning::Get().share;
	const double window = NpcSituationTuning::Get().combat.joinWindow;

	if (CanFight() == false) return;

	for (NpcMeter& meter : meters)
	{
		if (meter.combatSince < 0.0 || now - meter.combatSince <= share.combatAfter || now < meter.shareAt) continue;

		const NpcRecord* record = memory.Find(meter.subject, NpcRecordKind::Person);
		if (record == nullptr || now - record->lastSeen > window) continue;

		meter.shareAt = now + share.interval;

		NpcMessage message;
		message.kind = NpcMessageKind::Share;
		message.records = TargetRecords(meter, now);
		outbox.messages.push_back(std::move(message));
	}
}

// The panicking kinds share the combat detection too (decision 8, 10.1): while a player is being fought, a civilian that is already
// uneasy about him and is scared holds its meter of him at full, so the HUD does not draw a half-filled mark over every one of them.
// Only one it knows of already (a meter of him, or a person it has written down); only the meter, what it knows of where he is does not
// change. Unlike the fighters below, one that is due to report is pinned as well: it is the witness, not the combatant.
void NpcMind::PinCombatOfPanickers(const NpcPerceptionTuning& tuning)
{
	if (profile->morale.panics == false) return;
	if (morale != NpcMorale::Uneasy && morale != NpcMorale::Shaken && morale != NpcMorale::Broken) return;

	const NpcDirector* director = NpcDirector::Get();
	if (director == nullptr) return;

	std::vector<std::string> subjects;
	director->SubjectsInCombat(subjects);

	for (const std::string& subject : subjects)
	{
		const NpcMeter* meter = nullptr;
		for (const NpcMeter& one : meters)
			if (one.subject == subject) { meter = &one; break; }

		if (meter == nullptr || (meter->value <= 0.0f && memory.Find(subject, NpcRecordKind::Person) == nullptr)) continue;

		MeterOf(subject).value = std::max(MeterOf(subject).value, tuning.meter.identify);
	}
}

// Shared combat is full detection (decision 8, 10.1): an NPC that is after a player in a hunt that is still Combat has identified him, as
// far as the group's contact goes. Only the meter; what it knows of where he is stays what it saw or was told. The director says who.
void NpcMind::PinCombat(const NpcPerceptionTuning& tuning)
{
	const NpcDirector* director = NpcDirector::Get();
	if (director == nullptr) return;

	// The scared civilians are pinned before the fighters' early return below: they are not in the fight, and one that has news to tell
	// is still pinned.
	PinCombatOfPanickers(tuning);

	// One who gave up (or was spared and has to tell) is out of the fight: what it knows of him fades like any other's.
	if (surrendered || reportDue) return;

	std::vector<std::string> subjects;
	director->CombatSubjectsOf(selfId, subjects);

	for (const std::string& subject : subjects)
	{
		NpcMeter& meter = MeterOf(subject);
		meter.value = std::max(meter.value, tuning.meter.identify);
	}
}

void NpcMind::DecayMeters(float dt, double now, const NpcPerceptionTuning& tuning)
{
	const NpcMeterTuning& meterTuning = tuning.meter;
	const float rate = alert >= NpcAlert::Alarmed ? meterTuning.decayAlerted : meterTuning.decay;

	for (NpcMeter& meter : meters)
	{
		if (meter.stimulated) continue;

		// Lost and searched for: yellow full, not a bit less or more, until the search is over; then it decays like any other.
		if (meter.searching)
		{
			if (HasConcern(meter.subject))
			{
				if (now - meter.lastSight > tuning.alert.targetLostAfter)
					meter.value = meterTuning.suspect;
				continue;
			}

			meter.searching = false;
		}

		if (now - meter.lastStimulus < meterTuning.hold) continue;

		meter.value = std::max(0.0f, meter.value - rate * dt);
	}
}

// Thresholds crossed, the record kept up to date, concerns raised (§6.2, §6.6).
void NpcMind::Evaluate(NpcMeter& meter, double now, const NpcPerceptionTuning& tuning)
{
	const NpcMeterTuning& meterTuning = tuning.meter;

	const bool identified = meter.value >= meterTuning.identify && now - meter.lastSight < meterTuning.hold;

	if (meter.previous < meterTuning.notice && meter.value >= meterTuning.notice)
		Emit(NpcMindEventType::Noticed, meter.subject, meter.position);

	if (meter.previous < meterTuning.suspect && meter.value >= meterTuning.suspect)
		Emit(NpcMindEventType::Suspected, meter.subject, meter.position);

	if (meter.previous < meterTuning.identify && identified)
		Emit(NpcMindEventType::Identified, meter.subject, meter.position);

	// A body is made out, not suspected: what it means is decided when the awareness is full.
	if (meter.kind == NpcRecordKind::Body)
	{
		if (meter.previous < meterTuning.identify && identified && meter.sensed)
			OnBodyIdentified(meter, now);
		return;
	}

	if (meter.previous < meterTuning.notice && meter.value >= meterTuning.notice)
		Bark("notice");
	if (meter.previous < meterTuning.suspect && meter.value >= meterTuning.suspect)
		Bark("suspect");
	if (meter.previous < meterTuning.identify && identified)
	{
		Bark("identify_intruder");
		RequestAreaEvent(NpcAreaEvent::Fight, meter.position, now); // somebody who is not welcome is a fight (6.4)
		if (profile->witness)
			reportDue = true;
	}

	// Yellow full on somebody who is where it should not be: it is a crime seen, and a matter for words (15.3, 15.4).
	const bool offending = meter.offence.empty() == false && meter.sensed;
	if (offending && meter.previous < meterTuning.suspect && meter.value >= meterTuning.suspect)
	{
		RecordCrime(meter.offence, meter.persona.empty() ? meter.subject : meter.persona, meter.position, now);

		if (meter.offence == "trespass")
			fear = std::min(1.0f, fear + profile->fear.trespass);

		// Staff speak to the trespasser first and report only when they are ignored; a guest has nobody to speak to but a guard.
		if (profile->witness && profile->confront.enabled == false)
			reportDue = true;
	}

	if (meter.stimulated == false || meter.value < meterTuning.notice)
		return;

	// What it knows about where this subject is.
	NpcRecord record;
	record.subject = meter.subject;
	record.kind = NpcRecordKind::Person;
	record.position = meter.position;
	record.time = now;
	record.source = meter.source;
	record.certainty = meter.source == NpcRecordSource::Heard ? std::min(1.0f, meter.value) : 1.0f;
	record.detail = identified ? "hostile" : (offending && meter.value >= meterTuning.suspect ? meter.offence : "suspect");
	record.lastSeen = meter.sensed ? now : -1.0e9; // the memory keeps the newest

	if (const NpcRecord* old = memory.Find(meter.subject, NpcRecordKind::Person))
	{
		const double elapsed = now - old->time;
		if (elapsed > 0.05 && elapsed < 1.0)
			record.velocity = (record.position - old->position) / static_cast<float>(elapsed);
	}

	memory.Remember(record);

	if (meter.value >= meterTuning.suspect && (meter.sensed || meter.previous < meterTuning.suspect))
	{
		if (identified)
			AddConcern(NpcConcernType::Threat, meter.subject, now);
		else if (offending == false)
			AddConcern(NpcConcernType::Curious, meter.subject, now);
		else if (profile->confront.enabled)
			AddConcern(NpcConcernType::Confront, meter.subject, now);
	}
	else if (meter.curiousSound)
		AddConcern(NpcConcernType::Curious, meter.subject, now);

	// Seeing the hostile for sure: call it out so the others know (a record they are told, not a look at the truth).
	if (meter.previous < meterTuning.identify && identified)
	{
		// What it knows of who the hostile really is goes with the call: a false face, a possessed body (16.4).
		std::vector<NpcRecord> told = TargetRecords(meter, now);
		if (told.empty() == false)
			Call(std::move(told), now);
	}

	if (identified && meter.sensed)
	{
		hostileSensed = true;
		++hostilesSeen;
		lastHostileTime = now;
	}
}

void NpcMind::UpdateAlert(const vec3& where, float dt, double now, const NpcPerceptionTuning& tuning)
{
	const NpcAlertTuning& alertTuning = tuning.alert;

	memory.ExpireEvents(now, alertTuning.eventLifetime);

	// A concern is dropped when it is old, or when what it pointed at has been forgotten (an event that has run out).
	concerns.erase(std::remove_if(concerns.begin(), concerns.end(),
		[&](const NpcConcern& concern) { return now - concern.time > alertTuning.leadMaxAge || memory.FindPlace(concern.subject) == nullptr; }), concerns.end());

	if (alert == NpcAlert::Combat && now - lastHostileTime > alertTuning.combatToAlarmed)
		alert = NpcAlert::Alarmed;

	// Normally the search ends an alarm (FinishSearch); this is the net under it.
	if (concerns.empty() && now - lastConcernTime > alertTuning.wearyToCalm)
	{
		if (alert == NpcAlert::Alarmed)
		{
			alert = NpcAlert::Wary;
			lastConcernTime = now;
		}
		else if (alert == NpcAlert::Wary)
		{
			alert = NpcAlert::Calm;
		}
	}

	// What happened in this area keeps it from calming down below its floor (6.4).
	if (const NpcDirector* director = NpcDirector::Get())
		alert = std::max(alert, director->FloorAt(where, now));

	if (hostileSensed == false && armedSeen == false && now - lastHostileTime > tuning.fear.safeAfter)
	{
		// While the one it fears is still about (fought or hunted: what anybody near would notice, the shots, the shouting, the running guards),
		// a panicking kind does not calm down (14.2, 25.22).
		bool stillAbout = false;
		if (profile->morale.panics)
			if (const NpcDirector* director = NpcDirector::Get())
				if (const NpcRecord* danger = Danger(now))
					stillAbout = director->SubjectActive(DangerSubject(*danger));
		if (stillAbout == false)
			fear = std::max(0.0f, fear - tuning.fear.safetyDecay * dt);
	}
}
