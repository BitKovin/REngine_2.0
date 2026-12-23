#pragma once

#include "AnimModel.h"
#include "JointLimits.h"
#include "MetaDocument.h"

// What is wrong with a body, part by part, for the editor to mark.

namespace AnimStudio
{
	enum class MistakeKind
	{
		HeavierThanParent,   // more than 1.5 times as heavy as the part it hangs on
		SidesDiffer,         // sizes or limits of the two sides
		NoParent,            // a part that hangs on nothing although it is not the root
		OverlapAtRest,       // two boxes that collide with each other and overlap in the rest pose
		ClipBeyondLimit,     // a clip turns the joint farther than its limits allow
		UncoveredModel,      // vertices of a bone that no box is near
	};

	const char* MistakeKindName(MistakeKind kind);

	struct Mistake
	{
		std::string part;   // the bone of the part, or the uncovered bone
		MistakeKind kind = MistakeKind::NoParent;
		std::string message;
	};

	struct MistakeOptions
	{
		float massRatio = 1.5f;
		float sizeTolerance = 0.01f;        // metres
		float angleTolerance = 1.0f;        // degrees, limits of the two sides
		float overlapDepth = 0.01f;         // metres
		float beyondLimit = 10.0f;          // degrees
		float coverDistance = 0.05f;        // metres
		float uncoveredShare = 0.25f;       // of a bone's vertices
		bool checkClips = true;             // the slow one: every clip is sampled
		const std::vector<JointRange>* ranges = nullptr;   // what MeasureJointRanges gave, when it is known already
	};

	// The checks that need the model are left out without one; the sides are then compared by their numbers as written.
	std::vector<Mistake> FindMistakes(const std::vector<BodyPart>& parts, AnimModel* model, const MistakeOptions& options = {});
}
