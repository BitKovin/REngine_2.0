#pragma once

#include "CombatBase.h"
#include <Delay.hpp>

// The start of a fight: a guard follows the target and warns it before he attacks. A trespasser is only told to leave.
class Arresting : public CombatBase
{
public:
	Arresting(NpcBase* owner) : CombatBase(owner) {}

	void Update(float deltaTime) override;
	std::string GetDebugText() const override;

private:
	void UpdateWarning(float deltaTime);
	void TellToLeave();

	Delay leavePhraseDelay;
};
