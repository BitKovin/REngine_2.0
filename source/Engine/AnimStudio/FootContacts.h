#pragma once

#include <map>

#include "AnimModel.h"
#include "ClipData.h"

// Foot contacts of a clip, found from the model: a foot is on the ground while it is within `height` of the lowest it
// gets in that clip.

namespace AnimStudio
{
	struct ClipFeet
	{
		std::vector<FootContact> contacts;
		std::map<std::string, float> downShare;   // per foot: the share of the clip it is on the ground
		float ownSpeed = 0.0f;                    // metres per second the feet move at while they are on the ground
		glm::vec3 ownVelocity = glm::vec3(0.0f);  // where the character walks, in the model's axes
	};

	// One foot over a clip, sampled at even steps.
	struct FootPath
	{
		std::string name;
		std::vector<glm::vec3> places;            // relative to the root bone
		std::vector<float> heights;
	};

	struct FootContactOptions
	{
		float height = 0.03f;
		float samplesPerSecond = 120.0f;
		float shortest = 0.05f;   // seconds: a foot that is up or down for less than this did not take a step
		bool looping = true;   // a contact may go over the end of the clip
	};

	ClipFeet FindFootContacts(const std::vector<FootPath>& feet, float duration, const FootContactOptions& options = {});

	// The bones named as feet. A model without any gives no contacts.
	ClipFeet FindFootContacts(AnimModel& model, const std::string& clip, const FootContactOptions& options = {});
}
