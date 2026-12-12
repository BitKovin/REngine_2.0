#pragma once

#include "../../Director/NpcSituation.h"
#include "../../NpcBase.h"
#include "NpcSkill.h"

class Player;

// Fights a hostile with the blade (NPC_AI_DESIGN.md §17.8). The Combat situation gives one NPC (two on hard) the MeleeAttack
// token and tells it when it may swing; that one closes in, faces the target and starts a slash (a heavy blow against a
// blocking target, a kick against one that has turtled for long). Everybody else circles on the ring round the target the
// situation gave them, now and then standing guarded (a visible stance that stops frontal blows) or, when trained, stepping in
// and back as a feint. A swing never starts outside the view of the player. The swing itself is the body's (NpcMelee).
//
// A swordsman always fights this way; a gunman with a sword (the watchman) draws it when the hostile is close and puts it
// away again when it is not.
class MeleeSkill : public NpcSkill
{
public:

	const char* Id() const override { return "melee"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override { drawn = true; }
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override;
	float MinCommit() const override { return 0.5f; }

	std::string Describe(double now) const override { return mode; }

private:

	bool drawn = false;
	std::string mode = "idle";

	double nextGuardAt = 0.0;
	double guardUntil = -1.0;
	double nextFeintAt = 0.0;
	double feintUntil = -1.0;
	double blockingSince = -1.0;       // the target has been blocking since

	// What one frame of the melee works from: gathered once at the top of Update and read by the steps below. It is not a member, so
	// nothing of it outlives the frame it was built for.
	struct MeleeFrame
	{
		explicit MeleeFrame(NpcContext& context)
			: context(context), melee(context.profile.melee), traits(NpcFactionTable::TraitsOf(context.npc.GetFractionTag())),
			  npc(context.npc), intent(context.intent), now(context.now)
		{
		}

		NpcContext& context;             // the frame this belongs to, for the calls that take the whole thing

		const NpcMeleeTuning& melee;
		const NpcFactionTraits& traits;
		NpcBase& npc;
		BodyIntent& intent;
		double now;

		NpcOrder order;                // what the Combat situation told this NPC to do
		std::string subject;           // who it fights
		bool ordered = false;          // the situation has an order for it (false: it fights on its own concern)

		bool sees = false;             // the subject is in view
		vec3 believed = vec3();        // where it is taken to be
		float distance = 0.0f;         // how far that is

		const Player* player = nullptr; // the subject itself, when it is a player
		bool blocking = false;          // and it is hiding behind a shield
	};

	// The steps of Update, in order.
	bool BeginFrame(MeleeFrame& frame);
	void PoseForTheTarget(MeleeFrame& frame);
	void WalkToTheLastPlace(MeleeFrame& frame);
	void NoteBlocking(MeleeFrame& frame);
	void FightWithTheBlade(MeleeFrame& frame);
	void WaitForItsTurn(MeleeFrame& frame);
};
