#pragma once

#include "../../Director/NpcSituation.h"
#include "../Body/NpcDodge.h"
#include "NpcFightStats.h"
#include "../Body/NpcGun.h"
#include "NpcLookAround.h"
#include "NpcSkill.h"

// Fights a hostile with a gun (NPC_AI_DESIGN.md §17.5, §17.7): the NPC goes to the post its Combat situation gave it (sprinting
// with the gun at the chest when it is far), brings the gun up in a readable aim-up and shoots in bursts. Only a token holder
// aims to hit, and then only by the fairness rules; everybody else near-misses. It ducks behind low cover between bursts,
// reloads in a real window, gives ground to a hostile that closes in and kicks it when it is on top, shoots near misses at the
// place a hidden target was last seen, and, in a back-covering pair, looks behind its partner. Everything it knows of the target
// is in its own memory: it reads the target itself only while it is looking at it.
class FightSkill : public NpcSkill
{
public:

	const char* Id() const override { return "fight"; }

	// Whether a shooter at `shooter` is outside the view of the player `target` (more than `halfAngle` degrees off the camera).
	// What the fairness rule of 17.5 reads, and what the situation gives its tokens by.
	static bool OutsideView(const Entity& target, const vec3& shooter, float halfAngle);

	// Whether the world is between a gun at `muzzle` and `aimPoint` (a wall, or the cover that the shots would scatter on). What the shooter
	// reports as a blocked shot, and what the check looks for in a post (17.7).
	static bool LineBlocked(const NpcFightTuning& fight, const vec3& muzzle, const vec3& aimPoint);

	float Want(const NpcContext& context) const override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override;
	float MinCommit() const override { return 0.5f; }

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;
	std::string Describe(double now) const override;

	const NpcFightStats& Stats() const { return stats; }

private:

	NpcGun gun;
	NpcDodge dodge;
	NpcFightStats stats;
	std::string mode = "idle";       // for the debug panel and the tests: what it is doing

	// The sighting
	double lastSeenAt = -1.0e9;
	bool seenBefore = false;
	bool acquired = false;           // the gun is up for this sighting (the aim-up tell is done)
	double aimStartedAt = -1.0;
	double reactUntil = 0.0;
	int shotsSinceAcquire = 0;
	bool firstShotTimed = false;

	// Bursts
	int burstLeft = 0;
	double nextShotAt = 0.0;
	double burstPauseUntil = 0.0;
	double duckUntil = 0.0;          // a crouch behind cover holds until then (17.7)
	bool crouching = false;          // the last frame asked for a crouch
	double nextSuppressAt = 0.0;

	// The damage this shooter may still do to the target within the current second
	double damageWindowStart = 0.0;
	float damageInWindow = 0.0f;

	// Back-covering
	double nextGlanceAt = 0.0;
	double glanceUntil = -1.0;
	vec3 glancePoint = vec3();

	// Throwing
	double throwEndsAt = 0.0;
	double throwBlockedSince = -1.0;

	// Shooting
	double shotBlockedSince = -1.0;  // the world has been between the gun and the target since then

	// The check (17.7): the walk to the last known place, or up on a target the gun has no line to
	NpcLookAround look;
	double checkArrivedAt = -1.0;
	bool checkReported = false;

	double lastHurtHandled = -1.0e9;
	NpcRole lastRole = NpcRole::None;

	// What one frame of the fight works from: gathered once at the top of Update and read by the steps below, which fill in what they
	// work out. It is not a member, so nothing of it outlives the frame it was built for.
	struct FightFrame
	{
		explicit FightFrame(NpcContext& context)
			: context(context), fight(context.profile.fight), combat(NpcSituationTuning::Get().combat),
			  traits(NpcFactionTable::TraitsOf(context.npc.GetFractionTag())), mind(context.mind), npc(context.npc),
			  intent(context.intent), now(context.now)
		{
		}

		NpcContext& context;             // the frame this belongs to, for the calls that take the whole thing

		const NpcFightTuning& fight;
		const NpcCombatTuning& combat;
		const NpcFactionTraits& traits;
		NpcMind& mind;
		NpcBase& npc;
		BodyIntent& intent;
		double now;

		NpcOrder order;                // what the Combat situation told this NPC to do
		std::string subject;           // who the fight is about
		bool ordered = false;          // the situation has an order for it (false: it fights on its own concern)
		const NpcRecord* record = nullptr;

		bool sees = false;             // the subject is in view
		vec3 believed = vec3();        // where it is taken to be
		float distance = 0.0f;         // how far that is
		float speed = 0.0f;            // how fast the body is already going
		bool checking = false;         // the role that walks up on the target (17.7)
		bool running = false;          // the body is going forward at a run's pace

		vec3 destination = vec3();     // where the body is to stand
		float accept = 0.0f;           // how near that counts as being there
		bool hasDestination = false;
		float toDestination = 0.0f;
		bool atPost = false;
	};

	// The steps of Update, in order.
	bool BeginFrame(FightFrame& frame);
	void TickGun(FightFrame& frame);
	void OnRoleChanged(FightFrame& frame);
	void NoteSighting(FightFrame& frame);
	void AskForNewPostWhenHurt(FightFrame& frame);
	void FaceTheTarget(FightFrame& frame);
	void ChooseStand(FightFrame& frame);
	void UpdateDuck(FightFrame& frame, bool wasCrouching);
	void MoveToPost(FightFrame& frame);
	void FaceTheWayItGoes(FightFrame& frame);
	void ChooseGunAction(FightFrame& frame, bool wasCrouching);
	void AimAndShoot(FightFrame& frame);
	void ReportCheck(FightFrame& frame);
	void CoverPartnersBack(FightFrame& frame);

	void NewAcquisition(const NpcContext& context);
	bool GiveGround(NpcContext& context, const std::string& subject, const vec3& threat, float distance, bool continuing);
	bool Throw(NpcContext& context, const std::string& subject, const vec3& believed);
	void Fire(NpcContext& context, const vec3& aimPoint, bool hit);

	// The steps of Shoot, in order.
	bool BurstIsReady(const NpcFightTuning& fight, const NpcFactionTraits& traits, double now);
	bool TurnedToAimPoint(const NpcContext& context, const vec3& aimPoint);
	bool LineIsClear(const NpcContext& context, const NpcOrder& order, const std::string& subject, const vec3& aimPoint);
	float AimedChance(NpcContext& context, const NpcOrder& order, Entity* target, const std::string& subject, float distance, bool& token, bool& offscreen);
	void NoteHitRoll(const NpcContext& context, const std::string& subject, float chance, bool token, bool offscreen);
	bool Shoot(NpcContext& context, const NpcOrder& order, const std::string& subject, float distance);
	void NoteTheShot(NpcContext& context, const NpcFactionTraits& traits);
	void Suppress(NpcContext& context, const vec3& place);
	void StartDuck(const NpcContext& context);
	static bool SolveLob(const NpcThrowTuning& tuning, const vec3& from, const vec3& target, vec3& velocity);
	float HitChance(const NpcContext& context, const std::string& subject, float distance, bool& offscreen) const;
};
