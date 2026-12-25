#pragma once

#include "CombatBase.h"

// A civilian who saw the crime himself runs to a guard and tells him, then keeps away from the target until he has not
// seen it for a while. Without a guard he only runs away.
class CivilianCombat : public CombatBase
{
public:
	CivilianCombat(NpcBase* owner) : CombatBase(owner) {}

	void Enter() override;
	void Update(float deltaTime) override;

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

	std::string GetDebugText() const override;

private:
	bool guardTold = false;

	bool RunToGuard(); // false when there is nobody to tell (any more)
};
