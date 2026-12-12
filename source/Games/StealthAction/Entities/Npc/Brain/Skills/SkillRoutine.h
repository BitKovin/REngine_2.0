#pragma once

#include "NpcSkill.h"

// Task points (NPC_AI_DESIGN.md §8, §25.12): the NPC walks to the point its task sends it to and the task point does the rest. The task point and
// its animation are released when another skill takes the body and picked up again on return. A skill that is not urgent (GameData/ai/tasks.json)
// first lets the task finish what it must, a seated NPC stands up, and an urgent one (flee, fight at close range, a hit) cuts it at once.
class RoutineSkill : public NpcSkill
{
public:

	const char* Id() const override { return "routine"; }

	float Want(const NpcContext& context) const override { return 10.0f; }

	void Start(NpcContext& context) override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override;
	bool Yields(NpcContext& context, const NpcSkill* next) override;

	std::string Describe(double now) const override { return "task points"; }

private:

	bool yielding = false;   // another skill wants the body and the task is finishing
};
