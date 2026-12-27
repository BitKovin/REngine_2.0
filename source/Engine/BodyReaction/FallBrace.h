#pragma once

// An awake body on its way down (BODY_REACTION_DESIGN.md, 5.9). What held it up gives out over a moment instead of all at
// once, the hands go for the ground it falls on, and the head is held away from it. Once it lies, everything is loose.

#include <unordered_map>
#include <vector>

#include "../SkeletalMesh.hpp"
#include "BodyReactionTypes.h"

class FallBrace
{
public:
	// The rig and tuning are the owner's and must outlive this.
	FallBrace(SkeletalMesh* mesh, const BodyReactionRig& rig, const BodyReactionTuning& tuning) : mesh(mesh), rig(rig), tuning(tuning) {}

	void LoadAssets(const std::unordered_map<hashed_string, glm::mat4>& restModel);   // model space rest pose

	void Begin(const std::vector<ReactionPart>& parts);   // the mesh has just become a ragdoll
	void Update(float dt, const std::vector<ReactionPart>& parts);
	void End(const std::vector<ReactionPart>& parts);     // limp at once

	bool Active() const { return active; }

private:
	glm::quat Rest(const hashed_string& bone) const;
	glm::vec3 RestPosition(const hashed_string& bone) const;
	Body* Find(const hashed_string& bone) const;      // null: gone, a severed part
	void Reach(const std::vector<ReactionPart>& parts, float effort);
	void HoldHead(const std::vector<ReactionPart>& parts, float effort);
	void Drive(const std::vector<ReactionPart>& parts, const hashed_string& bone, const glm::quat& target, float effort);

	SkeletalMesh* mesh;
	const BodyReactionRig& rig;
	const BodyReactionTuning& tuning;
	std::unordered_map<hashed_string, glm::mat4> rest;

	bool active = false;
	float time = 0.0f;
	float sinceLanding = -1.0f;                       // s, negative: still in the air
	std::vector<glm::quat> held;                      // of each part, relative to its parent: the posture it fell from

	// This frame.
	glm::quat chest = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);   // from the rest pose to the chest as it is
	glm::vec3 onto = glm::vec3(0.0f);                 // toward the ground it falls on
	float faceDown = 0.0f;                            // 1 on its face, -1 on its back
};
