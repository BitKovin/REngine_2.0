#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

#include "../AnimGraph/AnimInstance.h"
#include "../SkeletalMesh.hpp"

class Entity;

// The way a game animates a character without its graph. The preview shows it beside the graph's, fed the same values, and
// the self test compares the two. A game registers one for a graph; the tools know nothing of its code.

namespace AnimStudio
{
	class PreviewRival
	{
	public:

		virtual ~PreviewRival() = default;

		// One frame with the values of `values`.
		virtual AnimationPose Update(const AnimInstance& values, float deltaTime) = 0;

		virtual void Play(const std::string& slot, const std::string& clip, bool loop, float blendIn, float blendOut) = 0;
		virtual void Stop(const std::string& slot) = 0;
	};

	using MakeRival = std::function<std::unique_ptr<PreviewRival>(Entity* owner)>;

	// By the name of the graph's file, without its ending: "guard".
	inline std::map<std::string, MakeRival>& Rivals()
	{
		static std::map<std::string, MakeRival> rivals;
		return rivals;
	}

	// Null when the game has none for it.
	inline const MakeRival* RivalOf(const AnimGraphAsset& graph)
	{
		const auto found = Rivals().find(graph.name.substr(0, graph.name.find(".animgraph")));
		return found == Rivals().end() ? nullptr : &found->second;
	}
}
