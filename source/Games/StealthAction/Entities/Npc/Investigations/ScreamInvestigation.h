#pragma once
#include "SearchInvestigationBase.h"

// A civilian screamed.
class ScreamInvestigation : public SearchInvestigationBase
{
public:
	ScreamInvestigation(NpcBase* owner) : SearchInvestigationBase(owner) {}

protected:
	float SearchDuration() const override { return 20.0f; }
	float SearchRadius()   const override { return 8.0f; }
};
