// What the NPC has to say and what it is told (NPC_AI_DESIGN.md 7 and 14): the news it collects, the calls
// and the screams it sends, the crimes it records, and the inbox of what the others told it.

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
	// The person who took part in a crime: a Person record about it that is worth telling (hostile, or somebody where strangers do not belong).
	bool IsOffence(const std::string& detail)
	{
		return detail == "trespass" || detail == "brandish";
	}
}

// A hostile it identified or a body it found, not too old to be worth telling (what a witness has to tell, and what any report says).
bool NpcMind::IsNews(const NpcRecord& record, double now) const
{
	const bool news = (record.kind == NpcRecordKind::Person && (record.detail == "hostile" || IsOffence(record.detail)))
		|| record.kind == NpcRecordKind::Crime
		|| (record.kind == NpcRecordKind::Identity && record.detail != "worn")
		|| (record.kind == NpcRecordKind::Body && NpcBodyInfo::StateOfDetail(record.detail) != NpcBodyState::Alive);

	return news && now - record.time <= NpcPerceptionTuning::Get().alert.leadMaxAge;
}

std::vector<NpcRecord> NpcMind::CollectNews(double now) const
{
	std::vector<NpcRecord> news;
	for (const NpcRecord& record : memory.Records())
	{
		if (IsNews(record, now))
			news.push_back(record);
	}
	return news;
}

std::vector<std::string> NpcMind::NewsSubjects(double now) const
{
	std::vector<std::string> subjects;

	for (const NpcRecord& record : memory.Records())
	{
		if (IsNews(record, now) == false || record.kind == NpcRecordKind::Body || record.kind == NpcRecordKind::Identity) continue;

		// A crime is about its culprit: "crime:<crime>:<culprit>".
		const std::string subject = record.kind == NpcRecordKind::Crime ? record.subject.substr(std::string("crime:").size() + record.detail.size() + 1) : record.subject;
		if (std::find(subjects.begin(), subjects.end(), subject) == subjects.end())
			subjects.push_back(subject);
	}

	return subjects;
}

const NpcRecord* NpcMind::ReportDanger(double now) const
{
	const NpcRecord* danger = Danger(now);
	if (danger != nullptr && danger->kind != NpcRecordKind::Body) return danger;

	const NpcRecord* culprit = nullptr;
	for (const std::string& subject : NewsSubjects(now))
	{
		const NpcRecord* record = memory.Find(subject, NpcRecordKind::Person);
		if (record != nullptr && (culprit == nullptr || record->lastSeen > culprit->lastSeen))
			culprit = record;
	}

	return culprit;
}

bool NpcMind::HasNews(double now) const
{
	return std::any_of(memory.Records().begin(), memory.Records().end(), [&](const NpcRecord& record) { return IsNews(record, now); });
}

const NpcRecord* NpcMind::NearestAuthority(const vec3& from, double now) const
{
	const NpcRecord* best = nullptr;
	float bestDistance = 0.0f;

	for (const NpcRecord& record : memory.Records())
	{
		if (record.kind != NpcRecordKind::Ally || record.detail != "guard" || now - record.time > profile->report.guardMemory) continue;
		if (memory.Find(record.subject, NpcRecordKind::Body) != nullptr) continue; // it lies there: nobody to tell

		const float distance = Flat(from, record.position);
		if (best == nullptr || distance < bestDistance)
		{
			bestDistance = distance;
			best = &record;
		}
	}

	return best;
}

const NpcRecord* NpcMind::KnownVip(double now) const
{
	for (const NpcRecord& record : memory.Records())
	{
		if (record.kind != NpcRecordKind::Ally || record.detail != "vip" || now - record.time > NpcSituationTuning::Get().escort.vipMemory) continue;

		// A VIP that lies dead is the body's business, not the escort's.
		const NpcRecord* body = memory.Find(record.subject, NpcRecordKind::Body);
		if (body != nullptr && NpcBodyInfo::StateOfDetail(body->detail) == NpcBodyState::Dead) continue;

		return &record;
	}
	return nullptr;
}

void NpcMind::Bark(const char* bark)
{
	for (const NpcBarkRequest& request : outbox.barks)
	{
		if (request.bark == bark) return;
	}

	NpcBarkRequest request;
	request.bark = bark;
	outbox.barks.push_back(std::move(request));
}

void NpcMind::RequestAreaEvent(NpcAreaEvent type, const vec3& position, double now)
{
	// The area is told once in a while about the same kind of thing, not on every update of it.
	const auto last = lastAreaEvent.find(static_cast<int>(type));
	if (last != lastAreaEvent.end() && now - last->second < NpcSituationTuning::Get().messages.shoutCooldown) return;
	lastAreaEvent[static_cast<int>(type)] = now;

	NpcRequest request;
	request.type = NpcRequestType::AreaEvent;
	request.areaEvent = type;
	request.position = position;
	outbox.requests.push_back(std::move(request));
}

// The record of a target and what the NPC knows of who he really is (a false face, a possessed body, 16.4): what a call or a share carries.
std::vector<NpcRecord> NpcMind::TargetRecords(const NpcMeter& meter, double now) const
{
	std::vector<NpcRecord> records;

	const NpcRecord* seen = memory.Find(meter.subject, NpcRecordKind::Person);
	if (seen == nullptr) return records;
	records.push_back(*seen);

	const NpcDirector* director = NpcDirector::Get();
	const std::string face = director != nullptr ? director->ApparentOf(meter.subject) : meter.subject;
	for (const std::string& id : { meter.persona, meter.subject, face })
	{
		const NpcRecord* identity = memory.Find(id, NpcRecordKind::Identity);
		if (identity != nullptr && IsNews(*identity, now))
			records.push_back(*identity);
	}
	return records;
}

// A call: the part of what the sender knew that is about somebody hostile or about a body, to the others as a record they
// have only been told (certainty falls, the time stays). An NPC with a radio tells its squad too (7). A panicked civilian's call is
// a scream (14.1): it frightens those who hear it, and it screams once, whatever it screams about.
void NpcMind::Call(const NpcRecord& record, double now)
{
	Call(std::vector<NpcRecord>{ record }, now);
}

void NpcMind::Call(std::vector<NpcRecord> records, double now)
{
	const float cooldown = NpcSituationTuning::Get().messages.shoutCooldown;
	const bool scream = profile->morale.panics;

	const std::string key = scream || records.empty() ? std::string("scream") : records.front().subject;
	const auto last = lastShout.find(key);
	if (last != lastShout.end() && now - last->second < cooldown) return;
	lastShout[key] = now;

	NpcMessage message;
	message.kind = NpcMessageKind::Shout;
	message.scream = scream;
	message.records = std::move(records);

	if (profile->radio)
	{
		NpcMessage radio = message;
		radio.kind = NpcMessageKind::Radio;
		outbox.messages.push_back(std::move(radio));
	}

	outbox.messages.push_back(std::move(message));
}

// Panic (14.1): one scream, with whatever it knows of what is wrong.
void NpcMind::Scream(double now)
{
	Bark("scream");
	Call(CollectNews(now), now);
}

// What it tells the one it meets (7): the identified hostiles and the bodies it knows of, at most once in a while to the same one. Both
// stand while it is told. Telling an authority is what a witness is for: its duty is done.
void NpcMind::Report(const std::string& listener, bool authority, const vec3& at, double now)
{
	const NpcMessageTuning& messages = NpcSituationTuning::Get().messages;

	const auto last = lastReport.find(listener);
	if (last != lastReport.end() && now - last->second < messages.reportCooldown) return;

	NpcMessage message;
	message.kind = NpcMessageKind::Report;
	message.toId = listener;
	message.records = CollectNews(now);

	if (message.records.empty()) return;

	lastReport[listener] = now;
	outbox.messages.push_back(std::move(message));

	if (authority)
		reportDue = false;

	// In a fight nobody stops to talk.
	if (hostileSensed == false)
	{
		talkUntil = now + messages.report.delay;
		talkAt = at;
	}
}

// A crime seen (15.4): a record of it (the news for an authority) and the change of the culprit's standing with this NPC's faction. The
// same crime of the same culprit is noted once in the crime's cooldown.
void NpcMind::RecordCrime(const std::string& crime, const std::string& culprit, const vec3& where, double now)
{
	const NpcCrimeTuning* tuning = NpcFactionTable::CrimeOf(crime);
	if (tuning == nullptr) return;

	const std::string key = crime + ":" + culprit;
	const auto last = lastCrime.find(key);
	if (last != lastCrime.end() && now - last->second < tuning->cooldown) return;
	lastCrime[key] = now;

	NpcRecord record;
	record.subject = "crime:" + key;
	record.kind = NpcRecordKind::Crime;
	record.position = where;
	record.time = now;
	record.lastSeen = now;
	record.source = NpcRecordSource::Saw;
	record.detail = crime;
	record.lifetime = NpcPerceptionTuning::Get().alert.leadMaxAge;
	memory.Remember(record);

	RequestCrime(record);
}

void NpcMind::RequestCrime(const NpcRecord& crime)
{
	NpcRequest request;
	request.type = NpcRequestType::Crime;
	request.subject = crime.subject.substr(std::string("crime:").size() + crime.detail.size() + 1); // "crime:<crime>:<culprit>"
	request.record = crime;
	outbox.requests.push_back(std::move(request));
}

void NpcMind::Escalate(const std::string& subject)
{
	if (std::find(escalations.begin(), escalations.end(), subject) == escalations.end())
		escalations.push_back(subject);
}

const std::string& NpcMind::OffenceOf(const std::string& subject) const
{
	static const std::string none;

	for (const NpcMeter& meter : meters)
	{
		if (meter.subject == subject && meter.sensed)
			return meter.offence;
	}
	return none;
}

void NpcMind::Receive(const NpcMessage& message, double now)
{
	const float toldCertainty = NpcSituationTuning::Get().messages.toldCertainty;

	for (NpcRecord record : message.records)
	{
		// What is told about the NPC itself is no news to it (a shout of an enemy names the one who hears it as the hostile).
		if (record.subject == selfId) continue;

		// Only what is newer than what it knows is news: the same thing told twice changes nothing.
		const NpcRecord* have = memory.Find(record.subject, record.kind);
		if (have != nullptr && record.time <= have->time) continue;

		record.source = NpcRecordSource::Told;
		record.certainty *= toldCertainty;

		memory.Remember(record);

		Emit(NpcMindEventType::Heard, record.subject, record.position);

		// Somebody hostile is around, and the NPC has not seen it: an alarm to follow up.
		if (record.kind == NpcRecordKind::Person && record.detail == "hostile")
		{
			AddConcern(NpcConcernType::Alarm, record.subject, now);
			Bark("heard_shot");
		}

		// Somebody where it should not be, told: somebody who confronts such people goes to see (15.3).
		if (record.kind == NpcRecordKind::Person && IsOffence(record.detail) && profile->confront.enabled && alert < NpcAlert::Combat)
			AddConcern(NpcConcernType::Confront, record.subject, now);

		// A crime told of is a crime this NPC's faction knows of now (15.4).
		if (record.kind == NpcRecordKind::Crime)
			RequestCrime(record);

		// A body somebody found: it is looked into, unless the NPC has a fight on its hands (noted only).
		if (record.kind == NpcRecordKind::Body && alert < NpcAlert::Combat && NpcBodyInfo::StateOfDetail(record.detail) != NpcBodyState::Alive)
			AddConcern(NpcConcernType::Body, record.subject, now);
	}

	// A scream frightens those who care, the more the closer it is, and says where something is wrong.
	if (message.scream && profile->fear.scream > 0.0f)
	{
		const float radius = NpcSituationTuning::Get().messages.shout.radius;
		React(ReactionKind::Scream, message.origin, message.senderId, profile->fear.scream * std::max(0.0f, 1.0f - Flat(position, message.origin) / radius), now);

		NpcRecord event;
		event.subject = "scream:" + message.senderId;
		event.kind = NpcRecordKind::Event;
		event.position = message.origin;
		event.time = message.sentAt;
		event.source = NpcRecordSource::Heard;
		event.detail = "scream";
		memory.Remember(event);
	}
}

// A fight that a friend passed on (7, 25.20): the target is taken over as the sender has him, the record as it is (position, velocity, time, source,
// certainty), and the NPC is in Combat with him at full detection. What the meter held before is not asked about: no progress is shared, only the fight.
void NpcMind::ReceiveShare(const NpcMessage& message, double now)
{
	if (CanFight() == false) return;

	const float identify = NpcPerceptionTuning::Get().meter.identify;

	for (const NpcRecord& record : message.records)
	{
		if (record.subject == selfId) continue;

		memory.Remember(record);

		if (record.kind != NpcRecordKind::Person || record.detail != "hostile") continue;

		NpcMeter& meter = MeterOf(record.subject);
		meter.value = std::max(meter.value, identify);
		meter.lastStimulus = now;

		AddConcern(NpcConcernType::Threat, record.subject, now);
		lastHostileTime = now;
	}
}

void NpcMind::ProcessInbox(double now)
{
	std::vector<NpcMessage> messages;
	std::vector<NpcListen> listens;
	std::vector<NpcEnded> ended;
	std::vector<NpcWitnessed> witnessed;
	messages.swap(inbox.messages);
	listens.swap(inbox.listens);
	ended.swap(inbox.ended);
	witnessed.swap(inbox.witnessed);

	for (const NpcMessage& message : messages)
	{
		if (message.kind == NpcMessageKind::Share)
			ReceiveShare(message, now);
		else
			Receive(message, now);
	}

	// It was looking at the culprit when it did it: the crime is its own sight, and the culprit a hostile (15.4).
	for (const NpcWitnessed& crime : witnessed)
	{
		// A power is a crime too, and says more of who is who (16.5).
		if (crime.crime == "powerUse")
		{
			ReactToPower(crime, now);
			continue;
		}

		RecordCrime(crime.crime, crime.identity, crime.where, now);
		FearViolence(crime.culprit, crime.where, now);
		Escalate(crime.culprit);
	}

	// Somebody is telling it something: it stands and listens (not in a fight).
	for (const NpcListen& listen : listens)
	{
		if (hostileSensed) break;

		talkUntil = std::max(talkUntil, listen.until);
		talkAt = listen.at;
	}

	for (const NpcEnded& end : ended)
		Resolve(end.subject);

	if (ended.empty() == false && concerns.empty())
	{
		FinishSearch(now);
		Bark("search_end");
	}
}
