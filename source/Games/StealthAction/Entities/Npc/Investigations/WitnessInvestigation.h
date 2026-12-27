#pragma once

#include "AlertedInvestigationBase.h"

// Somebody he saw doing something wrong is out of his sight. A guard hunts him then (HuntingInvestigation). A civilian goes to a
// guard and tells him who it was and where he saw him last, and the guard hunts him.
class WitnessInvestigation : public AlertedInvestigationBase
{
public:
	WitnessInvestigation(NpcBase* owner) : AlertedInvestigationBase(owner) {}

	void Update(float deltaTime) override;

	float OrientRotationSpeed() const override { return 0.0f; } // he does not look there first
	float OrientWaitTime() const override { return 0.0f; }

protected:
	void TellGuard(NpcBase& guard) override;
};
