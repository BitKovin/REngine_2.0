#pragma once

#include "CombatBase.h"
#include "../Investigations/LookAround.h"
#include <Delay.hpp>

// The start of a fight: a guard follows the target and warns it before he attacks. A trespasser is only told to leave, but when
// he hides instead he is hunted and has to be arrested.
class Arresting : public CombatBase
{
public:
	Arresting(NpcBase* owner) : CombatBase(owner) {}

	void Update(float deltaTime) override;
	std::string GetDebugText() const override;

private:
	void UpdateWarning(float deltaTime);
	void TellToLeave();
	void SearchTarget(float deltaTime);

	Delay leavePhraseDelay;
	LookAround lookAround = LookAround(3, 0.8f);
};
