#pragma once

#include "../States/NpcState.h"
#include <Helpers/JsonMacros.hpp>

class Entity;
struct AnimNotify;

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

	virtual bool FacesTarget() { return false; } // he turns to where the target is and walks slowly. Otherwise he runs and looks where he goes
	virtual float GetSlowSpeed() { return 2.0f; } // while he faces the target

	virtual bool UsesSword() const { return false; }
	virtual bool AimsAtTarget() { return false; } // holds his weapon up
	virtual bool IsBlocking() const { return false; } // holds his sword up against a blow
	virtual bool IsSwinging() { return false; }
	virtual bool IsDucking() { return false; }

	virtual void OnAnimationEvent(const AnimNotify& event) {} // of a clip he plays, also when nobody sees him
	virtual void OnHurt() {}
	virtual bool BlocksHit(float damage, Entity* attacker) { return false; } // somebody hits him with a sword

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
