#pragma once

#include <string>
#include <glm.h>
#include <json.hpp>
#include "../States/NpcState.h"

enum class InvestigationReason
{
	Attacked,
	Hunting,
	NpcInTrouble,
	WeaponFire,
	Body,
	Explosion,
	Scream,
	Suspicious,
	LoudNoise,
	Noise,
	Trespasser,
	LookAt,
	None
};

class NpcBase;

// The NPC turns to the place, walks there and waits a moment. The subclasses decide what happens then.
class InvestigationBase : public NpcState
{
public:
	InvestigationBase(NpcBase* owner) : NpcState(owner) {}

	void Start(InvestigationReason reason, vec3 target, std::string causer, bool sharedByNpc, bool restarted);

	virtual void OnStart() {}
	void Enter() override;
	void Update(float deltaTime) override;
	virtual bool Alerted() { return false; }
	virtual void ReachedTarget();
	float GetWaitingProgress() const { return waitedAtTarget / DelayAfterReach; } // 1 = he has waited long enough at the place
	virtual void Finish();

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

	std::string GetDebugText() const override;

	// -----------------------------------------------------------------------
	// Orient phase — before walking the NPC turns to face the investigation
	// target, then holds that pose briefly.  Override either value (> 0) in
	// a subclass to enable; both default to 0 (feature disabled).
	//
	//   OrientRotationSpeed  degrees per second (0 = disabled)
	//   OrientWaitTime       seconds to stand still after rotation completes
	//
	// The two values are independent: you can rotate without waiting, wait
	// without rotating (instant snap + hold), or combine both.
	// -----------------------------------------------------------------------
	virtual float OrientRotationSpeed() const { return 180.0f; }
	virtual float OrientWaitTime()      const { return 0.75f; }
	virtual bool StopWhenSeeCauser() const { return false; }


	vec3 target{};
	std::string causer = "";
	bool sharedByNpc = false;
	InvestigationReason reason = InvestigationReason::None;
	bool restarted = false; // true if this investigation is a restart of a previous one

	vec3  TargetLocation{};
	float DelayAfterReach = 1;

	float orientTimer = 0.0f;

protected:
	void Orient(float deltaTime);

	virtual void Walk(float deltaTime); // where the investigation takes him once he has turned

	// Walks him to a place and calls ReachedTarget after he waited there for DelayAfterReach.
	void WalkAndWait(vec3 place, float acceptanceRadius, float deltaTime);

	bool IsFinished() const;

	float waitedAtTarget = 0.0f;

	// Single countdown that encodes both stages:
	//   orientTimer > OrientWaitTime()  →  still rotating
	//   orientTimer in (0, OrientWaitTime()]  →  waiting (already facing target)
	//   orientTimer <= 0                →  orient phase complete


	float StayInPlaceAfterFinishTime = 1.0f; // how long the NPC stays in place after finishing investigation before it can start moving again

};
