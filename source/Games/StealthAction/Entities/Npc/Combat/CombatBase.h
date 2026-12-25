#pragma once

#include "../States/NpcState.h"
#include <Helpers/JsonMacros.hpp>

class Entity;
struct AnimationEvent;

// The NPC deals with his current target (NpcBase::IsDealingWithTarget). The subclasses decide how, NpcBase::SelectCombat
// picks one: Arresting until the target is to be attacked, then the one from NpcBase::CreateCombat.
class CombatBase : public NpcState
{
public:
	CombatBase(NpcBase* owner) : NpcState(owner) {}

	void Enter() override { unseenTime = 0.0f; }
	void Exit() override { StopFight(); }

	// He can't attack right now: he does not see the target, is stunned or does something else. Can be called every frame.
	virtual void StopFight() {}

	virtual bool AimsAtTarget() { return false; } // he turns to the target, walks slowly and holds his weapon up
	virtual bool IsSwinging() { return false; }

	virtual void OnAnimationEvent(const AnimationEvent& event) {}
	virtual void WarnAboutAttack(Entity* from) {} // somebody swings at him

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
