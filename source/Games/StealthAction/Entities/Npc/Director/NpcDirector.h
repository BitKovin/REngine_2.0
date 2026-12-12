#pragma once

// What the NPCs of a level share (NPC_AI_DESIGN.md §4, §7, §10): the message queue, the situations and the roles in them.
// An Entity that the first NPC of a level makes (like the player start makes the player), saved with the level.
// `LateUpdate` is the once-a-frame step on the main thread, after every NPC's update: it collects what the NPCs queued,
// delivers the messages that are due, changes the situations and tells the NPCs what became of them. NPCs never write
// each other; everything between them goes through here (§4.1 rule 3). It also keeps what belongs to no single NPC: the
// floors under the alert of an area (§6.4), the alarms that were rung (§17.11) and who may speak when (§18.2).

#include <Entity.h>

#include "NpcSituation.h"
#include "../Brain/Mind/NpcMessage.h"
#include "../Brain/Mind/NpcMind.h"

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

class Npc;
class AlarmPoint;

// Where the hunt for a player is (NPC_AI_DESIGN.md 10.1): Combat while it is fought and for `combatHold` after he is lost, then Hunting,
// then Rest (the status is gone). One per group of NPCs that is in contact: a shout, a
// report, a radio call or an alarm about the player links the sender's status with the receiver's. Two groups that never spoke to each
// other keep theirs apart.
enum class TargetPhase : int
{
	Combat,
	Hunting
};

struct TargetStatus
{
	int id = 0;
	std::string subject;                 // the player
	TargetPhase phase = TargetPhase::Combat;
	double since = 0.0;                  // the phase began
	double lostSince = -1.0;             // Combat: when the target was lost (what `combatHold` counts from), -1 while he is not
	double newsAt = 0.0;                 // the newest news of the player among those who are after it
	bool seen = false;                   // somebody sees the player
	bool lost = false;                   // nobody has, and the place is not confirmed or was found empty (17.7)
	std::vector<std::string> members;    // the NPCs it covers: those that are after the player, and those that were told

	bool Has(const std::string& npcId) const { return std::find(members.begin(), members.end(), npcId) != members.end(); }
};

class NpcDirector : public Entity
{
public:

	NpcDirector();
	~NpcDirector();

	// The director of the level that is loaded, or null before the first NPC started.
	static NpcDirector* Get() { return instance; }

	// The director of this level: made (and started) when there is none yet.
	static NpcDirector& Ensure();

	void Start() override;
	void LateUpdate() override;
	void UpdateDebugUI() override;

	void Serialize(json& target) override;
	void Deserialize(json& source) override;

	// ── NPCs ────────────────────────────────────────────────────────────────────────────────────────────────────────

	// An NPC joins in when it starts and leaves when it is destroyed.
	void Register(Npc* npc);
	static void Unregister(Npc* npc);

	// The NPC with this id when it is there and can act (alive, not destroyed), null otherwise.
	Npc* FindActing(const std::string& npcId) const;
	const std::vector<Npc*>& Npcs() const { return npcs; }

	// ── Reading (NPC threads, while the situations do not change) ───────────────────────────────────────────────────

	struct Membership
	{
		const NpcSituation* situation = nullptr;
		NpcOrder order;
	};

	// The situation of this kind an NPC is part of (the first one), false when it is part of none.
	bool FindMembership(const std::string& npcId, SituationKind kind, Membership& membership) const;

	// The order of an NPC in the situation of this kind it is part of: false when there is no director or it is part of none.
	static bool FindOrder(const std::string& npcId, SituationKind kind, NpcOrder& order, std::string& subject);

	// Every situation an NPC is part of.
	void MembershipsOf(const std::string& npcId, std::vector<std::pair<SituationKind, std::string>>& out) const;

	bool IsMember(const std::string& npcId, SituationKind kind, const std::string& subject) const;

	const std::vector<std::unique_ptr<NpcSituation>>& Situations() const { return situations; }

	// A situation of this kind about `subject`, any one of them (a player's Combat and Search situations are one per status, 10.1).
	const NpcSituation* FindSituation(SituationKind kind, const std::string& subject) const;

	// The one of the status `statusId` (0: the one of no status).
	const NpcSituation* FindSituation(SituationKind kind, const std::string& subject, int statusId) const;

	// The one this NPC is part of, null when it is part of none.
	const NpcSituation* FindSituationOf(const std::string& npcId, SituationKind kind, const std::string& subject) const;

	// The newest Person record about a situation's subject among its members (rule 1: nothing else says where it is).
	const NpcRecord* Freshest(const NpcSituation& situation) const;

	// The status of the hunt for `subject` that this NPC is part of, null when it is part of none.
	const TargetStatus* StatusFor(const std::string& npcId, const std::string& subject) const;

	// The most urgent status of the hunt for `subject` (the HUD of that player), null when it is not hunted.
	const TargetStatus* StatusOfSubject(const std::string& subject) const;

	// The attacker is still about (14.2): the guards fight or hunt it (it has a status), it is the target of a Combat situation that is still on, or it
	// is fighting in one or hunting in a status of its own (a guard that is still about).
	bool SubjectActive(const std::string& subject) const;

	const std::vector<TargetStatus>& Statuses() const { return statuses; }

	// The players that this NPC is after in a status that is still Combat: its detection of them is full (decision 8).
	void CombatSubjectsOf(const std::string& npcId, std::vector<std::string>& out) const;

	// Every player that is being fought somewhere in the level: the subjects of all the statuses that are in the Combat phase.
	void SubjectsInCombat(std::vector<std::string>& out) const;

	// Whether a shared fight (NpcMessageKind::Share, 25.20) from `sender` would reach `receiver` now: within the share radius, a fighter, friends of each
	// other, not in Combat with the target already, a clear line between the eyes. Deliver asks it for every receiver; the tests ask it too.
	bool ShareReaches(const NpcMessage& message, const Npc& sender, const Npc& receiver) const;

	// Messages sent but not delivered yet (the tests look at them).
	int PendingMessages() const { return static_cast<int>(pending.size()); }

	// ── Factions and reputation (§15) ───────────────────────────────────────────────────────────────────────────────

	// How `from` regards `to`: the faction table, with the changes that scripts made at run time on top (a level with no director: the table).
	static NpcRelation RelationOf(const std::string& from, const std::string& to);
	void SetRelation(const std::string& from, const std::string& to, NpcRelation relation);

	// A player's standing with a faction, -limit..limit (0 for a stranger). It changes with the crimes the faction learns of.
	float Reputation(const std::string& player, const std::string& faction) const;
	void ChangeReputation(const std::string& player, const std::string& faction, float delta);

	// ── Crimes (§15.4) ──────────────────────────────────────────────────────────────────────────────────────────────

	// `culprit` did `crime` at `where` and `victim` (an NPC) is the one it was done to. The NPCs that are looking at the culprit at that
	// moment and can see the place are witnesses: they are told, and the culprit is a hostile for them. A zone that allows the crime
	// makes it none. Called by the victim (the main thread).
	void CommitCrime(const std::string& crime, const std::string& culprit, const std::string& victim, const glm::vec3& where);

	// ── Identity and the player's powers (§16) ──────────────────────────────────────────────────────────────────────

	// The face a person wears: the NPC whose likeness it took, else its own id.
	const std::string& ApparentOf(const std::string& id) const;

	// The player's verb: `user` (the player, or the body it is in) uses `power` at `where`; `victim` is the host, the person whose face
	// is taken, the one fed upon or mesmerized. Whoever is looking at the user and can see the place has seen it, whether it worked or not:
	// it is a crime on the name of the face the user wears, and says who is who to the witness (NpcMind::ReactToPower). The power fails when
	// the ward of a hunter covers the place, when holy water is on the victim, or when the map does not let the victim be possessed or its
	// face be taken: false then (the player's side staggers him), and nothing of it happens. Main thread, between updates.
	bool UsePower(NpcPower power, const std::string& user, const glm::vec3& where, const std::string& victim = std::string());

	// The scent a body leaves on the ground (5.3): the newest place of `subject`'s real path within `radius` of `from`, at most `powers.scentLife`
	// seconds old, for a dog's nose. False when the trail has nothing within reach.
	bool ScentNear(const std::string& subject, const glm::vec3& from, float radius, double now, glm::vec3& where, double& laid) const;

	// What a faction makes of a power it saw: ignorant, rumoured (after `powers.rumourAfter` powers have reached it) or knows (16.6).
	static NpcLore LoreOf(const std::string& faction);

	// ── Areas (§6.4) ────────────────────────────────────────────────────────────────────────────────────────────────

	// Something happened here: the area round it keeps an alert floor by the data of the event (none for a minor one).
	// NPCs ask for it through their outbox; the player's verbs (powers, M6) call it directly.
	void RaiseAreaEvent(NpcAreaEvent type, const glm::vec3& position, double now);

	// The lowest alert level an NPC standing here goes back to (read by NPC threads while nothing changes the floors).
	NpcAlert FloorAt(const glm::vec3& position, double now) const;

	// ── Alarms (§17.11) ─────────────────────────────────────────────────────────────────────────────────────────────

	// The bell at `point` has been rung and its area is still on alert.
	bool AlarmActive(const class AlarmPoint& point, double now) const;

	// The reserves of the bell at `point` were called when it was rung first (17.11).
	bool ReservesCalled(const class AlarmPoint& point) const;

	// ── Voices (§18.2) ──────────────────────────────────────────────────────────────────────────────────────────────

	struct BarkEntry
	{
		double time = 0.0;
		std::string npcId;
		std::string bark;
		int tier = 1;
		std::string event;      // the FMOD event that was asked for (it plays nothing when the bank has no such event)
	};

	// The last barks that were said, newest last (the debug panel and the tests read it).
	const std::vector<BarkEntry>& BarkLog() const { return barkLog; }

	// Delivery of due messages, requests and the situations' steps; LateUpdate calls it once a frame.
	void Step(double now, float dt);

private:

	static inline NpcDirector* instance = nullptr;

	// The floor an event left under the alert of the NPCs round a place: the named zone it happened in, else the circle round it.
	struct AreaFloor
	{
		NpcAreaEvent type = NpcAreaEvent::BodyFound;
		std::string zone;
		glm::vec3 center = glm::vec3(0.0f);
		float radius = 30.0f;
		NpcAlert level = NpcAlert::Wary;
		NpcAlert then = NpcAlert::Wary;     // what is left when `until` has passed
		double until = -1.0;                // game time; negative: for the rest of the level
	};

	struct PendingBark
	{
		Npc* npc = nullptr;
		std::string bark;
		float priority = 0.0f;
	};

	struct Voice
	{
		std::string npcId;
		glm::vec3 position = glm::vec3(0.0f);
		double time = -1.0e9;
		int situation = 0;      // the situation it spoke for (0: none)
		float priority = 0.0f;  // what it said was worth (a more important bark is not kept down by a less important voice)
	};

	std::vector<AreaFloor> floors;
	std::map<std::string, std::string> relations;             // "from>to" -> "friend", "neutral", "hostile": what scripts changed
	std::map<std::string, std::map<std::string, float>> standing; // per player, per faction
	std::map<std::string, std::string> likeness;              // player id -> the NPC whose face it wears (16.1)

	struct ScentPoint
	{
		glm::vec3 position = glm::vec3(0.0f);
		double time = 0.0;
	};
	std::map<std::string, std::deque<ScentPoint>> scent;      // player id -> where it has been lately (never saved: it is gone in 20 s)

	void LayScent(double now);
	std::map<std::string, int> unnatural;                     // per faction, the powers that reached it (the rumours, 16.6)
	std::map<std::string, double> crimesApplied;              // "faction|culprit|crime" -> when it last counted
	std::vector<std::string> bellsCalled;                     // alarm points whose reserves have been called
	std::vector<PendingBark> barkQueue;
	std::vector<Voice> voices;                // who spoke lately (spacing, overlap, the global cap)
	std::map<std::string, int> barkUses;      // per bark, how often it was said in this level (the tier)
	std::vector<BarkEntry> barkLog;

	std::vector<TargetStatus> statuses;
	int nextStatusId = 1;

	std::vector<Npc*> npcs;                                  // in the order they started
	std::vector<std::unique_ptr<NpcSituation>> situations;
	std::vector<NpcMessage> pending;                         // sent, due later
	int nextSituationId = 1;
	int alarmsRung = 0;

	NpcSituation& OpenSituation(SituationKind kind, const std::string& subject, int statusId);
	NpcSituation* FindSituationMutable(SituationKind kind, const std::string& subject, int statusId);
	NpcSituation* FindSituationOfMutable(const std::string& npcId, SituationKind kind, const std::string& subject);
	int StatusIdForJoin(const Npc& npc, SituationKind kind, const std::string& subject, double now);
	void MergeSituations(int gone, int kept);

	void CollectFromNpcs(double now);
	void HandleRequest(Npc& npc, const NpcRequest& request, double now);
	void DeliverMessages(double now);
	void Deliver(const NpcMessage& message);
	void StepSituations(double now, float dt);
	void StepStatuses(double now);
	void LinkStatuses(const NpcMessage& message, const Npc& receiver);
	TargetStatus* MutableStatusFor(const std::string& npcId, const std::string& subject);
	bool Engaged(const std::string& npcId, const std::string& subject) const;

	void RaiseFloor(NpcAreaEvent type, const glm::vec3& position, float radius, const std::string& zone, double now);
	void ApplyCrime(const std::string& faction, const std::string& culprit, const std::string& crime, double now);
	void Witness(const NpcWitnessed& seen, const std::string& except);
	void RingAlarm(Npc& runner, const NpcRequest& request, double now);
	void ArbitrateBarks(double now);
	int SituationIdOf(const std::string& npcId) const;
};
