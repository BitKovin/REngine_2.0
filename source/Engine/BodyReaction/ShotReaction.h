#pragma once

// What a bullet does to a body beyond its push (BODY_REACTION_DESIGN.md, 5.12): where it was hit, and the posture the pain
// asks for. It bends over a hit in the belly, arches from one in the back, glances between the wound and whoever shot, and holds
// the wound with the hands it has free.
// It all goes into the animated pose. Feet, hands and head keep their places, and a gun stays on its target.

#include <unordered_map>

#include "../SkeletalMesh.hpp"
#include "BodyReactionTypes.h"

class ShotReaction
{
public:
	// The rig and tuning are the owner's and must outlive this.
	ShotReaction(SkeletalMesh* mesh, const BodyReactionRig& rig, const BodyReactionTuning& tuning) : mesh(mesh), rig(rig), tuning(tuning) {}

	void LoadAssets(const std::unordered_map<hashed_string, glm::mat4>& restModel);   // model space rest pose

	// `simulated`: the body takes the push of the bullet itself, only the pain is left to show.
	void Take(const ReactionHit& hit, bool simulated);
	void Reset();

	// Something of the pain is still to be seen.
	bool Active() const { return active; }
	void Pose(float dt, AnimationPose& pose);

	bool gunInHand = true;   // that hand is not free for the wound
	bool aiming = false;     // and points at something
	bool moving = false;     // it goes somewhere: it bends less

	// Puts the gun hand back to where it points in `animated`, whatever the body under it does in `pose`.
	void SteadyGun(const AnimationPose& animated, AnimationPose& pose, float share);

	// What is left of a hit on the gun arm, in the world.
	glm::quat AimOff() const;

	// 0..1, how much that arm is with the wound instead of balancing. 0 left, 1 right.
	float ArmBusy(int arm) const { return hands[arm].weight; }

	// The hand stays where it was in `before` and turned as it was, however the shoulder moves; `along` is the share of the way it
	// goes with the shoulder.
	void HoldArm(int arm, const std::unordered_map<hashed_string, glm::mat4>& before, float weight, float along, AnimationPose& pose);

private:
	struct Hand
	{
		float delay = -1.0f;                      // s into the pain, below zero: it stays where it is
		float weight = 0.0f;
		glm::vec3 point = glm::vec3(0.0f);        // model space
		glm::vec3 inward = glm::vec3(0.0f);
	};

	bool HoldsGun(int arm) const { return gunInHand && rig.weaponHand == (arm == 0 ? rig.handL : rig.handR); }
	glm::quat Rest(const hashed_string& bone) const;
	void ChooseHands();
	void GlanceAround(float dt, float pain);
	void Reach(int arm, AnimationPose& pose);
	void Jolt(const ReactionHit& hit, const glm::vec3& way);
	void MoveHips(const std::unordered_map<hashed_string, glm::mat4>& before, const glm::vec3& by, AnimationPose& pose);   // both feet stay

	SkeletalMesh* mesh;
	const BodyReactionRig& rig;
	const BodyReactionTuning& tuning;
	std::unordered_map<hashed_string, glm::mat4> rest;

	// The latest wound.
	bool active = false;
	hashed_string bone;
	BodyRegion region = BodyRegion::Spine;
	bool belly = false;                       // the lower part of the trunk
	glm::vec3 point = glm::vec3(0.0f);        // in the space of the bone
	glm::vec3 inward = glm::vec3(0.0f);       // the way the bullet went, in the space of the bone
	float front = 1.0f;                       // 1 hit from the front, -1 from behind
	float side = 0.0f;                        // -1 its left, 1 its right
	float severity = 0.0f;                    // 0..1
	float time = 0.0f;                        // s since the hit
	float painTime = 0.0f;                    // s into the pain, which more hits prolong and do not start over
	float held = 0.0f;                        // s the hands stay on it
	bool atWound = false;                     // where it looks: at the wound, or on with what it did
	float lookTime = 0.0f;                    // s until it looks the other way

	// How far the posture has got, followed smoothly so that a second hit carries on from the first.
	float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;   // rad, forward, to its right, over its right side
	float look = 0.0f, spread = 0.0f, dip = 0.0f;
	Hand hands[2];                            // left, right

	// What the push of the bullet does to the trunk, on its way back already: turned about the axes of the model and moved.
	glm::vec3 joltTurn = glm::vec3(0.0f), joltTurning = glm::vec3(0.0f);   // rad, rad/s
	glm::vec3 joltShift = glm::vec3(0.0f), joltShifting = glm::vec3(0.0f); // m, m/s
	float sag[2] = { 0.0f, 0.0f }, sagging[2] = { 0.0f, 0.0f };            // rad, rad/s: the arm that was hit gives way
	bool chosenWithGun = true;                // gunInHand when the hands were chosen

	// Per frame, kept to reuse their storage.
	std::unordered_map<hashed_string, glm::mat4> model;
	std::unordered_map<hashed_string, glm::mat4> bent;
	std::unordered_map<hashed_string, glm::quat> rotations;
};
