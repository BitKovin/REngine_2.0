#pragma once

#include "InvestigationBase.h"

// Shared base for all alert-level investigations (TargetSeen, NpcInTrouble,
// WeaponFire, Body, Explosion). Handles the guard-reporting logic so subclasses don't repeat it.
class AlertedInvestigationBase : public InvestigationBase
{
public:
	AlertedInvestigationBase(NpcBase* owner) : InvestigationBase(owner) {}

	void OnStart() override;
	void LateUpdate() override;
	bool Alerted() override { return true; }

protected:
	// Called when the owner is a civilian and there is no guard to report to. Override to add reason-specific fallback behaviour.
	virtual void OnNoGuardFound() {}

	void Walk(float deltaTime) override;

private:
	bool reachedGuard = false; // he tells him in LateUpdate
};
