#pragma once

#include "AnimModel.h"
#include "MetaDocument.h"

// Making and changing the body of a model: the boxes, joints and masses kept as HitboxData. Plain functions on data,
// for the editor and for tools.

namespace AnimStudio
{
	constexpr float MinPartSide = 0.01f;   // metres; the physics rounds the edges of a thin box less, so hands and feet may be thin

	struct BodyOptions
	{
		float totalMass = 75.0f;       // kilograms, a human
		float minSize = 0.101f;        // no box it makes is thinner, a person can make it so
		float outlierShare = 0.01f;    // share of the vertices a fitted box may leave out on each side of each axis
	};

	// A complete body from the model: a part for every main bone, small bones merged into their parent, weapons left
	// out, both sides alike. When a body is built again, the parts of the old one hand their damage multiplier and
	// unknown fields to the new part of the same bone; every other part gets the multiplier 1.
	std::vector<BodyPart> BuildBody(const AnimModel& model, const BodyOptions& options = {}, const std::vector<BodyPart>& previous = {});

	// Puts the box of one part around its vertices again. False when it has none or the model lacks the bone.
	bool FitPart(const AnimModel& model, std::vector<BodyPart>& parts, size_t index, const BodyOptions& options = {});

	// Makes the joint of a part a hinge, a ball or a stiff one, with the axes and limits such a joint starts with.
	bool SetPartKind(const AnimModel& model, std::vector<BodyPart>& parts, size_t index, JointKind kind);

	// A part on a bone that has none, fitted to the model and hung on the next part above. False when it has one already.
	bool AddPart(const AnimModel& model, std::vector<BodyPart>& parts, const std::string& boneName, const BodyOptions& options = {});

	// Takes a part away. What hung on it hangs on its parent.
	bool RemovePart(std::vector<BodyPart>& parts, const std::string& boneName);

	// Gives the other side the box, limits, mass, damage multiplier and kind of this part, mirrored in model space.
	// False when the part has no other side.
	bool MirrorPart(const AnimModel& model, std::vector<BodyPart>& parts, const std::string& boneName);

	// The body of one model for another with the same bone names. Parts whose bone the target lacks are dropped and
	// listed; their children hang on the next part above.
	std::vector<BodyPart> CopyBody(const std::vector<BodyPart>& parts, const AnimModel& target, std::vector<std::string>* dropped = nullptr);

	int FindPart(const std::vector<BodyPart>& parts, const std::string& boneName);   // -1 when missing

	// For every bone of the model the part it belongs to: its own, else that of the nearest bone above, else -1.
	std::vector<int> PartsOfBones(const AnimModel& model, const std::vector<BodyPart>& parts);

	// A part's box in model space with the model in its rest pose.
	struct PartBox
	{
		glm::vec3 centre = glm::vec3(0.0f);
		glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 size = glm::vec3(0.0f);
	};

	bool GetPartBox(const AnimModel& model, const BodyPart& part, PartBox& out);

	// The same box on the other side of the body.
	PartBox MirrorBox(const AnimModel& model, const PartBox& box);

	// Distance from a point to a box, 0 inside.
	float DistanceToBox(const PartBox& box, const glm::vec3& point);
}
