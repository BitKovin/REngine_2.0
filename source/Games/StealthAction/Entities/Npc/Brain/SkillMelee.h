#pragma once

#include "NpcSkill.h"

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
};
