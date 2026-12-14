#pragma once

#include "NpcSkill.h"

// Telling a guard what it saw (NPC_AI_DESIGN.md §14.2, §7). A witness (a civilian who identified a culprit or found a body) and an
// NPC that was spared by a hostile it gave itself up to run to the nearest guard they know of (seen not long ago, not known to be
// dead) and tell it in person: the report itself is the Mind's (it goes when they stand within reach and the guard is in sight).
// The skill also holds the standing part of any report: while one is told face to face (7), the teller and the listener both stand
// still facing each other for the report's time.
//
// A witness never moves toward the danger to report: it runs for safety first (FleeSkill) and tells a guard once it is safe, when a guard comes to it,
// or when a guard is on the way it runs anyway (SafeToReport).
class ReportSkill : public NpcSkill
{
public:

	const char* Id() const override { return "report"; }

	// Whether going to `guard` takes it away from the danger it knows of (or there is none).
	static bool SafeToReport(const NpcContext& context, const NpcRecord& guard);

	bool Wants(const NpcContext& context) const override;

	// The report that must be told now: a guard that came to a panicking NPC, or a report being told face to face.
	bool Urgent(const NpcContext& context) const;

	void Start(NpcContext& context) override;
	void Update(NpcContext& context) override;

	std::string Describe(double now) const override { return mode; }

private:

	std::string mode = "idle";
};
