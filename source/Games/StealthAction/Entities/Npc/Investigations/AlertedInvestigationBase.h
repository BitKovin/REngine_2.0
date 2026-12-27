#pragma once

#include "InvestigationBase.h"

// Shared base for everything that is too dangerous for a civilian (NpcInTrouble, WeaponFire, Body, Explosion). He goes to a guard
// and tells him, and the guard does the investigation instead.
class AlertedInvestigationBase : public InvestigationBase
{
public:
	AlertedInvestigationBase(NpcBase* owner) : InvestigationBase(owner) {}

	void OnStart() override;
	void Enter() override;
	void LateUpdate() override;
	void ReachedTarget() override;
	bool Alerted() override { return true; }

protected:
	// Called when the owner is a civilian and there is no guard to report to. Override to add reason-specific fallback behaviour.
	virtual void OnNoGuardFound() {}

	// The guard has listened to the end. Called in LateUpdate.
	virtual void TellGuard(NpcBase& guard);

	void Walk(float deltaTime) override;

private:
	void WalkToGuard(float deltaTime);

	bool guardListens = false;
	bool hasFinishedTelling = false; // the guard learns it in LateUpdate
};
