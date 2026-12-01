#pragma once

#include "NpcSkill.h"

// Get out of the blast (NPC_AI_DESIGN.md §8, §17.7). A lit stick of dynamite the NPC has seen (whoever threw it) is a hazard in
// its memory with the blast radius and the time it should go off. Inside that reach, or close to it, nothing else matters:
// after a moment of surprise the NPC runs to a place clear of the blast, behind something when there is something, and stays
// there until the hazard is over.
class AvoidHazardSkill : public NpcSkill
{
public:

	const char* Id() const override { return "avoid_hazard"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override { hasPlace = false; }

	std::string Describe(double now) const override { return mode; }

private:

	double startedAt = 0.0;
	bool hasPlace = false;
	vec3 place = vec3();
	vec3 plannedFor = vec3();
	std::string mode = "idle";

	bool Plan(NpcContext& context, const NpcRecord& hazard);
};
