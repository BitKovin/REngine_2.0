#pragma once

#include "NpcState.h"
#include <Helpers/JsonMacros.hpp>

// The NPC deals with his current target (target_follow is set). It decides where he goes and when he gives up.
// The attacks themselves are in NpcBase::UpdateTargetAttack.
class CombatBase : public NpcState
{
public:
	CombatBase(NpcBase* owner) : NpcState(owner) {}

	void Enter() override { unseenTime = 0.0f; }

	nlohmann::json Serialize() override
	{
		nlohmann::json data;
		SERIALIZE_FIELD(data, unseenTime);
		return data;
	}

	void Deserialize(nlohmann::json& data) override
	{
		DESERIALIZE_FIELD(data, unseenTime);
	}

protected:
	float unseenTime = 0.0f; // how long he has been waiting for a target he lost
};
