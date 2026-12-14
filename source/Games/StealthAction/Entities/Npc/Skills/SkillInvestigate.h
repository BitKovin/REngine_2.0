#pragma once

#include "NpcSkill.h"

// Walks the NPC through what it is looking into on its own (Investigations/, NPC_AI_DESIGN.md §12) while what it is curious about is its top
// concern and it is the one who walks there.
class InvestigateSkill : public NpcSkill
{
public:

	const char* Id() const override { return "investigate"; }

	bool Wants(const NpcContext& context) const override;
	void Update(NpcContext& context) override;

	std::string Describe(double now) const override { return description; }

private:

	std::string description;
};
