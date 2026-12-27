#pragma once

#include "BodyReactionTypes.h"

// How far a character is from falling: the velocity it was thrown with (the disturbance) and how well it can still catch
// itself (the stability). Hits and pushes add up here; steps take the disturbance away again.
class BalanceModel
{
public:
	enum class Result : uint8_t { None, StartStumble, Fall };

	// The rig and tuning are the owner's and must outlive the model.
	BalanceModel(const BodyReactionRig& rig, const BodyReactionTuning& tuning) : rig(rig), tuning(tuning) {}

	void SetComHeight(float height) { comHeight = height; }

	void AddHit(BodyRegion region, const glm::vec3& impulse);   // N*s
	void AddPush(const glm::vec3& velocity);                    // m/s
	void AddWallImpact(const glm::vec3& normal);                // the wall's normal, pointing away from it

	float Capture() const;   // m the character must step to stop the fall

	Result Update(float dt);
	void BeginStumble(const glm::vec3& velocity);   // the simulated body goes with this and has to step
	bool TakeStep();         // a step while stumbling; false: the legs give way
	bool LegsGiveOut() const;  // shot in the legs once too often
	float StandsUpTo() const;  // 0..1, how well it takes the next bullet: many at once break through, and so does a push
	void EndStumble();
	void Reset();

	glm::vec3 disturbance = glm::vec3(0.0f);   // horizontal, m/s
	glm::vec3 walk = glm::vec3(0.0f);          // m/s, the way the owner goes by itself: no part of what it was thrown with
	float stability = 1.0f;                    // 0..1
	int stepsTaken = 0;
	float regenDelayLeft = 0.0f;
	float shotLoad = 0.0f;                     // N*s of bullets of the last moments
	float sinceShot = 1000.0f;                 // s
	bool pushed = false;                       // what it fights is a push, not bullets
	bool stumbling = false;                    // from StartStumble until the steps recovered or gave up

private:
	const BodyReactionRig& rig;
	const BodyReactionTuning& tuning;
	float comHeight = 1.0f;
};
