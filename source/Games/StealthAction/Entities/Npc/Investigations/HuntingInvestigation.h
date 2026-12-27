#pragma once

#include "InvestigationBase.h"
#include "LookAround.h"
#include "../Combat/Hunt.h"

// A guard lost somebody he was after. He walks around with his weapon in his hand and looks for him, and recognises him
// faster than usual (NpcBase::UpdateKnownTarget).
//
// He hunts together with everybody else who lost him there. NpcCombatCoordinator tells him where to look next and when it is
// over, see Hunt. First all of them run to where he was seen last and on to where he probably went, from there on
// they walk and explore.
class HuntingInvestigation : public InvestigationBase
{
public:
	HuntingInvestigation(NpcBase* owner) : InvestigationBase(owner) {}

	void OnStart() override;
	void Update(float deltaTime) override;
	void LateUpdate() override;
	bool Alerted() override { return order.search.isLead; } // he runs there, after that he walks

	float OrientRotationSpeed() const override { return 0.0f; } // he does not stop and think first
	float OrientWaitTime() const override { return 0.0f; }

private:
	void JoinFight(const std::string& finderId);

	HuntOrder order; // what he has to do
	SearchReport search; // and how it goes

	LookAround lookAround = LookAround(2, 1.2f);
};
