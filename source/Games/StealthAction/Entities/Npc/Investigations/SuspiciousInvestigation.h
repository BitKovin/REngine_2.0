#pragma once

#include "InvestigationBase.h"
#include "LookAround.h"

// Somebody was noticed and got out of sight before he was recognised. This NPC walks to where he was seen last and looks around.
// He need not be the one who noticed him, NpcAlert chooses who goes.
class SuspiciousInvestigation : public InvestigationBase
{
public:
	SuspiciousInvestigation(NpcBase* owner) : InvestigationBase(owner) {}

	void OnStart() override;
	void Update(float deltaTime) override;

protected:
	void Walk(float deltaTime) override;

private:
	LookAround lookAround = LookAround(3, 1.0f);
};
