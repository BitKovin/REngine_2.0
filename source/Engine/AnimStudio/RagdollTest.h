#pragma once

#include "AnimModel.h"
#include "MetaDocument.h"

// Drops a body as a limp ragdoll on a flat floor and measures what it does. The bodies and joints are made as
// SkeletalMesh::CreateHitboxes and StartRagdoll make them, except that the mass can be chosen. It steps the physics
// world itself, so it is for tools and checks, not for use during play.

namespace AnimStudio
{
	struct RagdollOptions
	{
		float seconds = 5.0f;
		float stepSeconds = 1.0f / 60.0f;
		float fixedMass = 0.0f;       // every part weighs this much; 0 = the mass of the part
		float dropHeight = 0.3f;      // of the lowest point above the floor
		float tilt = 10.0f;           // degrees, so that a body standing up falls over
	};

	struct RagdollResult
	{
		bool ran = false;
		bool finite = true;
		float separation = 0.0f;      // the farthest a joint came apart, metres
		std::string worstJoint;       // the part whose joint that was
		float worstTime = 0.0f;       // and when, seconds
		float finalSeparation = 0.0f; // the farthest any joint is apart at the end
		float finalSpeed = 0.0f;      // the fastest part at the end, m/s
		float finalSpin = 0.0f;       // rad/s
		float restTime = -1.0f;       // seconds after which every part stayed still to the end; -1 = never
		float lowest = 0.0f;          // the lowest body origin at the end, above the floor
	};

	RagdollResult RunRagdollTest(const AnimModel& model, const std::vector<BodyPart>& parts, const RagdollOptions& options = {});
}
