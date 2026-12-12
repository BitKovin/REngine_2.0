#include "NpcMind.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <Physics.h>

#include "NpcDodge.h"
#include "../AreaZone.h"
#include "../Npc.h"
#include "../Director/NpcDirector.h"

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
	const hashed_string TagIllegalWeapon("illegal_weapon");
	const hashed_string TagViolence("violentCrime");
	const hashed_string TagCarrying("carrying_body");
	const hashed_string TagClimbing("climbing");
	const hashed_string TagPossessed("possessed");
	const hashed_string TagPanicking("panicking");

	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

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

	NpcAlert AlertFor(NpcConcernType type)
	{
		switch (type)
		{
		case NpcConcernType::Threat: return NpcAlert::Combat;
		case NpcConcernType::Alarm:
		case NpcConcernType::Body: return NpcAlert::Alarmed;
		default: return NpcAlert::Wary;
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

	// The person who took part in a crime: a Person record about it that is worth telling (hostile, or somebody where strangers do not belong).
	bool IsOffence(const std::string& detail)
	{
		return detail == "trespass" || detail == "brandish";
	}
}

bool NpcMind::IsPlayer(const std::string& subject)
{
	const auto cached = playerCache.find(subject);
	if (cached != playerCache.end())
		return cached->second;

	const std::shared_ptr<ObservationTarget> target = AiPerceptionSystem::GetObserverFromEntityId(subject);
	if (target == nullptr)
		return false; // not known yet: ask again next time

	const bool isPlayer = target->HasTag("player");
	playerCache.emplace(subject, isPlayer);
	return isPlayer;
}

NpcMeter& NpcMind::MeterOf(const std::string& subject)
{
	for (NpcMeter& meter : meters)
	{
		if (meter.subject == subject)
			return meter;
	}

	meters.emplace_back();
	meters.back().subject = subject;
	return meters.back();
}

float NpcMind::MeterValue(const std::string& subject) const
{
	for (const NpcMeter& meter : meters)
	{
		if (meter.subject == subject)
			return meter.value;
	}
	return 0.0f;
}

float NpcMind::VisionRangeScale() const
{
	return NpcPerceptionTuning::Get().vision.rangeScale[static_cast<int>(alert)];
}

void NpcMind::Emit(NpcMindEventType type, const std::string& subject, const vec3& position)
{
	NpcMindEvent event;
	event.type = type;
	event.subject = subject;
	event.position = position;
	events.push_back(std::move(event));
}

void NpcMind::Raise(NpcAlert level, double now)
{
	if (level > alert)
		alert = level;

	lastConcernTime = now;
}

void NpcMind::AddConcern(NpcConcernType type, const std::string& subject, double now)
{
	Raise(AlertFor(type), now);

	for (NpcConcern& concern : concerns)
	{
		if (concern.subject != subject) continue;

		if (type > concern.type)
			concern.type = type; // never downgraded while it stands

		concern.time = std::max(concern.time, now);
		return;
	}

	NpcConcern concern;
	concern.subject = subject;
	concern.type = type;
	concern.time = now;
	concerns.push_back(std::move(concern));
}

const NpcConcern* NpcMind::TopConcern() const
{
	const NpcConcern* best = nullptr;

	for (const NpcConcern& concern : concerns)
	{
		if (best == nullptr || concern.type > best->type || (concern.type == best->type && concern.time > best->time))
			best = &concern;
	}

	return best;
}

vec3 NpcMind::ConcernPosition(const NpcConcern& concern) const
{
	const NpcRecord* record = memory.FindPlace(concern.subject);
	return record ? record->position : vec3();
}

const NpcRecord* NpcMind::AllyFight(double now, double window) const
{
	const NpcRecord* freshest = nullptr;

	for (const NpcConcern& concern : concerns)
	{
		if (concern.type != NpcConcernType::Alarm) continue;

		const NpcRecord* record = memory.Find(concern.subject, NpcRecordKind::Person);
		if (record == nullptr || record->detail != "fight" || now - record->time > window) continue;

		if (freshest == nullptr || record->time > freshest->time)
			freshest = record;
	}

	return freshest;
}

// What it is afraid of (14.1): the hostile it knows of, else the freshest body, scream or alarm sound.
const NpcRecord* NpcMind::Danger(double now) const
{
	const NpcRecord* hostile = nullptr;
	const NpcRecord* other = nullptr;

	for (const NpcRecord& record : memory.Records())
	{
		if (record.kind == NpcRecordKind::Person && record.detail == "hostile")
		{
			if (hostile == nullptr || record.time > hostile->time)
				hostile = &record;
			continue;
		}

		// A stranger with a weapon drawn is a danger only while it is in view (or just was).
		const bool armed = record.kind == NpcRecordKind::Person && record.detail == "armed" && now - record.lastSeen <= NpcPerceptionTuning::Get().fear.safeAfter;

		const bool dangerous = armed || (record.kind == NpcRecordKind::Body && NpcBodyInfo::StateOfDetail(record.detail) != NpcBodyState::Alive)
			|| (record.kind == NpcRecordKind::Event && record.detail != "scream" && NpcPerceptionTuning::Get().SoundFor(record.detail).concern == "alarm");

		if (dangerous && (other == nullptr || record.time > other->time))
			other = &record;
	}

	return hostile != nullptr ? hostile : other;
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

bool NpcMind::BodyInfoOf(const std::string& id, double now, NpcBodyInfo& info)
{
	if (Level::Current == nullptr) return false;

	Entity* entity = Level::Current->FindEntityWithId(id);
	if (entity == nullptr) return false;

	if (const Npc* npc = dynamic_cast<const Npc*>(entity))
	{
		info = npc->GetBodyInfo();
		return info.state != NpcBodyState::Alive;
	}

	// The older NPC classes only have dead ones, and no notion of when or how.
	info = NpcBodyInfo();
	info.since = now;
	return true;
}

bool NpcMind::Sees(const std::string& subject) const
{
	for (const NpcMeter& meter : meters)
	{
		if (meter.subject == subject)
			return meter.sensed && meter.source == NpcRecordSource::Saw;
	}
	return false;
}

bool NpcMind::MakingOut(vec3& point, std::string* subject) const
{
	const NpcMeterTuning& tuning = NpcPerceptionTuning::Get().meter;

	for (const NpcMeter& meter : meters)
	{
		if (meter.kind != NpcRecordKind::Person || meter.sensed == false || meter.source != NpcRecordSource::Saw) continue;
		if (meter.value < tuning.notice || meter.value >= tuning.identify || meter.value <= meter.previous) continue;

		point = meter.position;
		if (subject != nullptr) *subject = meter.subject;
		return true;
	}
	return false;
}

bool NpcMind::InView(const std::string& subject) const
{
	return std::find(inView.begin(), inView.end(), subject) != inView.end();
}

bool NpcMind::SeenState(const std::string& subject, TargetMotion& motion, float& visibility) const
{
	for (const NpcMeter& meter : meters)
	{
		if (meter.subject == subject && meter.sensed && meter.source == NpcRecordSource::Saw)
		{
			motion = meter.motion;
			visibility = meter.visibility;
			return true;
		}
	}
	return false;
}

double NpcMind::LastSeen(const std::string& subject) const
{
	const NpcRecord* record = memory.Find(subject, NpcRecordKind::Person);
	return record ? record->lastSeen : -1.0e9;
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

bool NpcMind::CalmingDown(double now) const
{
	return profile->calm.calmTime > 0.0f && now - scaredAt < profile->calm.calmTime;
}

bool NpcMind::Avoids(const vec3& place, double now) const
{
	return hasAvoid && now - avoidAt < profile->calm.avoidTime && Flat(place, avoidPlace) <= profile->calm.avoidRadius;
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

bool NpcMind::HasConcern(const std::string& subject) const
{
	return std::any_of(concerns.begin(), concerns.end(), [&](const NpcConcern& concern) { return concern.subject == subject; });
}

void NpcMind::SearchingFor(const std::string& subject)
{
	const float yellowFull = NpcPerceptionTuning::Get().meter.suspect;

	for (NpcMeter& meter : meters)
	{
		if (meter.subject == subject && meter.kind == NpcRecordKind::Person && meter.value >= yellowFull)
			meter.searching = true;
	}
}

void NpcMind::Resolve(const std::string& subject)
{
	concerns.erase(std::remove_if(concerns.begin(), concerns.end(),
		[&](const NpcConcern& concern) { return concern.subject == subject; }), concerns.end());
}

void NpcMind::Forgive(const std::string& subject)
{
	for (NpcMeter& meter : meters)
	{
		if (meter.subject != subject) continue;

		meter.value = 0.0f;
		meter.previous = 0.0f;
		meter.offence.clear();
	}

	Resolve(subject);
}

void NpcMind::Dazed(bool wipeMemory, double now)
{
	meters.clear();
	concerns.clear();
	events.clear();
	escalations.clear();
	companions.clear();
	greetings.clear();
	warned.clear();
	outbox = NpcOutbox();
	inbox = NpcInbox();

	hostileSensed = false;
	surrendered = false;
	reportDue = false;
	lastHostileTime = -1.0e9;
	lastConcernTime = now;

	if (wipeMemory)
	{
		memory.Clear();
		fear = 0.0f;
		alert = NpcAlert::Calm;
	}
	else
	{
		alert = std::max(alert, NpcAlert::Wary);
	}
}

void NpcMind::FinishSearch(double now)
{
	if (alert == NpcAlert::Alarmed)
		alert = NpcAlert::Wary;

	lastConcernTime = now;
}

void NpcMind::Update(const Observer& observer, float dt, double now)
{
	const NpcPerceptionTuning& tuning = NpcPerceptionTuning::Get();

	hostileSensed = false;
	hostilesSeen = 0;
	alliesSeen = 0;
	officerNear = false;
	inView.clear();
	aimedAt = false;
	armedSeenBefore = armedSeen;
	armedSeen = false;
	panickersSeen = 0;
	position = observer.position;

	for (NpcMeter& meter : meters)
	{
		meter.previous = meter.value;
		meter.stimulated = false;
		meter.sensed = false;
		meter.curiousSound = false;
		meter.offence.clear();
	}

	// Somebody who was warned and did not listen, or was seen doing worse: a hostile from here on, and the crossing is seen by Evaluate.
	for (const std::string& subject : escalations)
	{
		NpcMeter& meter = MeterOf(subject);
		meter.previous = std::min(meter.previous, tuning.meter.suspect - 0.001f);
		meter.value = std::max(meter.value, tuning.meter.identify);
		meter.lastStimulus = now;
		meter.lastSight = now;
		meter.stimulated = true;
		if (const NpcRecord* known = memory.Find(subject, NpcRecordKind::Person))
			meter.position = known->position;
	}
	escalations.clear();

	SenseSight(observer, dt, now, tuning);
	SenseScent(now);
	SenseTouch(observer, now);
	HearSounds(observer, now, tuning);
	TrackKnown(now, tuning);
	DecayMeters(dt, now, tuning);
	PinCombat(tuning);
	ResolveReactions(now);

	// Panic is catching: the ones it sees run frighten it, a little (weaker than what happened, up to the limit of the profile).
	const NpcReactTuning& react = profile->react;
	if (panickersSeen > 0 && fear < react.contagionMax)
		fear = std::min(react.contagionMax, fear + react.contagion * static_cast<float>(panickersSeen) * dt);

	for (NpcMeter& meter : meters)
		Evaluate(meter, now, tuning);

	UpdateCombatClock(now, tuning);
	UpdateShare(now);

	meters.erase(std::remove_if(meters.begin(), meters.end(),
		[](const NpcMeter& meter) { return meter.value <= 0.0f && meter.stimulated == false; }), meters.end());

	UpdateMissing(observer, now, tuning);
	UpdateAlert(observer.position, dt, now, tuning);
	UpdateMorale(dt, now);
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

// Shared combat is full detection (decision 8, 10.1): an NPC that is after a player in a hunt that is still Combat has identified him, as
// far as the group's contact goes. Only the meter; what it knows of where he is stays what it saw or was told. The director says who.
void NpcMind::PinCombat(const NpcPerceptionTuning& tuning)
{
	const NpcDirector* director = NpcDirector::Get();
	if (director == nullptr) return;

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

// ── Damage ──────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcMind::OnDamaged(float amount, const std::string& attackerId, const vec3& origin, double now)
{
	const NpcPerceptionTuning& tuning = NpcPerceptionTuning::Get();

	if (amount >= tuning.fear.heavyDamageThreshold)
		fear = std::min(1.0f, fear + tuning.fear.heavyDamage);

	Emit(NpcMindEventType::Hurt, attackerId, origin);
	lastShotAtTime = now;
	if (amount > 0.0f)
		lastHurtTime = now;

	// Hit by someone it is looking at: that one is the hostile. Otherwise a shot from over there.
	NpcMeter* meter = nullptr;
	for (NpcMeter& candidate : meters)
	{
		if (candidate.subject == attackerId)
			meter = &candidate;
	}

	const bool seen = meter != nullptr && meter->kind == NpcRecordKind::Person && now - meter->lastSight < 1.0;
	const std::string subject = attackerId.empty() ? std::string("attacker") : attackerId;

	NpcRecord record;
	record.subject = subject;
	record.kind = NpcRecordKind::Person;
	record.position = origin;
	record.time = now;
	record.source = NpcRecordSource::Felt;
	record.detail = seen ? "hostile" : "shooter";
	record.lastSeen = seen ? now : -1.0e9;
	memory.Remember(record);

	if (seen)
	{
		meter->value = 1.0f;
		meter->lastStimulus = now;
		lastHostileTime = now;
	}

	AddConcern(seen ? NpcConcernType::Threat : NpcConcernType::Alarm, subject, now);
	RequestAreaEvent(NpcAreaEvent::Fight, origin, now);
}

json NpcMind::Serialize(double now) const
{
	json data;

	data["alert"] = alert;
	data["fear"] = fear;
	data["reportDue"] = reportDue;
	data["memory"] = memory.Serialize(now);
	data["lastHostileAge"] = now - lastHostileTime;
	data["shotAtAge"] = now - lastShotAtTime;
	data["lastConcernAge"] = now - lastConcernTime;
	data["scaredAge"] = now - scaredAt;
	data["avoidAge"] = hasAvoid ? now - avoidAt : -1.0;
	data["avoidPlace"] = avoidPlace;

	json warnedList = json::object();
	for (const auto& entry : warned)
		warnedList[entry.first] = { { "age", now - entry.second.time }, { "left", entry.second.left } };
	data["warned"] = std::move(warnedList);

	json meterList = json::array();
	for (const NpcMeter& meter : meters)
	{
		json item = meter;
		item["lastStimulus"] = now - meter.lastStimulus;
		item["lastSight"] = now - meter.lastSight;
		meterList.push_back(std::move(item));
	}
	data["meters"] = std::move(meterList);

	json concernList = json::array();
	for (const NpcConcern& concern : concerns)
	{
		json item = concern;
		item["time"] = now - concern.time;
		concernList.push_back(std::move(item));
	}
	data["concerns"] = std::move(concernList);

	return data;
}

void NpcMind::Deserialize(const json& data, double now)
{
	meters.clear();
	concerns.clear();
	events.clear();
	playerCache.clear();
	lastShout.clear();
	lastReport.clear();
	lastAreaEvent.clear();
	lastCrime.clear();
	warned.clear();
	escalations.clear();
	companions.clear();
	greetings.clear();
	inView.clear();
	outbox = NpcOutbox();
	inbox = NpcInbox();

	alert = data.value("alert", NpcAlert::Calm);
	fear = data.value("fear", 0.0f);
	reportDue = data.value("reportDue", false);
	talkUntil = -1.0e9;
	armedSeen = false;
	armedSeenBefore = false;
	memory.Deserialize(data.value("memory", json::array()), now);
	lastHostileTime = now - data.value("lastHostileAge", 1.0e9);
	lastShotAtTime = now - data.value("shotAtAge", 1.0e9);
	lastConcernTime = now - data.value("lastConcernAge", 1.0e9);
	scaredAt = now - data.value("scaredAge", 1.0e9);
	const double avoidAge = data.value("avoidAge", -1.0);
	hasAvoid = avoidAge >= 0.0;
	avoidAt = now - avoidAge;
	avoidPlace = data.value("avoidPlace", vec3());

	for (const auto& entry : data.value("warned", json::object()).items())
		warned[entry.key()] = Warning{ now - entry.value().value("age", 0.0), entry.value().value("left", false) };

	if (data.contains("meters"))
	{
		for (const json& item : data["meters"])
		{
			NpcMeter meter = item.get<NpcMeter>();
			meter.lastStimulus = now - meter.lastStimulus;
			meter.lastSight = now - meter.lastSight;
			meter.previous = meter.value;
			meters.push_back(std::move(meter));
		}
	}

	if (data.contains("concerns"))
	{
		for (const json& item : data["concerns"])
		{
			NpcConcern concern = item.get<NpcConcern>();
			concern.time = now - concern.time;

			// A concern needs the record it points at; one saved without it (an older save) is dropped.
			if (memory.FindPlace(concern.subject))
				concerns.push_back(std::move(concern));
		}
	}
}
