// The mind itself (NPC_AI_DESIGN.md 4 and 6): what the NPC knows, what it cares about, and the frame that
// turns one into the other. The parts that read the world, that talk and that size up a fight live in the
// files next to this one.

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

namespace
{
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

// What scares a civilian (14.1): the hostile it knows of, else the freshest body, scream or alarm sound.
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
		const bool armed = record.kind == NpcRecordKind::Person && record.detail == "armed" && now - record.lastSeen <= SafeAfter;

		// The shots of a friend (a guard firing: it wrote down the fight) are not what it runs from.
		const bool alarm = record.kind == NpcRecordKind::Event && record.detail != "scream" && NpcPerceptionTuning::Get().SoundFor(record.detail).concern == "alarm"
			&& memory.Find("fight:" + DangerSubject(record), NpcRecordKind::Person) == nullptr;
		const bool dangerous = armed || alarm || (record.kind == NpcRecordKind::Body && NpcBodyInfo::StateOfDetail(record.detail) != NpcBodyState::Alive);

		if (dangerous && (other == nullptr || record.time > other->time))
			other = &record;
	}

	return hostile != nullptr ? hostile : other;
}

// The hostile is its own subject; a sound is the one who made it ("sound:gunshot:<who>"), so what is heard and what is seen of one danger meet.
std::string NpcMind::DangerSubject(const NpcRecord& record)
{
	if (record.kind != NpcRecordKind::Event || record.subject.rfind("sound:", 0) != 0) return record.subject;

	const size_t colon = record.subject.find(':', 6);
	return colon == std::string::npos ? record.subject : record.subject.substr(colon + 1);
}

void NpcMind::StartPanic(const vec3& from, double now)
{
	if (profile->panics == false) return;

	lastDanger = now;
	if (panicking) return;

	const double due = now + PanicDelayBase + PanicDelayPerMetre * Flat(position, from) + RandomHelper::RandomFloat() * PanicDelaySpread;
	panicDue = std::min(panicDue, due);
}

// The panic starts when it is due, with one scream. It ends CalmAfter seconds after the last danger, which stays fresh while the one it
// fears is in view or a hunt for him goes on, or while a fight it heard goes on (a body it looks at is no such danger).
void NpcMind::UpdatePanic(double now)
{
	if (panicking == false)
	{
		if (now < panicDue) return;

		panicking = true;
		panicDue = 1.0e9;
		lastDanger = std::max(lastDanger, now);
		Scream(now);
		return;
	}

	const CombatCoordinator* director = CombatCoordinator::Get();
	const auto active = [&](const std::string& subject) { return director != nullptr && director->SubjectActive(subject); };

	if (const NpcRecord* danger = Danger(now))
	{
		const std::string subject = DangerSubject(*danger);
		if ((danger->kind == NpcRecordKind::Person && InView(subject)) || active(subject))
			lastDanger = now;
	}

	// A fight it heard the guards fire in keeps it panicking too, while that fight or the hunt after it goes on.
	for (const NpcRecord& record : memory.Records())
		if (record.kind == NpcRecordKind::Person && record.detail == "fight" && active(record.subject.substr(6)))
			lastDanger = now;

	if (now - lastDanger > CalmAfter)
		panicking = false;
}

bool NpcMind::BodyInfoOf(const std::string& id, double now, NpcBodyInfo& info)
{
	if (Level::Current == nullptr) return false;

	Entity* entity = Level::Current->FindEntityWithId(id);
	if (entity == nullptr) return false;

	if (const NpcBase* npc = dynamic_cast<const NpcBase*>(entity))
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

bool NpcMind::MakingOut(vec3& point, std::string* subject, bool* eyeing) const
{
	const NpcMeterTuning& tuning = NpcPerceptionTuning::Get().meter;

	for (const NpcMeter& meter : meters)
	{
		if (meter.kind != NpcRecordKind::Person || meter.sensed == false || meter.source != NpcRecordSource::Saw) continue;

		// A rising meter, or one that is eyeing a strange-looking person: the head stays on it (§9.2).
		const bool rising = meter.value >= tuning.notice && meter.value < tuning.identify && meter.value > meter.previous;
		if (meter.eyeing == false && rising == false) continue;

		point = meter.position;
		if (subject != nullptr) *subject = meter.subject;
		if (eyeing != nullptr) *eyeing = meter.eyeing && rising == false;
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
	inView.clear();
	armedSeen = false;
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
	SenseTouch(observer, now);
	HearSounds(observer, now, tuning);
	TrackKnown(now, tuning);
	DecayMeters(dt, now, tuning);
	PinCombat(tuning);

	for (NpcMeter& meter : meters)
		Evaluate(meter, now, tuning);

	UpdateCombatClock(now, tuning);
	UpdateShare(now);

	meters.erase(std::remove_if(meters.begin(), meters.end(),
		[](const NpcMeter& meter) { return meter.value <= 0.0f && meter.stimulated == false; }), meters.end());

	UpdateAlert(observer.position, dt, now, tuning);
	UpdatePanic(now);
}

// ── Damage ──────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcMind::OnDamaged(float amount, const std::string& attackerId, const vec3& origin, double now)
{
	StartPanic(origin, now);

	Emit(NpcMindEventType::Hurt, attackerId, origin);
	lastShotAtTime = now;
	if (amount > 0.0f)
		lastHurtTime = now;
	hurtBy = attackerId;
	hurtFrom = origin;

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
}

json NpcMind::Serialize(double now) const
{
	json data;

	data["alert"] = alert;
	data["panicking"] = panicking;
	data["panicAge"] = now - lastDanger;
	data["reportDue"] = reportDue;
	data["memory"] = memory.Serialize(now);
	data["lastHostileAge"] = now - lastHostileTime;
	data["shotAtAge"] = now - lastShotAtTime;
	data["hurtBy"] = hurtBy;
	data["hurtFrom"] = hurtFrom;
	data["lastConcernAge"] = now - lastConcernTime;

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
	lastCrime.clear();
	warned.clear();
	escalations.clear();
	inView.clear();
	outbox = NpcOutbox();
	inbox = NpcInbox();

	alert = data.value("alert", NpcAlert::Calm);
	panicking = data.value("panicking", false);
	lastDanger = now - data.value("panicAge", 1.0e9);
	panicDue = 1.0e9;
	reportDue = data.value("reportDue", false);
	talkUntil = -1.0e9;
	armedSeen = false;
	memory.Deserialize(data.value("memory", json::array()), now);
	lastHostileTime = now - data.value("lastHostileAge", 1.0e9);
	lastShotAtTime = now - data.value("shotAtAge", 1.0e9);
	hurtBy = data.value("hurtBy", std::string());
	hurtFrom = data.value("hurtFrom", vec3());
	lastConcernTime = now - data.value("lastConcernAge", 1.0e9);

	// The copy stays alive for the loop: items() of a temporary would read freed memory.
	const json warnedList = data.value("warned", json::object());
	for (const auto& entry : warnedList.items())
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
