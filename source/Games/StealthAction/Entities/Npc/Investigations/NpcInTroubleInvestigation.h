#pragma once
#include "AlertedInvestigationBase.h"

// A guard comes to a colleague who called him or whom he saw in trouble: one who fights, or needs help getting up.
class NpcInTroubleInvestigation : public AlertedInvestigationBase
{
public:
	NpcInTroubleInvestigation(NpcBase* owner) : AlertedInvestigationBase(owner) {}
	void LateUpdate() override;
	void Finish() override;
};
