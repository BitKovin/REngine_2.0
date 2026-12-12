#pragma once

// The NPC (NPC_AI_DESIGN.md): one class for every role, picked by a profile (GameData/ai/roles/<id>.json).
// NpcBase keeps the body (damage, ragdoll, animation, task points, doors, the controller); this class is the brain: Mind (what it
// perceives and makes of it) -> Skills (what it does) -> Body (how it moves and looks).
//
// Map entity "npc": keyvalues `profile` (role id), `target` (start task point) and `squad` (NPCs with the same squad name know
// each other: one that was around and goes missing is looked for). The class names of the older maps and saves are the same
// entity with a profile of their own: npc_guard (guard), npc_guard_melee (swordsman), npc_guard_hybrid (watchman), npc_officer
// (officer), npc_civilian (civilian); a `profile` key still wins (Npc.cpp, MapClasses).

#include "NpcBase.h"

#include "Brain/Body/NpcBody.h"
#include "Brain/Mind/NpcBodyInfo.h"
#include "Brain/NpcData.h"
#include "Brain/Skills/NpcFightStats.h"
#include "Brain/Mind/NpcMind.h"
#include "Brain/Body/NpcPain.h"
#include "Brain/Skills/NpcSkill.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class NpcDirector;

class Npc : public NpcBase
{
	friend class NpcDirector; // collects the outbox of the Mind and fills its inbox (main thread, between updates)

public:

	Npc();

	void FromData(EntityData data);
	void Start();
	void LateUpdate();

	void Destroy();

	void Serialize(json& target);
	void Deserialize(json& source);

	// Whether the NPC takes part in anything: it perceives, sends, holds roles. A dead, unconscious or destroyed one does not
	// (§4.1 rule 4).
	bool InFight() const override { return hudAlert == NpcAlert::Combat; }
	bool CanAct() const override { return dead == false && Destroyed == false && unconscious == false && IsOff() == false; }

	// ── Identity (§16.1) ─────────────────────────────────────────────────────────────────────────────────────────────
	// What the map says of who this NPC is to the others, besides its role (the profile): the squads that know it, the zones it may
	// enter, whether the player may take its face or its body, and what is in character for it.

	// Whether somebody of this squad knows the NPC: its own squad and the ones its map key `acquaintances` names.
	bool IsKnownBySquad(const std::string& squadName) const;

	// Whether doing this ("weapon", "run", "crouch", "climb") is nothing odd for the NPC.
	bool InCharacter(const std::string& what) const;

	const std::vector<std::string>& AccessZones() const { return access; }

	// ── The player's powers (§16.5) ─────────────────────────────────────────────────────────────────────────────────
	// The player's verbs reach these through NpcDirector::UsePower (which asks `Possessable` and `LikenessAllowed`); main thread.

	bool Possessable() const { return possessable; }
	bool LikenessAllowed() const { return likenessAllowed; }

	// The player enters the NPC: it convulses and is the player's body, off until the player leaves it.
	void BeginPossession(const std::string& playerId);

	// The player leaves: the NPC stands disoriented for a while, then goes on wary, with no memory of the time.
	void EndPossession();

	// Mesmerized: off, staring, for this long (or until it is hurt); it remembers nothing afterwards.
	void Mesmerize(float seconds);

	bool IsPossessed() const { return possessedBy.empty() == false; }
	const std::string& PossessedBy() const { return possessedBy; }
	bool IsOff() const { return IsPossessed() || Time::GameTime < offUntil; }

	// ── Bodies (§13.1) ──────────────────────────────────────────────────────────────────────────────────────────────
	// What lies there when the NPC is dead or out cold, as whoever finds it can tell. The hooks below are what the player's
	// verbs (takedowns, feeding, hiding places: later) call; nothing else changes an NPC's body state.

	NpcBodyInfo GetBodyInfo() const;
	bool IsUnconscious() const { return unconscious; }

	// Knocked out: down and out of everything for `bodies.wakeTime` seconds, or until woken.
	void KnockOut();

	// Shaken awake (a guard tending it, a verb): it stands up, alarmed, and remembers where it was and what it had seen.
	void WakeUp();

	// Dies of a cause that is not a hit (feeding); `culprit` is who did it, when somebody did (a crime if it is a player, 15.4).
	void Kill(NpcBodyCause cause, const Entity* culprit = nullptr);

	// In a hiding spot: nobody sees the body there.
	void SetBodyHidden(bool hidden) { bodyHidden = hidden; }

	// Says a line through the voice player (main thread). False when the bank has no such event: nothing is played then.
	bool Speak(const std::string& eventPath);

	void UpdateDebugUI();

	// Damage and near misses arrive on the main thread and are handed to the Mind on the worker thread.
	void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;
	void OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone = "", Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;
	void UpdateObservationTarget() override;
	void OnNearMiss(Entity* shooter) override;

	// ── For the HUD (main thread, valid after LateUpdate) ──────────────────────────────────────────────────────────

	struct HudMeter
	{
		std::string subject;
		float value = 0.0f;
	};

	const std::vector<HudMeter>& GetHudMeters() const { return hudMeters; }

	// How far this NPC has noticed each subject, 0..1 (the "?" and "!" over its head, and the edge arrows).
	struct AwarenessReading
	{
		std::string subject;
		float value = 0.0f;
	};

	bool ShowsAwareness() const { return dead == false && unconscious == false; }

	// It has seen something of this subject that an authority has to be told, and is on its way to tell it (the witness icon, 14.2, 18.1).
	bool IsWitnessAbout(const std::string& subject) const { return std::find(hudWitness.begin(), hudWitness.end(), subject) != hudWitness.end(); }

	void GetAwareness(std::vector<AwarenessReading>& out) const
	{
		for (const HudMeter& meter : hudMeters)
		{
			AwarenessReading reading;
			reading.subject = meter.subject;
			reading.value = meter.value;
			out.push_back(reading);
		}
	}

	vec3 GetAwarenessAnchor() const { return hudPosition; }
	vec3 GetHudPosition() const { return hudPosition; }
	NpcAlert GetAlert() const { return hudAlert; }
	bool IsAlive() const { return dead == false; }

	// The Mind, the body, the running skill and the profile as they are after the last update (the automated tests read them:
	// Debug/AiTests, which also queues messages through TestMind).
	const NpcMind& GetMind() const { return mind; }
	NpcMind& TestMind() { return mind; }
	const NpcBody& GetBody() const { return body; }
	const NpcProfile& GetProfile() const { return *profile; }
	const std::string& ReserveOf() const { return reserve; }

	// Whether it has made this person out to be a hostile (what its shots may hurt, 15.1, 16.4); read between the NPCs' updates.
	bool TreatsAsHostile(const std::string& id) const { return mind.IsHostile(id); }
	const char* CurrentSkillId() const { return currentSkill ? currentSkill->Id() : ""; }

	// How the fight skill is doing (what the Combat situation and the tests look at); null for an NPC that cannot fight.
	const NpcFightStats* GetFightStats() const;

	// How the pain ladder and the blade are doing (what the tests read), and whether it is helpless now (feedable, 17.8).
	const NpcPainStats& GetPainStats() const { return painStats; }
	const NpcMeleeStats& GetMeleeStats() const { return body.Melee().Stats(); }
	bool IsStaggered() const { return painLevel == NpcPainLevel::Stagger && Time::GameTime < painUntil; }
	bool IsKnockedDown() const { return stunnedRagdoll; }

	// What the NPC's own thread asks of the main thread: a shot is a sound (sounds are emitted there), and a thrown stick of
	// dynamite is an entity that is spawned there. The shooter is the sound's causer, so its friends know where the fight is.
	void QueueGunshot() { ++pendingGunshots; }
	void QueueThrow(const vec3& from, const vec3& velocity, float fuse);

	// The blade is out (a swordsman, or a watchman that has drawn it).
	bool MeleeDrawn() const { return body.Weapon() == NpcWeaponState::Sword; }
	std::string CurrentSkillDescription(double now) const { return currentSkill ? currentSkill->Describe(now) : std::string(); }

protected:

	void LoadAssets();
	void UpdateBrain() override;
	bool KnocksDown(const std::string& bone, float damage) const override { return hitPain == NpcPainLevel::Knockdown; }
	vec3 ComputeFacing(const vec3& moveDirection, float dt) override;
	void UpdateWeaponPosture() override;

private:

	std::string profileId;                   // from the map key, else from the class the NPC was made as
	std::string squad;                       // map key: NPCs of one squad know each other
	std::string factionKey;                  // map key: the faction of this NPC when it is not its profile's
	std::string reserve;                     // map key: the alarm point whose bell calls this NPC (a reserve, 17.11)
	std::vector<std::string> acquaintances;  // map key: squads that know this NPC besides its own (16.1)
	std::vector<std::string> access;         // map key: zones this NPC may enter (16.1)
	std::vector<std::string> character;      // map key `inCharacter`: replaces the profile's list when the key is there
	bool hasCharacter = false;
	float baseNoticeMultiplier = 0.3f;       // how far off it is made out while its weapon is away
	bool possessable = true;                 // map key
	bool likenessAllowed = true;             // map key
	const NpcProfile* profile = nullptr;

	NpcMind mind;
	NpcBody body;
	std::unique_ptr<NpcContext> context;

	std::vector<std::unique_ptr<NpcSkill>> skills;
	NpcSkill* currentSkill = nullptr;
	double currentSkillSince = 0.0;

	struct PendingHit
	{
		NpcPainLevel pain = NpcPainLevel::None;
		float amount = 0.0f;
		std::string attackerId;
		vec3 origin = vec3();
	};

	std::mutex hitMutex;
	std::vector<PendingHit> pendingHits;

	// Pain: the ladder is asked on the main thread when the hit arrives; the reaction runs on the NPC's own thread.
	struct PendingThrow
	{
		vec3 from = vec3();
		vec3 velocity = vec3();
		float fuse = 0.0f;
	};

	std::atomic<int> pendingGunshots{ 0 };
	std::vector<PendingThrow> pendingThrows;     // guarded by hitMutex

	NpcPain pain;
	NpcPainLevel hitPain = NpcPainLevel::None;   // what the hit being applied right now does (KnocksDown reads it)
	NpcPainLevel painLevel = NpcPainLevel::None;
	double painUntil = 0.0;
	NpcPainStats painStats;

	// Body state: only the hooks above and the update below change it.
	bool unconscious = false;
	double unconsciousSince = -1.0e9;
	double wakeAt = 0.0;
	bool wokenPending = false;               // woken: the Mind is told on its own thread
	bool bodyHidden = false;

	// Off for a while without being hurt (4.1 rule 4): possessed (until released), disoriented after that, or mesmerized.
	enum class OffReason : int { None, Possessed, Disoriented, Mesmerized };
	OffReason offReason = OffReason::None;
	std::string possessedBy;                 // the player that is in this body, "" when none is
	double offUntil = -1.0e9;                // game time the NPC is itself again (a possessed one is off until it is released)
	double offSince = -1.0e9;
	bool offOver = false;                    // it just came to: the Mind is told on its own thread

	double deathTime = -1.0;                 // game time it was first seen dead; negative while it lives
	NpcBodyCause deathCause = NpcBodyCause::Unknown;
	NpcBodyCause lastDamageCause = NpcBodyCause::Unknown;
	std::string killerId;                    // the player whose hit (or deed) last hurt it, "" when none did: a death by it is a crime (15.4)

	// The body's chest and head hitboxes, found once; their positions are what the observation target publishes (main thread).
	std::atomic<bool> panicking{ false };   // the mind is broken: set by the brain, read for the observation target on the main thread
	Body* chestHitbox = nullptr;
	Body* headHitbox = nullptr;
	const Body* SampleHitbox(Body*& cached, const char* bone) const;

	std::vector<HudMeter> hudMeters;
	std::vector<std::string> hudWitness;
	vec3 hudPosition = vec3();
	NpcAlert hudAlert = NpcAlert::Calm;

	void ResolveProfile();
	void SetupObserver();
	void CreateSkills();

	void TakeHits(double now);
	void StartPain(NpcPainLevel level, double now);
	void AnnounceDeath();                    // the first time it is seen dead: when, and the sound it makes falling
	void UpdateUnconscious(double now);
	void UpdateOff(double now);
	void ChooseSkill(double now);
	NpcSkill* FindSkill(const std::string& id) const;

	// Asks the director to take the NPC into the situations its concerns call for and to let it go of the others.
	void SyncSituations(double now);

	// The steps of UpdateBrain, in order.
	void LetGoOfTheSkill();
	void TellTheMindItWoke(double now);
	void RunTheMind(double now, float dt);
	void HoldThroughTheHit();
	void LetASkillRun(double now);
	void FaceWhatItWasAskedToFace();
};
