#pragma once

// A body that works itself up from the ground (BODY_REACTION_DESIGN.md, 5.13). Every part is simulated and follows the
// get-up animation with muscles that have only so much strength: it leans on what is in its way, waits for itself when it
// falls behind, gives way where it is shot and goes down again when that is too much.

#include <unordered_map>
#include <vector>

#include "../SkeletalMesh.hpp"
#include "BodyReactionTypes.h"

class GetUp
{
public:
	// The rig and tuning are the owner's and must outlive this.
	GetUp(SkeletalMesh* mesh, const BodyReactionRig& rig, const BodyReactionTuning& tuning) : mesh(mesh), rig(rig), tuning(tuning) {}

	bool Active() const { return active; }

	// `pose`: what the animation wants now, replaced by what the body does. `timeLeft`: s until it stands; by then the two are
	// the same. Starts by itself on the first call.
	void Update(float dt, float timeLeft, std::vector<ReactionPart>& parts, AnimationPose& pose);
	void Shake(float impulse) { shock += impulse; }           // N*s: a hit or a push takes strength from the whole body
	bool GivesOut() const { return shock > tuning.getUpGivesOut; }   // it cannot go on, and has to lie down again
	float Pace() const { return pace; }                       // 0..1, how fast the animation may go on
	glm::vec3 Velocity() const;                               // m/s, of the trunk

	void End(std::vector<ReactionPart>& parts);                   // it stands: the parts follow the animation again
	void Leave(std::vector<ReactionPart>& parts);                 // it becomes a ragdoll, which takes the parts as they are

private:
	struct Target
	{
		glm::vec3 position = glm::vec3(0.0f);
		glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	};

	bool Begin(std::vector<ReactionPart>& parts, const std::unordered_map<hashed_string, glm::mat4>& model);
	void Follow(const std::vector<ReactionPart>& parts, size_t index, const Target& target, float dt, float strength);
	void ReadPose(const std::vector<ReactionPart>& parts, AnimationPose& pose, float share);

	SkeletalMesh* mesh;
	const BodyReactionRig& rig;
	const BodyReactionTuning& tuning;

	bool active = false;
	bool begun = false;                // since the last frame: the targets have no speed yet
	float held = 1.0f;                 // 1 its muscles move it, 0 the animation alone: it hung on something for too long
	float time = 0.0f;                 // s since it started
	float behind = 0.0f;               // m the trunk is off the animation
	float stuck = 0.0f;                // s it has been
	float shock = 0.0f;                // N*s of hits, being forgotten
	float pace = 1.0f;

	glm::mat4 meshWorld = glm::mat4(1.0f);
	glm::quat meshRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	std::vector<Target> targets, before;                       // per part, world space
	std::unordered_map<hashed_string, glm::mat4> model;        // of the animation
	std::unordered_map<hashed_string, glm::quat> rotations;
};
