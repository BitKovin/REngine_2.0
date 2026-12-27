#pragma once

#include "PanicCrowd.h"
#include "../States/NpcState.h"

class NpcBase;

// A civilian who is scared screams, runs from the danger and hides until he has calmed down. Then his combat or investigation goes
// on: he looks for a guard and tells him. Before that he only tells a guard who is next to him. Guards don't panic.
class Panic : public NpcState
{
public:
	Panic(NpcBase* owner) : NpcState(owner) {}

	// Something scares him. He needs a moment to react. Whoever was only told about the danger does not scream.
	void Scare(const Danger& newDanger, bool wasTold = false);

	bool IsScared() const { return isActive || reactionTime >= 0.0f; }
	bool IsActive() const { return isActive; } // he has reacted
	bool CanTellGuard() const { return canTellGuard; } // then NpcBase::SelectState interrupts the panic for that

	const Danger& GetDanger() const { return danger; }
	float GetSpeed() const { return slowsDown ? 3.5f : 5.0f; }

	// LateUpdate, every frame, also when he does something else: is he scared, and of what.
	void UpdateFear();

	// He is startled, runs or hides.
	void Enter() override;
	void Update(float deltaTime) override;

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

	std::string GetDebugText() const override;

private:
	// ── Fear ──
	void Start();
	void CatchPanic();
	void UpdateDanger();
	bool IsNextToGuard();

	Danger danger;
	bool wasTold = false;

	float reactionTime = -1.0f; // until he panics, -1 = he does not
	bool isActive = false;
	float timeLeft = 0.0f; // until he has calmed down

	bool seesDanger = false;
	bool canTellGuard = false;

	// ── Running ──
	bool GetDirection(vec3& direction) const; // false = he stays where he is
	bool HasGotAway() const;
	bool IsStuck(float deltaTime);
	bool IsDangerClose() const;
	bool StartRunningStraight();
	bool RunStraight(float deltaTime);
	void LookBack(float deltaTime);
	void Hide();
	void LookAtDanger();

	FleeWay way; // from the map of the crowd
	float runningTime = 0.0f; // since he began to panic
	float startDistance = 0.0f; // to the danger, when he began
	bool hasHidden = false;
	bool slowsDown = false;

	vec3 straightTarget = vec3(); // straight away from the danger
	float straightTime = 0.0f; // he runs there for this long

	vec3 stuckPosition = vec3();
	float stuckTime = 0.0f;

	float lookBackTime = 3.0f; // until he looks back the next time, below 0 he does

	const char* action = "";
};
