#pragma once

#include "AlertedInvestigationBase.h"

// A civilian asks the trespasser to leave. When he stays, the civilian tells a guard, who goes there and looks himself.
class TrespasserInvestigation : public AlertedInvestigationBase
{
public:
	TrespasserInvestigation(NpcBase* owner) : AlertedInvestigationBase(owner) {}

	void OnStart() override;
	void Update(float deltaTime) override;
	bool Alerted() override { return false; } // nobody runs because of a trespasser

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

protected:
	void OnNoGuardFound() override;

private:
	float timeToLeave = 5.0f; // then he goes to a guard

	void WaitForHimToLeave(vec3 trespasserPosition, float deltaTime);
};
