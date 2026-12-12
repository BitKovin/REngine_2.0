#pragma once

// A shared plan around one subject (NPC_AI_DESIGN.md §10). The first NPC that meets a concern opens it, the others join
// when they learn of the subject. A situation keeps planning data (who does what, the search map, the chase flood) and
// no knowledge: where the subject is comes from its members' memories every time (§4.1 rule 1).
//
// Situations change on the main thread only, between the NPCs' updates, so the NPCs read them freely while they run.

#include "../Brain/Mind/NpcMessage.h"
#include "../Spatial/ApproachMap.h"
#include "../Spatial/ChaseFlood.h"
#include "../Spatial/FleeField.h"
#include "../Spatial/SearchMap.h"

#include <glm.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class NpcDirector;

// What a role holder is told to do: where to go, where to look.
struct NpcOrder
{
	NpcRole role = NpcRole::None;
	bool hasDestination = false;
	glm::vec3 destination = glm::vec3(0.0f);
	bool hasLook = false;
	glm::vec3 look = glm::vec3(0.0f);

	// Melee: the attacker may start its swing now (the situation spaces the swings out); a member that is not an attacker has a
	// place on the ring round the target as its destination.
	bool attackGo = false;

	// Melee: a blade in reach may start its swing even when the player is not looking at it (17.8).
	bool attackUnseen = false;

	// Combat: the post is behind low cover (the NPC ducks there between bursts), and the one who covers this NPC back (17.6).
	bool cover = false;
	std::string partner;

	// Combat, the check (17.7): the checker walks up on a target in view until it is within kicking distance, not only until the gun has a line.
	bool closeIn = false;

	// Panic: what the flee field says to this member (None: it has no field to follow, the skill runs straight away from the danger), with the
	// push of its neighbours already in the direction.
	FleeStep flee;
};

struct SituationMember
{
	std::string npcId;
	NpcOrder order;

	// Alarm: the bell the alarm runner is sent to (an alarm point's position)
	glm::vec3 alarmPosition = glm::vec3(0.0f);

	// Search planning
	int claim = -1;                 // search map cell a searcher walks to
	double claimedAt = 0.0;
	double arrivedAt = -1.0;        // since when the searcher has stood at its claim
	double progressAt = -1.0;       // a hunting searcher's last time of coming nearer its claim (runtime only)
	float progressDistance = 0.0f;  // ...and how far it was then
	double lookChosenAt = -1.0e9;   // when the look point was last picked

	// Combat planning (not saved: the next steps plan it again)
	bool hasPost = false;
	glm::vec3 post = glm::vec3(0.0f);
	glm::vec3 postThreat = glm::vec3(0.0f);  // where the target was when the post was chosen (what the cover was against; panic: the danger; escort: the VIP)
	double postedAt = -1.0e9;
	bool replan = false;                     // the post is no good any more: choose another at the next chance
	double exposedSince = -1.0;              // in the target view at an open post since
	double blindSince = -1.0;                // without a view of the target (and not busy ducking or reloading) since
	double noTokenUntil = -1.0;              // a token that was taken away is not handed straight back
	glm::vec3 flankStack = glm::vec3(0.0f);   // the hidden spot short of the way in, then the way in itself
	glm::vec3 flankEntry = glm::vec3(0.0f);
	int flankStage = 0;                      // 0: to the stack spot, 1: into the target sight through the entry
	double flankStarted = 0.0;

	// The ring round the target (17.8): where the target was when the slot was given, and the bearing of the slot
	bool hasRing = false;
	glm::vec3 ringCentre = glm::vec3(0.0f);
	float ringAngle = 0.0f;
	double throwStarted = 0.0;

	// The check (17.7): one member walks to the last known place, or round the cover its shot is blocked by
	double blockedAt = -1.0e9;               // when a blocked shot was last reported (a second one soon after sends it to walk up)
	bool blockedCheck = false;               // the check is a walk up on a target in view that the gun has no line to
	double checkStarted = 0.0;
};

class NpcSituation
{
public:

	NpcSituation(SituationKind newKind, const std::string& newSubject, int newId) : kind(newKind), subject(newSubject), id(newId) {}
	virtual ~NpcSituation() = default;

	SituationKind Kind() const { return kind; }
	const std::string& Subject() const { return subject; }
	int Id() const { return id; }
	bool Finished() const { return finished; }

	// The status of the hunt this situation belongs to (10.1): a Combat or Search situation for a player is one per status, so groups that never
	// spoke keep their own beliefs and roles. 0: none (a noise, a body, an NPC subject, a plain search).
	int StatusId() const { return statusId; }
	void SetStatusId(int newStatusId) { statusId = newStatusId; }

	const std::vector<SituationMember>& Members() const { return members; }
	std::vector<SituationMember>& Members() { return members; }

	const SituationMember* FindMember(const std::string& npcId) const;
	SituationMember* FindMember(const std::string& npcId);

	// The role and the orders of an NPC in this situation (None / empty when it is not a member).
	NpcOrder OrderOf(const std::string& npcId) const;

	void Join(const std::string& npcId);
	void Leave(const std::string& npcId);

	// The first member has joined: where the situation starts from.
	virtual void Open(NpcDirector& director, double now) = 0;

	// Once a frame, after the members that cannot act have left.
	virtual void Step(NpcDirector& director, double now, float dt) = 0;

	// Two groups were linked: this situation takes over the members of `other` (10.1). A role that this one already has a holder of goes back to
	// None for the newcomer, the next step hands it out again; the plans that were made on `other`'s map are dropped.
	virtual void Absorb(const NpcSituation& other);

	// A role holder reports.
	virtual void OnProgress(NpcDirector& director, const std::string& npcId, NpcProgress progress, double now) {}

	virtual json Serialize(double now) const;
	virtual void Deserialize(const json& data, double now);

	// One line for the debug panel.
	virtual std::string Describe(double now) const = 0;

protected:

	SituationKind kind;
	std::string subject;
	int id = 0;
	int statusId = 0;
	bool finished = false;
	std::vector<SituationMember> members;
};

// A noise or a sighting to look into: one investigator goes, a backup covers when somebody is Wary, the others glance
// and keep their routine (§12).
class InvestigateSituation : public NpcSituation
{
public:

	InvestigateSituation(const std::string& subject, int id) : NpcSituation(SituationKind::Investigate, subject, id) {}

	void Open(NpcDirector& director, double now) override;
	void Step(NpcDirector& director, double now, float dt) override;
	void OnProgress(NpcDirector& director, const std::string& npcId, NpcProgress progress, double now) override;

	std::string Describe(double now) const override;

private:

	void AssignRoles(NpcDirector& director);
};

// A hostile to find (§11.3, §11.4): the chasers run to where the flood points (a few hold the chokes round it), then the map
// decides where the searchers go and what the watchers hold. A hostile somebody sees is fought, not searched for (the Combat
// situation): whoever sees it again leaves this one. The subject can also be a body (§13.1): then there is nobody to chase,
// the map is spread round the body (wider for a fresh kill), and the one who checks the place tends the body.
class SearchSituation : public NpcSituation
{
public:

	enum class Phase : int
	{
		Chase,     // it was lost: the flood says where it went
		Search     // the chasers found nothing (or never chased): the map says where to look
	};

	SearchSituation(const std::string& subject, int id) : NpcSituation(SituationKind::Search, subject, id) {}

	void Open(NpcDirector& director, double now) override;
	void Step(NpcDirector& director, double now, float dt) override;
	void OnProgress(NpcDirector& director, const std::string& npcId, NpcProgress progress, double now) override;

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;

	std::string Describe(double now) const override;

	Phase GetPhase() const { return phase; }

	// The subject is a body, not somebody to be seen again.
	bool BodySubject() const { return bodySubject; }
	const ChaseFlood& GetFlood() const { return flood; }
	const SearchMap& GetMap() const { return map; }

	// The hunt is on (a status covers the search and it is in Hunting), and whether the ground at a floor point (the map cell nearest to it) was
	// looked at by this hunt (25.21).
	bool Hunting() const { return hunting; }
	const glm::vec3& HuntCenter() const { return huntCenter; }
	int LookedCount() const { return static_cast<int>(looked.size()); }

	// How many cells still hold probability, are not looked at, are at least `radius` from `avoid` and at least `spacing` from each of `taken`
	// (what a hunting searcher could still be sent to).
	int UnlookedCells(const glm::vec3& avoid, float radius, const std::vector<glm::vec3>& taken, float spacing) const
	{
		int count = 0;
		for (int i = 0; i < map.Count(); ++i)
		{
			const glm::vec3& floor = map.Floor(i);
			if (map.Probability(i) <= 0.0f || map.Nearby(i) <= 1.0e-6f || looked.count(map.GridIndex(i)) > 0) continue;   // (dust is not ground to go to)
			if (glm::length(glm::vec2(floor.x - avoid.x, floor.z - avoid.z)) < radius) continue;

			bool crowded = false;
			for (const glm::vec3& other : taken)
				crowded |= glm::length(glm::vec2(floor.x - other.x, floor.z - other.z)) < spacing;
			if (crowded == false) ++count;
		}
		return count;
	}
	bool IsLooked(const glm::vec3& floor) const
	{
		const int cell = map.Nearest(floor);
		return cell >= 0 && looked.count(map.GridIndex(cell)) > 0;
	}

private:

	Phase phase = Phase::Search;
	bool bodySubject = false;
	double phaseSince = 0.0;

	// Chase
	ChaseFlood flood;
	double floodTime = 0.0;          // the time of the record the flood was made from
	int floodRuns = 0;
	bool chaseArrived = false;

	// Search
	SearchMap map;
	glm::vec3 checkPoint = glm::vec3(0.0f);   // the original spot, for the one who checks it
	bool checked = false;
	double searchSince = 0.0;
	double nextClaims = 0.0;
	int clearCursor = 0;

	// The hunt (10.1): while a status covers the search it does not end on the map or the clock but on the status; a map that has run
	// out is made again wide. The bounded cheat of 4.1 leans the claims toward where the player really is, and never next to him.
	bool exhausted = false;
	bool hadStatus = false;
	bool hunting = false;
	glm::vec3 huntTruth = glm::vec3(0.0f);

	// What this hunt has looked at, and where its map is centred (25.21): the record survives a wider map, new news about the target starts it
	// over. The centre moves from the last news toward where he really is, a little per wider map.
	LookedAt looked;
	glm::vec3 huntCenter = glm::vec3(0.0f);
	double huntNewsTime = -1.0e18;      // the time of the news the record and the centre belong to (-1e18: the next look adopts the news)

	void EnterChase(const NpcRecord& news, double now);
	void StartFlood(const NpcRecord& news, double now);
	void EnterSearch(NpcDirector& director, const NpcRecord& news, bool fromChase, double now);

	void StepChase(NpcDirector& director, const NpcRecord& news, double now);
	void StepSearch(NpcDirector& director, double now, float dt);

	void ClearSeen(NpcDirector& director, double now);
	void UpdateHunt(NpcDirector& director, double now);
	void WidenSearch(NpcDirector& director, double now);
	void AssignSearchRoles(NpcDirector& director, double now);
	void UpdateClaims(NpcDirector& director, double now);
	void UpdateWatchers(NpcDirector& director, double now, NpcRole from);
	void UpdateLooks(NpcDirector& director, double now);

	int ChooseClaim(const glm::vec3& from, const std::vector<glm::vec3>& taken, double now) const;
	int ChooseHuntClaim(const glm::vec3& from, const std::vector<glm::vec3>& taken, double now) const;
	void Look(int cell, double now);
	std::unordered_map<int, float> ChokeMasses() const;
	bool FindWatchPost(const glm::vec3& from, const std::vector<glm::vec3>& taken, const std::unordered_map<int, float>& masses,
		int& choke, glm::vec3& post, glm::vec3& look) const;
	void PlanCheck(NpcDirector& director, SituationMember& member) const;
};

// The fight against one hostile (§10, §17): who is allowed to aim to hit, who goes round, who pushes forward, who runs for the
// bell, where each stands, and who covers whose back. It plans; it knows nothing the members do not (where the target is
// comes from their memories) and orders nothing the members' skills cannot refuse.
//
// While somebody sees the target the shooters have posts and tokens. When nobody has seen it for a while the fight is on the
// place it was last seen: the ones with no job there are released to the chase (the search situation orders them, and holds
// a few chokes), a flanker may go round by a doorway of the approach map, and after a while the fight is over for the
// situation and whoever is left follows the search.
class CombatSituation : public NpcSituation
{
public:

	CombatSituation(const std::string& subject, int id) : NpcSituation(SituationKind::Combat, subject, id) {}

	void Open(NpcDirector& director, double now) override;
	void Step(NpcDirector& director, double now, float dt) override;
	void OnProgress(NpcDirector& director, const std::string& npcId, NpcProgress progress, double now) override;

	void Absorb(const NpcSituation& other) override;

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;

	std::string Describe(double now) const override;

	// The fight is still on for its members (somebody saw the target lately, or somebody runs for the bell).
	bool Live() const { return live; }

	// Nobody sees the target (and no one is holding the fight from behind cover): it is hiding.
	bool Hidden() const { return hidden; }

	// Nobody has seen the target for `unconfirmedTime`, or the last known place was looked at and was empty: the fight has lost it (17.7).
	bool Lost() const { return lost; }

	// When the last known place was found empty by the member that went to look.
	double EmptyAt() const { return emptyAt; }

	// How long the fight has been on.
	double Age(double now) const { return now - openedAt; }

	// The target is somewhere nobody can walk to (off the navigation grid, or without a path): a roof, a ledge, the air (17.7).
	bool Unreachable() const { return unreachable; }

	// The officer is dead: until this time nobody holds an exclusive role (17.10).
	bool Individuals(double now) const { return now < individualsUntil; }

	int TokenHolders() const;

	// Where the fight believes the target is (what its members' memories say); false before the first step.
	bool Believed(glm::vec3& position) const;

	const ApproachMap& GetApproachMap() const { return approach; }

private:

	bool live = true;
	bool hidden = false;
	double openedAt = 0.0;
	double lastSeen = 0.0;           // when a member last saw the target (or held the fight from cover)
	bool hasBelief = false;
	glm::vec3 belief = glm::vec3(0.0f);

	ApproachMap approach;
	int frontLane = -1;
	double flankReadyAt = 0.0;       // no new flank before this
	int postCursor = 0;

	bool unreachable = false;
	double unreachableSince = -1.0;  // the target has been out of reach since
	double nextReachAt = 0.0;
	double unseenFor = 0.0;          // seconds nobody has seen the target
	double nextAttackAt = 0.0;       // no blade swings before this (17.8)
	double nextThrowAt = 0.0;        // nor does anybody throw
	std::string officerId;           // the officer of the fight, while there is one
	double individualsUntil = -1.0;

	bool lost = false;
	double newsAt = 0.0;             // the time of the newest news of the target among the members
	double emptyAt = -1.0e9;         // the check found the last known place empty at this time
	bool hasSeenAt = false;
	double seenSince = -1.0;         // the target has been in view since (continuously, give or take `hiddenAfter`)
	double standoffAt = 0.0;         // no stand-off walk up before this
	glm::vec3 seenAt = glm::vec3(0.0f);  // where the target was when a member last saw it

	void UpdateAlarmRunner(NpcDirector& director, double now, bool seen);
	void AssignRegain(NpcDirector& director, double now);
	void AssignCheck(NpcDirector& director, double now, bool seen, bool moved);
	void AssignStandoff(NpcDirector& director, double now, bool seen);
	void StepChecker(NpcDirector& director, double now, bool seen);
	void UpdateApproachMap(NpcDirector& director, double now);
	void AssignTokens(NpcDirector& director, double now);
	void AssignFlank(NpcDirector& director, double now);
	void AssignApproach(NpcDirector& director, double now);
	void StepFlankers(NpcDirector& director, double now);
	void ReleaseOrHold(double now);
	void TrackExposure(NpcDirector& director, double now);
	void PlanPosts(NpcDirector& director, double now);
	bool PlanPost(NpcDirector& director, SituationMember& member, double now);
	void AssignPartners(NpcDirector& director);
	void UpdateReach(NpcDirector& director, double now);
	void TrackOfficer(NpcDirector& director, double now);
	void DropExclusiveRoles();
	void AssignMelee(NpcDirector& director, double now, bool individuals);
	void AssignRing(NpcDirector& director);
	void AssignThrower(NpcDirector& director, double now, bool seen);
	bool PostStillGood(const NpcDirector& director, const SituationMember& member, double now) const;
};

// The civilians that run from one danger (§14.1, §25.22): the Panic situation keeps ONE flee field for all of them (a safety map over the NavGrid:
// far from the danger and out of its sight is good) and tells each member which way is downhill, with the push of its neighbours. It holds no roles.
// The danger is what the members know of it: the shooter before a body, by kind and then by freshness; the field is built again only when it has
// moved far, and the building is time-sliced. "Far enough" grows with every shot of the danger that a member hears. The members' skills run that
// way (FleeSkill) and stand where it ends; nobody crouches.
class PanicSituation : public NpcSituation
{
public:

	PanicSituation(const std::string& subject, int id) : NpcSituation(SituationKind::Panic, subject, id) {}

	void Open(NpcDirector& director, double now) override {}
	void Step(NpcDirector& director, double now, float dt) override;

	std::string Describe(double now) const override;

	const FleeField& Field() const { return field; }

	// What the last Step cost in milliseconds (the field work and the members): the debug line and the budget test.
	double LastStepMs() const { return stepMs; }

private:

	FleeField field;
	bool begun = false;
	double resolvedAt = -1.0e9;
	double stepMs = 0.0;

	// How far is far enough: it starts at the tuning's `farStart` and grows with every shot of the danger heard after the field was begun (it never
	// shrinks in a panic); `shotHandled` is the time of the last shot counted.
	float farEnough = 0.0f;
	double shotHandled = -1.0e9;
	std::string dangerSubject;

	// One of the crowd that is running: the situation's record of it, and where it is now.
	struct Runner
	{
		SituationMember* member;
		glm::vec3 position;
	};

	// The steps of Step, in order.
	void GatherTheRunners(NpcDirector& director, double now, std::vector<Runner>& runners, const NpcRecord*& freshest);
	glm::vec3 WhereTheDangerIs(NpcDirector& director, const NpcRecord* freshest, const std::string& subject, const std::vector<Runner>& runners);
	void PushTheDangerFartherOut(NpcDirector& director, const std::string& subject, bool first, const std::vector<Runner>& runners);
	void ResolveTheCrowdLoad(double now, const std::vector<Runner>& runners);
	void PushTheRunnersApart(const NpcPanicTuning& tuning, const NpcRecord* freshest, const std::vector<Runner>& runners);
};

class SafeRoom;

// A VIP and its bodyguards (§14.3). While nothing threatens, each bodyguard has a slot in the formation round the VIP (behind it, to
// the sides, 1.5 to 3 m out) and covers the sector outward from it. When a member knows of a danger near the VIP the situation
// evacuates: the VIP runs to a safe room whose way avoids the threat, the nearest bodyguard to the room leads, the nearest to the
// threat stays between it and the VIP (the rear), the others keep their slots. The VIP's whereabouts are what its bodyguards have
// seen (their records), never read off the VIP. Searching for a missing VIP is the search situation's (the bodyguards' minds raise
// it when the VIP is lost, §13.3).
class EscortSituation : public NpcSituation
{
public:

	EscortSituation(const std::string& subject, int id) : NpcSituation(SituationKind::Escort, subject, id) {}

	void Open(NpcDirector& director, double now) override {}
	void Step(NpcDirector& director, double now, float dt) override;

	std::string Describe(double now) const override;

	bool Evacuating() const { return evacuating; }

	// The safe room it is evacuating to (null before there is one).
	const SafeRoom* Room() const { return room; }

private:

	bool evacuating = false;
	double lastThreatAt = -1.0e9;
	glm::vec3 threat = glm::vec3(0.0f);       // where the danger was last known to be
	const SafeRoom* room = nullptr;
	glm::vec3 heading = glm::vec3(0.0f, 0.0f, 1.0f);
	glm::vec3 headingFrom = glm::vec3(0.0f);
	bool headingKnown = false;
	int slotsFor = 0;                         // how many bodyguards the slots were planned for

	bool FindVip(NpcDirector& director, glm::vec3& position) const;
	bool FindThreat(NpcDirector& director, const glm::vec3& vip, double now);
	void ChooseRoom(const glm::vec3& vip);
	void PlanSlot(SituationMember& member, int index, int count, const glm::vec3& vip);

	// The steps of Step, in order.
	void UpdateTheHeading(const glm::vec3& vip);
	void PlanTheWayToTheRoom(const glm::vec3& vip, glm::vec3& roomPlace, bool& arrived);
	std::vector<SituationMember*> GatherTheGuards(NpcDirector& director, SituationMember*& vipMember);
	void OrderTheVip(SituationMember* vipMember, const glm::vec3& roomPlace);
	void PickTheLeadAndTheRear(NpcDirector& director, const std::vector<SituationMember*>& guards, const glm::vec3& roomPlace, bool arrived, SituationMember*& lead, SituationMember*& rear);
	int CountTheSlots(const std::vector<SituationMember*>& guards, const SituationMember* lead, const SituationMember* rear) const;
	void OrderTheLead(SituationMember* member, const glm::vec3& roomPlace);
	void OrderTheRear(SituationMember* member, const glm::vec3& vip, const NpcEscortTuning& tuning);
	void OrderTheEscort(SituationMember& member, int index, int holders, const glm::vec3& vip);
};
