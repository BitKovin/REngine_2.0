// How the awareness meters move (NPC_AI_DESIGN.md 6.2 and 6.6): the thresholds they cross, the alert they
// raise, the meters that decay, and the combat the NPC is pinned in.

#include "NpcMind.h"
#include "NpcMindHelpers.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <Physics.h>

#include "../AreaZone.h"
#include "../NpcBase.h"
#include "../Combat/CombatCoordinator.h"

#include <Entities/Player/Weapons/Projectiles/ThrownProjectileBase.h>

#include <RandomHelper.h>

#include <algorithm>

bool NpcMind::CanFight() const
{
	const auto has = [&](const char* skill) { return std::find(profile->skills.begin(), profile->skills.end(), skill) != profile->skills.end(); };
	return has("fight") || has("melee");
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
// every `share.interval` seconds, and NpcBase::Deliver gives it to the friendly fighters in sight of it within `share.radius`. Only news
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
		message.records = TargetRecords(meter);
		outbox.messages.push_back(std::move(message));
	}
}

// The panicking kinds share the combat detection too (decision 8, 10.1): while a player is being fought, a civilian that is already
// panicking holds its meter of him at full, so the HUD does not draw a half-filled mark over every one of them.
// Only one it knows of already (a meter of him, or a person it has written down); only the meter, what it knows of where he is does not
// change. Unlike the fighters below, one that is due to report is pinned as well: it is the witness, not the combatant.
void NpcMind::PinCombatOfPanicking(const NpcPerceptionTuning& tuning)
{
	if (panicking == false) return;

	const CombatCoordinator* director = CombatCoordinator::Get();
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
	const CombatCoordinator* director = CombatCoordinator::Get();
	if (director == nullptr) return;

	// The panicking civilians are pinned before the fighters' early return below: they are not in the fight, and one that has news to tell
	// is still pinned.
	PinCombatOfPanicking(tuning);

	// One that has news to tell is out of the fight: what it knows of him fades like any other's.
	if (reportDue) return;

	std::vector<std::string> subjects;
	director->CombatSubjectsOf(selfId, subjects);

	for (const std::string& subject : subjects)
	{
		NpcMeter& meter = MeterOf(subject);
		meter.value = std::max(meter.value, tuning.meter.identify);
	}

	// The fight has turned into a hunt: what it knows of him is a lead, no longer a sight. The meter drops to yellow (held there while the
	// search lasts) and the alert from Combat to Alarmed, so a glimpse in the hunt has to be made out like any other; only a fight's
	// search knows him at once.
	for (const std::string& subject : pinned)
	{
		if (std::find(subjects.begin(), subjects.end(), subject) != subjects.end() || director->HuntsFor(selfId, subject) == false) continue;

		NpcMeter& meter = MeterOf(subject);
		meter.value = std::min(meter.value, tuning.meter.suspect);
		meter.searching = true;
		if (alert == NpcAlert::Combat)
			alert = NpcAlert::Alarmed;
	}

	pinned = std::move(subjects);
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

	// Eyeing a strange-looking person is silent: no bark, no concern, no investigation (the tag is no crime).
	const bool silent = meter.eyeing;

	if (silent == false && meter.previous < meterTuning.notice && meter.value >= meterTuning.notice)
		Bark("notice");
	if (silent == false && meter.previous < meterTuning.suspect && meter.value >= meterTuning.suspect)
		Bark("suspect");
	if (meter.previous < meterTuning.identify && identified)
	{
		Bark("identify_intruder");
		if (profile->witness)
			reportDue = true;
	}

	// Yellow full on somebody who is where it should not be: it is a crime seen, and a matter for words (15.3, 15.4).
	const bool offending = meter.offence.empty() == false && meter.sensed;
	if (offending && meter.previous < meterTuning.suspect && meter.value >= meterTuning.suspect)
	{
		RecordCrime(meter.offence, meter.subject, meter.position, now);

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
		{
			if (silent == false)
				AddConcern(NpcConcernType::Curious, meter.subject, now);
		}
		else if (profile->confront.enabled)
			AddConcern(NpcConcernType::Confront, meter.subject, now);
	}
	else if (meter.curiousSound)
		AddConcern(NpcConcernType::Curious, meter.subject, now);

	// Seeing the hostile for sure: call it out so the others know (a record they are told, not a look at the truth).
	if (meter.previous < meterTuning.identify && identified)
	{
		// The record of the hostile goes with the call.
		std::vector<NpcRecord> told = TargetRecords(meter);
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

	// A bell rung for this area keeps it alarmed while the alarm lasts.
	if (const CombatCoordinator* director = CombatCoordinator::Get(); director != nullptr && director->InAlarmArea(where, now))
		alert = std::max(alert, NpcAlert::Alarmed);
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

namespace
{
	// The old crimes' reach (NpcCrimes.h): whoever stands this close to a body it can see; to where it was shot at from, so soon after;
	// to a shot it heard, so soon after.
	constexpr float NearBodyRadius = 8.0f;
	constexpr float AttackedRadius = 10.0f;
	constexpr double AttackedWindow = 25.0;
	constexpr float ShotHeardRadius = 6.0f;
	constexpr double ShotHeardWindow = 10.0;
}

// The worst crime the NPC sees this stranger at (the old crimes, NpcCrimes.h). The zone (one that counts for its faction) can allow
// an act: then it is no crime there.
Crime NpcMind::WorstCrime(const ObservationTarget& target, const AreaZone* zone, bool admitted, double now) const
{
	const vec3& at = target.position;
	auto allowed = [&](const char* act) { return zone != nullptr && zone->Allows(act); };

	if (target.HasTag(TagViolence) && allowed("assault") == false) return Crime::WeaponFire;
	if (target.HasTag(TagCarrying) && allowed("bodyCarry") == false) return Crime::NearBody;

	// Beside a body it can see now: whoever stands over the dead is blamed for them.
	for (const NpcRecord& record : memory.Records())
	{
		if (record.kind == NpcRecordKind::Body && now - record.lastSeen < 1.0 && Flat(record.position, at) < NearBodyRadius)
			return Crime::NearBody;
	}

	// Seen near where it was shot at from, soon after: he is the one who did it.
	if (target.ownerId == hurtBy && now - lastShotAtTime < AttackedWindow && Flat(hurtFrom, at) < AttackedRadius)
		return Crime::WeaponFireAttack;

	// Beside a shot it heard a moment ago.
	for (const NpcRecord& record : memory.Records())
	{
		if (record.kind != NpcRecordKind::Event || (record.detail != "gunshot" && record.detail != "suppressed_shot")) continue;
		if (now - record.time < ShotHeardWindow && Flat(record.position, at) < ShotHeardRadius)
			return Crime::WeaponFireSound;
	}

	if (profile->confront.enabled && target.HasTag(TagIllegalWeapon) && allowed("brandish") == false) return Crime::WeaponHolding;

	const bool restricted = zone != nullptr && zone->Type() == AreaZoneType::Restricted && admitted == false;
	if (restricted || target.HasTag(TagTrespassing)) return Crime::Trespassing;

	return Crime::None;
}

// What the NPC makes of somebody in view (6.3, 6.6, 15.4): a hostile (of a hostile faction, a stranger to a faction hostile to
// strangers, in a hostile zone of its own faction, one it already knows is hostile), or what the worst crime it sees him at makes
// him: a hostile, a matter for words, or nobody (a neutral stranger who does nothing wrong does not fill the meter at all).
NpcMind::Stance NpcMind::Judge(NpcMeter& meter, const NpcBase* who, const ObservationTarget& target, const AreaZone* zone, double now) const
{
	Stance hostile;
	hostile.suspicion = NpcFactionTable::Get().suspicion.hostile;

	const bool admitted = who != nullptr && (zone == nullptr || zone->Type() == AreaZoneType::Public || zone->Admits(*who));

	// Eyeing a strange-looking person (the "suspicious" tag): set below, and read here from the last sighting. It stays set while the
	// person is out of sight (a crouch dash breaks the sight all the time): the meter still sits past yellow by design, and the
	// next sighting must not read that as a hostile.
	const bool wasEyeing = meter.eyeing;
	meter.eyeing = false;

	if (who != nullptr && CombatCoordinator::RelationOf(faction, who->GetFractionTag()) == NpcRelation::Hostile) return hostile;
	if (who == nullptr && NpcFactionTable::TraitsOf(faction).strangers == "hostile") return hostile;
	if (zone != nullptr && zone->Type() == AreaZoneType::Hostile && admitted == false) return hostile;

	// Known to be a hostile (it saw him for one before, or a friend told it).
	const NpcRecord* known = memory.Find(target.ownerId, NpcRecordKind::Person);
	if (known != nullptr && known->detail == "hostile") return hostile;

	const Crime crime = WorstCrime(target, zone, admitted, now);

	// Already past yellow on a crime it sees: it knows what this is. Only a crime counts: a meter that sits past yellow without one
	// (an eyeing one, eyeLevel is above suspect) is no reason to fight, and a crime seen earlier is in the memory (known, above).
	if (crime != Crime::None && wasEyeing == false && meter.value > NpcPerceptionTuning::Get().meter.suspect && admitted == false) return hostile;

	// A strange-looking person within eye range and no crime: the meter fills at the usual rate, but only up to eyeLevel of
	// the identify level, and silently. With a crime the normal rules apply and continue from the current value.
	const NpcSuspicionTuning& suspicionTuning = NpcFactionTable::Get().suspicion;
	meter.eyeing = crime == Crime::None && target.HasTag(TagSuspicious)
		&& Flat(target.position, position) <= suspicionTuning.eyeRange;

	// The eyeing ends with no crime (the tag is gone, out of range): the meter comes back to just below yellow and
	// decays as usual - neither the "past yellow" reading nor a concern may fire for it.
	if (wasEyeing && meter.eyeing == false && crime == Crime::None)
		meter.value = std::min(meter.value, NpcPerceptionTuning::Get().meter.suspect - 0.001f);

	Stance stance;
	stance.suspicion = CrimeDetectionSpeed(crime);
	if (meter.eyeing)
		stance.suspicion = 1.0f;

	if (CrimeIsViolent(crime)) return stance;

	// Trespass is for words while the NPC is calm (6.6); one that is alarmed has no time for them.
	if (crime == Crime::Trespassing && alert >= NpcAlert::Alarmed) return hostile;

	if (crime == Crime::Trespassing)
		stance.offence = "trespass";
	else if (crime == Crime::WeaponHolding)
		stance.offence = "brandish";

	// It was warned a moment ago and is at it again: no second warning.
	if (stance.offence[0] != '\0')
	{
		const auto warning = warned.find(target.ownerId);
		if (warning != warned.end() && (warning->second.left || now - meter.lastSight > 1.0) && now - warning->second.time <= profile->confront.returnWindow) return hostile;
	}

	return stance;
}
