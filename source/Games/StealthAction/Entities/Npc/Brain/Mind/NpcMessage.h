#pragma once

// How NPCs tell each other (NPC_AI_DESIGN.md §7) and how they ask the NpcDirector for a part in a situation (§10).
// An NPC never writes another NPC: it queues messages and requests in its outbox on its own thread, the NpcDirector
// collects them on the main thread and puts what is for the others into their inboxes.

#include "NpcMemory.h"

#include <string>
#include <vector>

enum class NpcMessageKind : int
{
	Shout,   // a call: carries as far as a sound, walls muffle it
	Report,  // face to face: only the ones standing close
	Radio,   // the squad: everyone of the sender's faction in reach, walls do not matter
	Alarm,   // a bell: everybody in the area of its alarm point (§17.11)
	Share    // a fight: the friendly fighters in sight of the sender within its share radius take the target over, in Combat and at full detection (§7, §25.20)
};

inline const char* NpcMessageKindName(NpcMessageKind kind)
{
	switch (kind)
	{
	case NpcMessageKind::Shout: return "shout";
	case NpcMessageKind::Report: return "report";
	case NpcMessageKind::Radio: return "radio";
	case NpcMessageKind::Share: return "share";
	default: return "alarm";
	}
}

// What a message carries is what the sender knew: records keep their own time, and the receiver never gets more.
struct NpcMessage
{
	NpcMessageKind kind = NpcMessageKind::Shout;
	std::string senderId;
	vec3 origin = vec3();          // where the sender stood when it spoke (for an alarm: where the bell is)
	double sentAt = 0.0;
	double deliverAt = 0.0;        // the director delivers it then, if the sender can still act
	float radius = 0.0f;           // alarm only: the area it reaches
	std::string toId;              // report only: who it is told to (it stands and listens: both stand, §7)
	std::string bell;              // alarm only: the name of the alarm point, when it calls its reserves (17.11)
	bool scream = false;          // a shout that frightens: it is a panicked civilian's (§14.1)
	std::vector<NpcRecord> records;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMessage, kind, senderId, origin, sentAt, deliverAt, radius, toId, bell, scream, records)
};

// The shared plans an NPC can be part of.
enum class SituationKind : int
{
	Investigate,   // a noise or a sighting to check: one investigator, the rest glance
	Search,        // a hostile to find, or a body to look round: chase, then search (target lost, an alarm, a told hostile, a body)
	Combat,        // a hostile that is in sight or has just been: the fight against it, one per target (§10, §17)
	Escort,        // a VIP and its bodyguards: slots round the VIP, and the way to a safe room when there is a threat (§14.3)
	Panic          // the civilians that are running from one danger: where each of them runs to (§14.1)
};

inline const char* SituationKindName(SituationKind kind)
{
	switch (kind)
	{
	case SituationKind::Investigate: return "investigate";
	case SituationKind::Search: return "search";
	case SituationKind::Escort: return "escort";
	case SituationKind::Panic: return "panic";
	default: return "combat";
	}
}

// What the NPC does inside a situation. None: a member without a job (it glances and keeps its routine).
enum class NpcRole : int
{
	None,
	Investigator,
	Backup,
	Chaser,
	Checker,
	Searcher,
	Watcher,
	AlarmRunner,   // runs to an alarm point (exclusive: one per fight, §10)
	Shooter,       // an AccurateShot token: the only kind of shooter that aims to hit (§17.4)
	Flanker,       // goes round by a route outside the combat vector (§17.7)
	Approacher,    // pushes forward to a post nearer the target
	Regainer,      // moves to a post with a view of the last known place of a target that was lost (17.7)
	MeleeAttacker, // a MeleeAttack token: the one that may swing (17.8)
	Thrower,       // lobs a stick of dynamite at the place the target hides on or cannot be reached on (17.7)
	Released,      // has no job in a fight that has lost its target: it goes with the chase (the search situation orders it)
	Escort,        // a bodyguard's slot round the VIP, with the sector it covers
	Lead,          // evacuation: goes ahead to the safe room
	Rear,          // evacuation: stays between the VIP and the threat
	Evacuee        // evacuation: the VIP, on its way to the safe room
};

inline const char* NpcRoleName(NpcRole role)
{
	switch (role)
	{
	case NpcRole::Investigator: return "investigator";
	case NpcRole::Backup: return "backup";
	case NpcRole::Chaser: return "chaser";
	case NpcRole::Checker: return "checker";
	case NpcRole::Regainer: return "regainer";
	case NpcRole::Searcher: return "searcher";
	case NpcRole::Watcher: return "watcher";
	case NpcRole::AlarmRunner: return "alarm runner";
	case NpcRole::Shooter: return "shooter";
	case NpcRole::Flanker: return "flanker";
	case NpcRole::Approacher: return "approacher";
	case NpcRole::MeleeAttacker: return "melee attacker";
	case NpcRole::Thrower: return "thrower";
	case NpcRole::Released: return "released";
	case NpcRole::Escort: return "escort";
	case NpcRole::Lead: return "lead";
	case NpcRole::Rear: return "rear";
	case NpcRole::Evacuee: return "evacuee";
	default: return "none";
	}
}

// What a role holder reports back to its situation.
enum class NpcProgress : int
{
	Resolved,       // the investigation is settled
	ChaseArrived,   // got where the chase led and looked round without finding anything
	Checked,        // looked at the original spot (or tended the body)
	Reposition,     // a fighter was hit: its post is no good (combat)
	Blocked,        // a shot was blocked long enough: another post, then the walk up (the check role, 17.7)
	Threw           // the thrower let go of its dynamite (combat)
};

// What an event leaves in its area (§6.4). Noise, curiosity and a trespass warning leave nothing.
enum class NpcAreaEvent : int
{
	Noise,
	BodyFound,
	Fight,
	Power,
	Alarm
};

enum class NpcRequestType : int
{
	Join,
	Leave,
	Progress,
	AreaEvent,    // something happened here: the area keeps a floor under its alert (`areaEvent`, `position`)
	RaiseAlarm,   // the runner rings the bell it stands at (`position`: the alarm point, `record`: what it knows of the intruder)
	Crime,        // it saw a crime (`record`, `subject`: the culprit) or was told of one: the culprit's standing with its faction changes (15.2)
	WakeBody      // an unconscious NPC (`subject`) is shaken awake
};

struct NpcRequest
{
	NpcRequestType type = NpcRequestType::Join;
	SituationKind kind = SituationKind::Investigate;
	std::string subject;
	NpcProgress progress = NpcProgress::Resolved;
	NpcAreaEvent areaEvent = NpcAreaEvent::Noise;
	vec3 position = vec3();
	NpcRecord record;
};

// Somebody told this NPC something face to face: it stands and listens until then (§7).
struct NpcListen
{
	vec3 at = vec3();      // where the speaker stands
	double until = 0.0;
};

// A situation the NPC was part of has ended: the concern about its subject is settled.
struct NpcEnded
{
	SituationKind kind = SituationKind::Investigate;
	std::string subject;
};

// A line the NPC would like to say. The director decides whether it is said (§18.2).
struct NpcBarkRequest
{
	std::string bark;
};

struct NpcOutbox
{
	std::vector<NpcMessage> messages;
	std::vector<NpcRequest> requests;
	std::vector<NpcBarkRequest> barks;
};

// The powers of the player that the others can see (16.5). Teleport is not one: it is unseen in motion, and only where it lands matters.
enum class NpcPower : int
{
	Possession,   // the player enters a host
	Release,      // the player leaves it
	Likeness,     // the player takes the face of an unconscious person
	Feeding,
	Mesmerize,
	Mist
};

inline const char* NpcPowerName(NpcPower power)
{
	switch (power)
	{
	case NpcPower::Possession: return "possession";
	case NpcPower::Release: return "release";
	case NpcPower::Likeness: return "likeness";
	case NpcPower::Feeding: return "feeding";
	case NpcPower::Mesmerize: return "mesmerize";
	default: return "mist";
	}
}

// What a faction makes of a power it saw (16.6): ignorant (unnatural: fear, report, an assault), rumoured (it has heard of vampires), or knows.
enum class NpcLore : int
{
	Ignorant,
	Rumoured,
	Knows
};

// The director saw a crime done in front of this NPC (a kill, feeding, a power): the NPC that watches the culprit at the time is a witness (15.4).
struct NpcWitnessed
{
	std::string crime;
	std::string culprit;               // who did it: the subject of the NPC's meter
	std::string identity;              // whose name it is on: the face the culprit wore, or the body it was in (16.1)
	vec3 where = vec3();
	NpcPower power = NpcPower::Feeding;  // for the crime "powerUse": which
	std::string victim;                // the host or the person whose face was taken
};

struct NpcInbox
{
	std::vector<NpcMessage> messages;
	std::vector<NpcWitnessed> witnessed;
	std::vector<NpcListen> listens;
	std::vector<NpcEnded> ended;
};
