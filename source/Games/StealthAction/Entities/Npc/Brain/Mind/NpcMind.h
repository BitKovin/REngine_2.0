#pragma once

// What an NPC makes of what it perceives (NPC_AI_DESIGN.md §6): awareness meters, memory records, concerns, alert
// and fear. The Mind reads the observer's results and decides nothing about movement: the skills read the Mind.
// Worker thread only (it is updated from the NPC's AsyncUpdate).

#include <AiPerception/Observer.h>
#include <AiPerception/ObservationTarget.h>

#include "NpcBodyInfo.h"
#include "../NpcData.h"
#include "NpcMemory.h"
#include "NpcMessage.h"
#include "NpcSounds.h"

#include <map>
#include <string>
#include <vector>

class Npc;

enum class NpcAlert : int
{
	Calm,
	Wary,
	Alarmed,
	Combat
};

inline const char* NpcAlertName(NpcAlert alert)
{
	switch (alert)
	{
	case NpcAlert::Calm: return "calm";
	case NpcAlert::Wary: return "wary";
	case NpcAlert::Alarmed: return "alarmed";
	default: return "combat";
	}
}

// The level a data file names ("wary"); calm when it is not one.
inline NpcAlert NpcAlertByName(const std::string& name)
{
	for (NpcAlert alert : { NpcAlert::Wary, NpcAlert::Alarmed, NpcAlert::Combat })
	{
		if (name == NpcAlertName(alert)) return alert;
	}
	return NpcAlert::Calm;
}

// What the NPC has to look into. Ordered by weight: a threat outranks an alarm outranks a body outranks curiosity.
enum class NpcConcernType : int
{
	Curious,
	Confront, // a stranger where strangers are not welcome, or with a weapon drawn where that is not allowed: speak to it (15.3)
	Body,    // a body was found (dead or out cold): look after it
	Alarm,
	Threat
};

inline const char* NpcConcernName(NpcConcernType type)
{
	switch (type)
	{
	case NpcConcernType::Confront: return "confront";
	case NpcConcernType::Body: return "body";
	case NpcConcernType::Alarm: return "alarm";
	case NpcConcernType::Threat: return "threat";
	default: return "curious";
	}
}

// Where to look is not stored here: it is the position of the subject's record in the NPC's memory (§4.1 rule 1: a person,
// a body, an event, an object), which always exists while the concern does.
struct NpcConcern
{
	std::string subject;                           // who or what it is about; one concern per subject
	NpcConcernType type = NpcConcernType::Curious;
	double time = 0.0;                             // when it was last raised

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcConcern, subject, type, time)
};

// Awareness of one subject, 0..1 (§6.2): two equal halves of one meter. Below `suspect` (yellow) it saw something; from there to
// `identify` (red) it saw the target.
struct NpcMeter
{
	std::string subject;
	NpcRecordKind kind = NpcRecordKind::Person;   // a person, or a body (what is being made out)
	float value = 0.0f;
	double lastStimulus = -1.0e9;
	double lastSight = -1.0e9;       // sound alone never reaches red
	bool searching = false;          // lost, and being searched for: held at yellow full for as long as the search lasts (§6.2)
	bool asked = false;              // an acquaintance that took it for somebody else, asked what was wrong, and is waiting for the answer (16.3)

	// Not saved (they start again after a load): when the NPC's Combat with this subject began (-1: it is not in Combat with him, 25.20), and
	// when it may share the subject next.
	double combatSince = -1.0;
	double shareAt = -1.0e9;

	// Per update, not saved: where and how the subject was perceived this update. The place the NPC remembers is the
	// Person record in its memory.
	float previous = 0.0f;           // value when the update began (threshold crossings)
	bool stimulated = false;
	bool sensed = false;             // seen during this update
	vec3 position = vec3();
	NpcRecordSource source = NpcRecordSource::Saw;
	bool curiousSound = false;       // a sound that is worth looking into pushed it past notice this update
	std::string offence;             // what the subject is judged to be doing wrong in view this update: "trespass" or "brandish" ("" for nothing, or for a hostile)
	TargetMotion motion = TargetMotion::Walk;  // how the subject was moving when it was seen (what a shooter leads and misses by)
	float visibility = 1.0f;         // how well it was visible (stance, powers): the target's own scale
	std::string persona;             // who it looked like this update ("" when it was only heard): what a crime of it is on the name of

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMeter, subject, kind, value, lastStimulus, lastSight, searching, asked)
};

enum class NpcMindEventType
{
	Noticed,    // a meter crossed notice: glance
	Suspected,  // crossed yellow full: it saw something
	Identified, // crossed red full: it saw the target, it is the hostile
	Heard,      // a sound
	Hurt
};

struct NpcMindEvent
{
	NpcMindEventType type = NpcMindEventType::Noticed;
	std::string subject;
	vec3 position = vec3();
};

// How steady the NPC is (6.5, 14.1, 17.10): uneasy glances and steps away; shaken (scared) prefers cover, aims worse and backs away;
// broken (panic) runs or surrenders until its fear falls to the rally level.
enum class NpcMorale : int
{
	Steady,
	Uneasy,
	Shaken,
	Broken
};

class NpcMind
{
public:

	NpcAlert alert = NpcAlert::Calm;
	float fear = 0.0f;
	NpcMemory memory;

	void Setup(const NpcProfile* newProfile) { profile = newProfile; }

	// Who this is, and the squad it belongs to (its members are the ones it notices missing, §13.3). Squads are named in the map.
	void SetSelf(const std::string& id, const std::string& squadName, const std::string& factionId)
	{
		selfId = id;
		faction = factionId;
		squad = squadName;
		squadTag = squadName.empty() ? hashed_string() : hashed_string("squad:" + squadName);
	}

	// One update from the observer's results. `now` is game time.
	void Update(const Observer& observer, float dt, double now);

	// A hit. `origin` is where it came from as far as the NPC can tell (the shot's direction); `attackerId` may be empty.
	void OnDamaged(float amount, const std::string& attackerId, const vec3& origin, double now);

	// The concern to act on now: the heaviest, the newest among equals. Null when there is none.
	const NpcConcern* TopConcern() const;

	// Where a concern points: the position of its subject's record.
	vec3 ConcernPosition(const NpcConcern& concern) const;

	// The shots of a friend heard within `window` seconds (17.7): the newest record of where the fight is, as far as the NPC can
	// tell, which says nothing of who it is against. Null when there are none.
	const NpcRecord* AllyFight(double now, double window) const;

	// The NPC was woken after being out cold: it remembers where it went down and goes to look into it (§13.1).
	void OnWoken(const vec3& where, double now);

	const std::vector<NpcConcern>& Concerns() const { return concerns; }
	const std::vector<NpcMeter>& Meters() const { return meters; }

	// The NPC is searching for a subject it lost (it is in the search situation): once it is out of sight its meter is held at
	// yellow full until the search is over. Meters that never got to yellow full are left alone.
	void SearchingFor(const std::string& subject);

	// The investigator looked into a subject's concern and found nothing more.
	void Resolve(const std::string& subject);

	// What the director handed over since the last update (messages told on, situations that ended): called first in the
	// NPC's update, before the senses.
	void ProcessInbox(double now);

	// The subject is being seen right now (this update), and when it was last seen by this NPC or by whoever told it.
	bool Sees(const std::string& subject) const;

	// The person is in sight this update, whatever it is to the NPC (a friend too, which Sees does not say: it is about the meter).
	bool InView(const std::string& subject) const;

	// A fighter that has not given up or broken: the ones a shared fight (25.20) is for.
	bool CanFight() const;

	// In Combat with this subject (25.20): alert Combat on him, his meter full, a hostile record of him and a threat concern about him.
	bool InCombatWith(const std::string& subject) const
	{
		for (const NpcMeter& meter : meters)
		{
			if (meter.subject == subject && meter.combatSince >= 0.0) return true;
		}
		return false;
	}

	// It knows this one to be a hostile.
	bool IsHostile(const std::string& subject) const
	{
		const NpcRecord* record = memory.Find(subject, NpcRecordKind::Person);
		return record != nullptr && record->detail == "hostile";
	}

	// ── Identity (16) ───────────────────────────────────────────────────────────────────────────────────────────────

	// It has been through something that left it out of it (possessed, mesmerized): the time is lost, and with it what it was thinking
	// of (the memory too, when it is wiped, 16.5); it comes to calm, or wary.
	void Dazed(bool wipeMemory, double now);
	double LastSeen(const std::string& subject) const;

	// No concern is left to look into: an Alarmed NPC calms to Wary.
	void FinishSearch(double now);

	// A hostile is being seen right now.
	bool SeesHostile() const { return hostileSensed; }

	// A person in sight whose awareness is going up and is not full yet: it is being made out, and the head stays on it (9.2). Where it is seen.
	bool MakingOut(vec3& point, std::string* subject = nullptr) const;

	// When a hostile was last in sight.
	double LastHostileTime() const { return lastHostileTime; }

	NpcMorale Morale() const { return morale; }

	// ── Reaction (14.1, 25.15) ──────────────────────────────────────────────────────────────────────────────────────

	// It has heard or seen something and has not reacted to it yet: it stands and turns to `at` (the delay of a reaction grows with the distance,
	// so a room reacts as a wave).
	bool Startled(double now, vec3& at) const;

	// A moment after a shot it did not see or a far blast: down on one knee, looking at `at`, before it calmly goes away or hides.
	bool Frozen(double now, vec3& at) const;

	// The way the panicking people it has seen lately run (unit, flat); false when none is known. A civilian with no danger to run from follows it.
	bool HerdDirection(double now, vec3& direction) const;

	// Who a danger is, for the Panic situation that groups its witnesses: the hostile itself, and for a sound the one who made it.
	static std::string DangerSubject(const NpcRecord& record);

	// It is panicking (broken). The mind belongs to the worker thread, the others read this through the tag of its observation target.
	bool Panicking() const { return morale == NpcMorale::Broken; }

	// What it is afraid of (14.1): the freshest hostile it knows of, else the freshest body, armed stranger or alarm sound (a shot, a blast) it
	// knows of. A scream is no danger of its own: it frightens, and the ones who hear it run the way the others run. Null when it knows of
	// nothing to be afraid of.
	const NpcRecord* Danger(double now) const;

	// What it keeps away from while it carries news (14.2, 25.15): the danger it knows of that can hurt it (not a body), else the culprit of what it
	// witnessed as it last saw him. Null when there is none.
	const NpcRecord* ReportDanger(double now) const;

	// Whether a gun is aimed at it right now (the player's aim cone, close by), as the rules of its profile have it.
	bool AimedAt() const { return aimedAt; }

	// ── Strangers, offences and crimes (15) ─────────────────────────────────────────────────────────────────────────

	// What the subject is in view doing wrong this update ("trespass", "brandish"), "" when nothing (or when it is a hostile already).
	const std::string& OffenceOf(const std::string& subject) const;

	// A warning was given to the subject (the confront skill): coming back within the profile's return window is a fight at once.
	void NoteWarning(const std::string& subject, double now) { warned[subject] = Warning{ now, false }; }

	// It was warned and did not listen (or came back): from the next update it is a hostile for this NPC.
	void Escalate(const std::string& subject);

	// It was warned and the subject put it right: what it made of the subject is forgotten (the meter goes down, nothing is left to look into).
	void Forgive(const std::string& subject);

	// Who the news it carries is about: the culprits of the crimes it knows of and the hostiles it identified (the witness icon, 18.1).
	std::vector<std::string> NewsSubjects(double now) const;

	// It has news it has to tell an authority (staff that were ignored): the report skill takes it from here.
	void MarkReportDue() { reportDue = true; }

	// ── Calming down (14.2) ─────────────────────────────────────────────────────────────────────────────────────────

	// It was afraid not long ago (fear has not been under the calm level for the calm time): it stays put and watches.
	bool CalmingDown(double now) const;

	// Where it was afraid (the place of the danger), for the gaze while it calms down.
	const vec3& AvoidPlace() const { return avoidPlace; }
	bool HasAvoidPlace() const { return hasAvoid; }

	// The routine must not take it to this place (near where the trouble was, not long ago).
	bool Avoids(const vec3& place, double now) const;

	// ── Telling (14.2, 7) ───────────────────────────────────────────────────────────────────────────────────────────

	// It has seen a crime, a culprit or a body (a witness), or has been spared by a hostile it gave itself up to, and has not yet
	// told an authority. The news itself is in the memory: the hostile it identified, the bodies it found.
	bool ReportDue() const { return reportDue; }
	bool HasNews(double now) const;

	// The authority it knows of that is nearest to `from` (a guard seen not long ago, not known to be dead), or null.
	const NpcRecord* NearestAuthority(const vec3& from, double now) const;

	// The VIP of its squad that it covers, as far as it knows where it is (null when it has not seen it for long).
	const NpcRecord* KnownVip(double now) const;

	// Reporting (or being reported to) is standing and talking for the report's time (7): where the other one stands.
	bool Talking(double now) const { return now < talkUntil; }
	const vec3& TalkPoint() const { return talkAt; }

	// Broken and giving up: the flee skill decides this when there is nowhere to run, or a hostile that aims at it stands close.
	bool Surrendered() const { return surrendered; }
	void SetSurrendered(bool value) { surrendered = value; }

	// When the NPC last took a hit that hurt (the fight moves a shooter that is being hit).
	double LastHurtTime() const { return lastHurtTime; }

	// Whether a shot hit it or passed close within the last `window` seconds (a task point is cut at once for a NPC that is being shot at).
	bool ShotAtWithin(double now, float window) const { return now - lastShotAtTime <= window; }

	// How a subject that is in view moves and how well it can be seen, as it was this update; false when it is not in view.
	bool SeenState(const std::string& subject, TargetMotion& motion, float& visibility) const;

	// Meter value for a subject, 0 when there is none.
	float MeterValue(const std::string& subject) const;

	// Messages and requests for the director, and what it handed back. The NPC stamps the sender on the messages and the
	// director empties the outbox (main thread, after the NPCs' updates); the inbox is filled the same way and read first.
	NpcOutbox outbox;
	NpcInbox inbox;

	// Asks the director for a part in a situation, gives it up, or reports how a role is going.
	void Request(NpcRequestType type, SituationKind kind, const std::string& subject, NpcProgress progress = NpcProgress::Resolved)
	{
		NpcRequest request;
		request.type = type;
		request.kind = kind;
		request.subject = subject;
		request.progress = progress;
		outbox.requests.push_back(std::move(request));
	}

	// The alarm runner rings the bell at `bell` and tells what it knows of the intruder; a guard has tended an unconscious
	// body and shakes it awake.
	void RequestAlarm(const vec3& bell, const NpcRecord& intruder)
	{
		NpcRequest request;
		request.type = NpcRequestType::RaiseAlarm;
		request.position = bell;
		request.record = intruder;
		outbox.requests.push_back(std::move(request));
	}

	void RequestWake(const std::string& body)
	{
		NpcRequest request;
		request.type = NpcRequestType::WakeBody;
		request.subject = body;
		outbox.requests.push_back(std::move(request));
	}

	// Something the NPC would like to say; the director decides whether it is heard (§18.2).
	void Bark(const char* bark);

	// An event the area keeps a floor under its alert for (§6.4).
	void RequestAreaEvent(NpcAreaEvent type, const vec3& position, double now);

	// Events of the last update (glance targets); the owner clears them after reading.
	const std::vector<NpcMindEvent>& Events() const { return events; }
	void ClearEvents() { events.clear(); }

	// Range multiplier of the vision zones for the current alert.
	float VisionRangeScale() const;

	// Times are saved as ages, so a load restores them whatever the game time is.
	json Serialize(double now) const;
	void Deserialize(const json& data, double now);

private:

	const NpcProfile* profile = nullptr;

	// Whether a subject is a player, asked once per subject: tags change every frame.
	std::map<std::string, bool> playerCache;

	// A reaction to an event comes later (14.1): it is classified by what the NPC makes of it when it is due.
	enum class ReactionKind { Violence, Gunshot, Blast, Scream };
	struct Reaction
	{
		ReactionKind kind = ReactionKind::Gunshot;
		double due = 0.0;
		vec3 origin = vec3();
		std::string subject;
		float amount = 0.0f;    // a scream: the fear it brings
	};

	std::vector<NpcMeter> meters;
	std::vector<NpcConcern> concerns;
	std::vector<NpcMindEvent> events;

	std::vector<std::string> inView;   // the people in sight this update, whatever they are to it
	bool hostileSensed = false;
	NpcMorale morale = NpcMorale::Steady;
	bool surrendered = false;
	bool aimedAt = false;            // this update
	bool armedSeen = false;          // a stranger with a weapon drawn is in view (this update, and the one before)
	bool armedSeenBefore = false;
	bool reportDue = false;
	double talkUntil = -1.0e9;
	vec3 talkAt = vec3();
	vec3 position = vec3();          // where the NPC's eyes are, as of the last update
	int hostilesSeen = 0;            // this update, identified hostiles in view...
	int alliesSeen = 0;              // ...and friends of its faction
	bool officerNear = false;        // an officer of its faction is in view and close
	double lastHostileTime = -1.0e9;
	double lastHurtTime = -1.0e9;
	double lastShotAtTime = -1.0e9;
	double lastConcernTime = -1.0e9;
	struct Warning
	{
		double time = 0.0;
		bool left = false;   // it was seen putting it right (or went out of sight) since: coming back is a fight at once
	};
	std::map<std::string, Warning> warned;    // per subject, the warning it got (15.3)
	std::vector<std::string> escalations;     // subjects that are hostile from the next update on
	std::map<std::string, double> lastCrime;  // per "crime:subject", when this NPC last made a record of it
	double scaredAt = -1.0e9;                 // when its fear was last at or over the calm level
	std::vector<Reaction> reactions;          // events that it has not reacted to yet
	double startledUntil = -1.0e9;
	vec3 startlePoint = vec3();
	double frozenUntil = -1.0e9;
	vec3 freezePoint = vec3();

	// The panicking people it saw (the tag of their observation target): where, and the way they were going between two sightings.
	struct Panicker
	{
		std::string id;
		vec3 position = vec3();
		vec3 heading = vec3();   // m/s, flat
		double seen = 0.0;
		double sampledAt = 0.0;
	};
	std::vector<Panicker> panickers;
	int panickersSeen = 0;                    // this update
	vec3 panickerAt = vec3();                 // where one of them was (the place it looks at while it is afraid of what it saw)
	bool hasAvoid = false;
	vec3 avoidPlace = vec3();
	double avoidAt = -1.0e9;
	std::string faction;
	std::map<std::string, double> lastShout; // per subject, when this NPC last called out about it
	std::map<std::string, double> lastReport; // per squadmate, when this NPC last told it what it knows
	std::map<int, double> lastAreaEvent;      // per kind of event, when the area was last told

	// An acquaintance greets the person it knows (16.3), per person: when, and whether it was answered (by stopping).
	struct Greeting
	{
		double started = -1.0e9;
		double nextAt = -1.0e9;
		bool answered = false;
	};
	std::map<std::string, Greeting> greetings;

	std::string selfId;
	std::string squad;
	hashed_string squadTag;

	// A squadmate that is around (§13.3).
	struct Companion
	{
		std::string id;
		vec3 position = vec3();    // where it was last sensed
		double lastSensed = -1.0e9;
		float company = 0.0f;      // seconds in earshot
		double nextAllowed = 0.0;  // no new worry about it before this
		bool vip = false;          // the VIP its bodyguard covers: lost sight of for `vipSilentTime`, it is missing (14.3)
	};

	std::vector<Companion> companions;

	NpcMeter& MeterOf(const std::string& subject);

	// What the NPC makes of a stranger in view (6.3): how suspicious it looks, and what it is doing wrong when that is a matter for words.
	struct Stance
	{
		float suspicion = 0.0f;
		const char* offence = "";
		bool legit = false;         // a person it knows, who is where it may be: only odd behaviour makes it suspicious (16.2, 16.3)
	};

	// Who somebody in view looks like (16.1): the person whose face it wears, or itself, and what the NPC makes of that person.
	struct Persona
	{
		std::string id;                  // the face; the subject's own id when it wears nobody's
		const Npc* known = nullptr;      // that person when it is somebody the NPC can know of (a stranger has none)
		std::string faction;
		bool acquainted = false;         // it knows that person: odd behaviour is noticed at once (16.2)
		bool unanswered = false;         // that person walked past its greeting
	};

	Stance Judge(const NpcMeter& meter, const Persona& persona, const ObservationTarget& target, const class AreaZone* zone, double now) const;

	// Whether a person in sight is somebody for it to size up (a subject), and who it looks like. A friend is not (a company).
	bool PersonaOf(const ObservationTarget& target, Persona& persona);
	void SenseSubject(const SightResult& result, Persona& persona, bool revealed, float dt, double now, const NpcPerceptionTuning& tuning);
	void SenseScent(double now);
	void SenseTrue(const SightResult& result, float dt, double now, const NpcPerceptionTuning& tuning);
	void Greet(Persona& persona, const ObservationTarget& target, float distance, double now);
	void MarkIdentity(const std::string& id, const char* detail, double now);
	bool IdentityIs(const std::string& id, const char* detail) const;
	void NoteWorn(const std::string& id, double now);
	void CheckCopy(const std::string& id, double now);
	void Accuse(const std::string& subject, const vec3& where, double now);
	void ReactToPower(const NpcWitnessed& seen, double now);
	void ConfirmDown(const std::string& subject, double now);

	// A crime seen (15.4): a record of it, the culprit's standing with this NPC's faction, and the news for an authority.
	void RecordCrime(const std::string& crime, const std::string& culprit, const vec3& where, double now);
	void RequestCrime(const NpcRecord& crime);

	void SenseSight(const Observer& observer, float dt, double now, const NpcPerceptionTuning& tuning);
	void SenseStranger(const SightResult& result, NpcMeter& meter, const class AreaZone* zone, float dt, double now, const NpcPerceptionTuning& tuning);
	void SenseBody(const SightResult& result, float dt, double now, const NpcPerceptionTuning& tuning);
	void SenseObject(const SightResult& result, double now, const NpcPerceptionTuning& tuning);
	void SenseCompany(const SightResult& result, float dt, double now, const NpcPerceptionTuning& tuning);
	void UpdateMissing(const Observer& observer, double now, const NpcPerceptionTuning& tuning);
	void SenseTouch(const Observer& observer, double now);
	void HearSounds(const Observer& observer, double now, const NpcPerceptionTuning& tuning);
	void DecayMeters(float dt, double now, const NpcPerceptionTuning& tuning);
	void TrackKnown(double now, const NpcPerceptionTuning& tuning);
	void PinCombat(const NpcPerceptionTuning& tuning);
	void PinCombatOfPanickers(const NpcPerceptionTuning& tuning);
	void Evaluate(NpcMeter& meter, double now, const NpcPerceptionTuning& tuning);
	void UpdateAlert(const vec3& where, float dt, double now, const NpcPerceptionTuning& tuning);
	void UpdateMorale(float dt, double now);
	void React(ReactionKind kind, const vec3& origin, const std::string& subject, float amount, double now);
	void FearViolence(const std::string& culprit, const vec3& where, double now);
	void ResolveReactions(double now);
	void ApplyReaction(const Reaction& reaction, double now);
	void SenseHazard(const SightResult& result, double now);
	void OnBodyIdentified(const NpcMeter& meter, double now);
	void Report(const std::string& listener, bool authority, const vec3& at, double now);
	void Scream(double now);
	std::vector<NpcRecord> CollectNews(double now) const;
	bool IsNews(const NpcRecord& record, double now) const;

	// The subject's Person record is in the memory before this is called.
	void AddConcern(NpcConcernType type, const std::string& subject, double now);
	void Raise(NpcAlert level, double now);
	void Call(const NpcRecord& record, double now); // a shout, and on the radio when the NPC has one
	void Call(std::vector<NpcRecord> records, double now);
	void Receive(const NpcMessage& message, double now);
	void ReceiveShare(const NpcMessage& message, double now);
	void UpdateCombatClock(double now, const NpcPerceptionTuning& tuning);
	void UpdateShare(double now);
	std::vector<NpcRecord> TargetRecords(const NpcMeter& meter, double now) const;
	void Emit(NpcMindEventType type, const std::string& subject, const vec3& position);

	bool IsPlayer(const std::string& subject);
	bool HasConcern(const std::string& subject) const;

	// The state of the body of an NPC that is being looked at (what its owner says; false for something that is not one).
	static bool BodyInfoOf(const std::string& id, double now, NpcBodyInfo& info);
};
