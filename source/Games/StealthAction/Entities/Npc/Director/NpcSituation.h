#pragma once

// A shared plan around one subject (NPC_AI_DESIGN.md §10). The first NPC that meets a concern opens it, the others join
// when they learn of the subject. A situation keeps planning data (who does what, the search map, the chase flood) and
// no knowledge: where the subject is comes from its members' memories every time (§4.1 rule 1).
//
// Situations change on the main thread only, between the NPCs' updates, so the NPCs read them freely while they run.

#include "../Brain/NpcMessage.h"
#include "../Spatial/ApproachMap.h"
#include "../Spatial/ChaseFlood.h"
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

	// Combat: the post is behind low cover (the NPC ducks there between bursts), and the one who covers this NPC back (17.6).
	bool cover = false;
	std::string partner;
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

	void EnterChase(const NpcRecord& news, double now);
	void StartFlood(const NpcRecord& news, double now);
	void EnterSearch(NpcDirector& director, const NpcRecord& news, bool fromChase, double now);

	void StepChase(NpcDirector& director, const NpcRecord& news, double now);
	void StepSearch(NpcDirector& director, double now, float dt);

	void ClearSeen(NpcDirector& director, double now);
	void AssignSearchRoles(NpcDirector& director, double now);
	void UpdateClaims(NpcDirector& director, double now);
	void UpdateWatchers(NpcDirector& director, double now, NpcRole from);
	void UpdateLooks(NpcDirector& director, double now);

	int ChooseClaim(const glm::vec3& from, const std::vector<glm::vec3>& taken, double now) const;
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

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;

	std::string Describe(double now) const override;

	// The fight is still on for its members (somebody saw the target lately, or somebody runs for the bell).
	bool Live() const { return live; }

	// Nobody sees the target (and no one is holding the fight from behind cover): it is hiding.
	bool Hidden() const { return hidden; }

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

	void UpdateAlarmRunner(NpcDirector& director, double now, bool seen);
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

// The civilians that run from one danger (§14.1): the Panic situation plans where each of them runs to, so that no two run to the same
// place. It holds no roles. The danger is what each member knows of it (its own memory); a place is kept while the danger stays
// where the place was chosen against, and the members' skills run there (FleeSkill) or cower when there is no place.
class PanicSituation : public NpcSituation
{
public:

	PanicSituation(const std::string& subject, int id) : NpcSituation(SituationKind::Panic, subject, id) {}

	void Open(NpcDirector& director, double now) override {}
	void Step(NpcDirector& director, double now, float dt) override;

	std::string Describe(double now) const override;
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
};
