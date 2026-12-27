#pragma once

#include "NpcState.h"

// The NPC does his job: he walks to where his TaskPoint wants him. What he does there is up to the TaskPoint
// (NpcBase::UpdateTask), so every kind of job is a subclass of TaskPoint and not of this.
class NpcJob : public NpcState
{
public:
	NpcJob(NpcBase* owner) : NpcState(owner) {}

	void Update(float deltaTime) override;
	std::string GetDebugText() const override;
};
