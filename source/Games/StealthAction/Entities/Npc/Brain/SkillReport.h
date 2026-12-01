#pragma once

#include "NpcSkill.h"

// Telling a guard what it saw (NPC_AI_DESIGN.md §14.2, §7). A witness (a civilian who identified a culprit or found a body) and an
// NPC that was spared by a hostile it gave itself up to run to the nearest guard they know of (seen not long ago, not known to be
// dead) and tell it in person: the report itself is the Mind's (it goes when they stand within reach and the guard is in sight).
// The skill also holds the standing part of any report: while one is told face to face (7), the teller and the listener both stand
// still facing each other for the report's time.
//
// A frightened NPC runs for safety first (FleeSkill); a guard that is closer than what it fears it runs to at once.
class ReportSkill : public NpcSkill
{
public:

	const char* Id() const override { return "report"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override;
	void Update(NpcContext& context) override;

	std::string Describe(double now) const override { return mode; }

private:

	std::string mode = "idle";
};
