#pragma once

// What the NPCs of a level share (NPC_AI_DESIGN.md §4, §7, §10): the message queue, the situations and the roles in them.
// An Entity that the first NPC of a level makes (like the player start makes the player), saved with the level.
// `LateUpdate` is the once-a-frame step on the main thread, after every NPC's update: it collects what the NPCs queued,
// delivers the messages that are due, changes the situations and tells the NPCs what became of them. NPCs never write
// each other; everything between them goes through here (§4.1 rule 3). It also keeps what belongs to no single NPC: the
// alarms that were rung (§17.11) and who may speak when (§18.2).

#include <Entity.h>

#include "NpcSituation.h"
#include "../Detection/NpcMessage.h"
#include "../Detection/NpcMind.h"

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

class NpcBase;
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

class CombatCoordinator : public Entity
{
public:

	CombatCoordinator();
	~CombatCoordinator();

	// The director of the level that is loaded, or null before the first NPC started.
	static CombatCoordinator* Get() { return instance; }

	// The director of this level: made (and started) when there is none yet.
	static CombatCoordinator& Ensure();

	void Start() override;
	void LateUpdate() override;
	void UpdateDebugUI() override;

	void Serialize(json& target) override;
	void Deserialize(json& source) override;

	// ── NPCs ────────────────────────────────────────────────────────────────────────────────────────────────────────

	// An NPC joins in when it starts and leaves when it is destroyed.
	void Register(NpcBase* npc);
	static void Unregister(NpcBase* npc);

	// The NPC with this id when it is there and can act (alive, not destroyed), null otherwise.
	NpcBase* FindActing(const std::string& npcId) const;
	const std::vector<NpcBase*>& Npcs() const { return npcs; }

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

	// Whether the NPC is a member of a hunt for the subject (its status is Hunting).
	bool HuntsFor(const std::string& npcId, const std::string& subject) const;

	// Every player that is being fought somewhere in the level: the subjects of all the statuses that are in the Combat phase.
	void SubjectsInCombat(std::vector<std::string>& out) const;

	// Whether a shared fight (NpcMessageKind::Share, 25.20) from `sender` would reach `receiver` now: within the share radius, a fighter, friends of each
	// other, not in Combat with the target already, a clear line between the eyes. Deliver asks it for every receiver; the tests ask it too.
	bool ShareReaches(const NpcMessage& message, const NpcBase& sender, const NpcBase& receiver) const;
	static bool Friends(const NpcBase& a, const NpcBase& b);

	// Messages sent but not delivered yet (the tests look at them).
	int PendingMessages() const { return static_cast<int>(pending.size()); }

	// ── Factions (§15) ──────────────────────────────────────────────────────────────────────────────────────────────

	// How `from` regards `to`: the faction table, with the changes that scripts made at run time on top (a level with no director: the table).
	static NpcRelation RelationOf(const std::string& from, const std::string& to);
	void SetRelation(const std::string& from, const std::string& to, NpcRelation relation);

	// ── Crimes (§15.4) ──────────────────────────────────────────────────────────────────────────────────────────────

	// `culprit` did `crime` at `where` and `victim` (an NPC) is the one it was done to. The NPCs that are looking at the culprit at that
	// moment and can see the place are witnesses: they are told, and the culprit is a hostile for them. A zone that allows the crime
	// makes it none. Called by the victim (the main thread).
	void CommitCrime(const std::string& crime, const std::string& culprit, const std::string& victim, const glm::vec3& where);

	// ── Areas (§6.4) ────────────────────────────────────────────────────────────────────────────────────────────────

	// How long a rung bell keeps its area on alarm.
	static constexpr double AlarmTime = 180.0;

	// Whether the place is in the area of a bell rung lately.
	bool InAlarmArea(const glm::vec3& position, double now) const;

	// ── Alarms (§17.11) ─────────────────────────────────────────────────────────────────────────────────────────────

	// The bell at `point` has been rung and its area is still on alert.
	bool AlarmActive(const class AlarmPoint& point, double now) const;

	// The reserves of the bell at `point` were called when it was rung first (17.11).
	bool ReservesCalled(const class AlarmPoint& point) const;

	// ── Walkers (§12) ───────────────────────────────────────────────────────────────────────────────────────────────

	// Of the NPCs that look into one place, the first to claim it walks there; the others watch. The NPC that holds a claim on a place within
	// ClaimReach of `place` ("" when nobody does).
	std::string WalkerAt(const glm::vec3& place, double now) const;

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

	static inline CombatCoordinator* instance = nullptr;

	// A rung alarm bell: its area is on alarm until `until`.
	struct AreaAlarm
	{
		glm::vec3 centre = glm::vec3(0.0f);
		float radius = 30.0f;
		double until = 0.0;
	};

	struct PendingBark
	{
		NpcBase* npc = nullptr;
		std::string bark;
	};

	struct Voice
	{
		std::string npcId;
		std::string bark;
		glm::vec3 position = glm::vec3(0.0f);
		double time = -1.0e9;
	};

	// A place an NPC walks to, to look into it (not saved: the walkers claim again on their next update).
	struct WalkerClaim
	{
		glm::vec3 spot = glm::vec3(0.0f);
		std::string npcId;
		double until = 0.0;
	};

	static constexpr float ClaimReach = 5.0f;
	static constexpr double ClaimTime = 10.0;

	void Claim(const NpcBase& npc, const glm::vec3& spot, double now);

	std::vector<AreaAlarm> alarms;
	std::vector<WalkerClaim> claims;
	std::map<std::string, std::string> relations;             // "from>to" -> "friend", "neutral", "hostile": what scripts changed
	std::vector<std::string> bellsCalled;                     // alarm points whose reserves have been called
	std::vector<PendingBark> barkQueue;
	std::vector<Voice> voices;                // who spoke lately (spacing, overlap)
	std::map<std::string, int> barkUses;      // per bark, how often it was said in this level (the tier)
	std::vector<BarkEntry> barkLog;

	std::vector<TargetStatus> statuses;
	int nextStatusId = 1;

	std::vector<NpcBase*> npcs;                                  // in the order they started
	std::vector<std::unique_ptr<NpcSituation>> situations;
	std::vector<NpcMessage> pending;                         // sent, due later
	int nextSituationId = 1;
	int alarmsRung = 0;

	NpcSituation& OpenSituation(SituationKind kind, const std::string& subject, int statusId);
	NpcSituation* FindSituationMutable(SituationKind kind, const std::string& subject, int statusId);
	NpcSituation* FindSituationOfMutable(const std::string& npcId, SituationKind kind, const std::string& subject);
	int StatusIdForJoin(const NpcBase& npc, SituationKind kind, const std::string& subject, double now);
	void MergeSituations(int gone, int kept);

	void CollectFromNpcs(double now);
	void HandleRequest(NpcBase& npc, const NpcRequest& request, double now);
	void DeliverMessages(double now);
	void Deliver(const NpcMessage& message);
	void StepSituations(double now, float dt);
	void StepStatuses(double now);
	void LinkStatuses(const NpcMessage& message, const NpcBase& receiver);
	TargetStatus* MutableStatusFor(const std::string& npcId, const std::string& subject);
	bool Engaged(const std::string& npcId, const std::string& subject) const;

	void Witness(const NpcWitnessed& seen, const std::string& except);
	void RingAlarm(NpcBase& runner, const NpcRequest& request, double now);
	void ArbitrateBarks(double now);
	int SituationIdOf(const std::string& npcId) const;
};
