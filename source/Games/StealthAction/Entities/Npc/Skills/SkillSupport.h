#pragma once

#include "NpcSkill.h"

// Goes to the help of a friend whose gunfire it hears (NPC_AI_DESIGN.md §17.7). It knows where the shots came from (the friend
// is there) and nothing of who is shot at: it runs to a post near the shots with a view of the place, holds it with the weapon
// ready and its eyes on the place, and goes on until it sees a hostile itself (the fight takes over) or the shots have stopped
// for the combat situation's release time (the search for that place takes over).
class SupportSkill : public NpcSkill
{
public:

	const char* Id() const override { return "support"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override { hasPost = false; }
	void Update(NpcContext& context) override;
	float MinCommit() const override { return 1.0f; }

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;
	std::string Describe(double now) const override;

private:

	vec3 place = vec3();         // where the shots were heard when the post was chosen
	bool hasPost = false;
	vec3 post = vec3();
};
