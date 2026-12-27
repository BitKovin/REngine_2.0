#pragma once

// A body that goes over something it ran into (BODY_REACTION_DESIGN.md, 5.9). It turns about the edge it hit: the trunk goes
// over and down on the far side, the hips come up and the legs follow. Only what is still on the near side is helped, along
// the arc about the edge; what is past it just falls.

#include <vector>

#include "../SkeletalMesh.hpp"
#include "BodyReactionTypes.h"

class Topple
{
public:
	// The rig and tuning are the owner's and must outlive this.
	Topple(SkeletalMesh* mesh, const BodyReactionRig& rig, const BodyReactionTuning& tuning) : mesh(mesh), rig(rig), tuning(tuning) {}

	void Begin(const FallRequest& request);   // the mesh has just become a ragdoll; the obstacle may still be a bit ahead
	void Update(float dt);
	void End();

	bool Active() const { return active; }

private:
	struct Part
	{
		Body* body;
		float past;    // m beyond the edge, across it
		float above;   // m over it
	};
	bool Read(const hashed_string& bone, Part& part) const;   // false: a severed part
	void MakeSlippery();

	SkeletalMesh* mesh;
	const BodyReactionRig& rig;
	const BodyReactionTuning& tuning;

	bool active = false;
	bool touching = false;              // it has reached the edge
	float time = 0.0f;                  // s since it began, then since it touches
	FallRequest fall;
	float turnSpeed = 0.0f;             // rad/s about the edge
	float slideSpeed = 0.0f;            // m/s across the top
	std::vector<float> usualFriction;   // of each body while they have the low one, else empty
};
