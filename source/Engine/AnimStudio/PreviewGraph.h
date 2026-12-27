#pragma once

#include <deque>
#include <memory>
#include <string>

#include "../AnimGraph/AnimInstance.h"
#include "../SkeletalMesh.hpp"
#include "PreviewRival.h"

class Entity;

// The part of the preview that runs an anim graph: a character of the graph's class, fed by the app with the values a game
// would set, and beside it, when asked for, the character as the game animates it today.

namespace AnimStudio
{
	class PreviewGraph
	{
	public:

		// { "file": path } or { "content": the file as it is being edited, "folder": where it lies, "name": ... }. Throws
		// with what is wrong when nothing can be shown; mistakes in the graph are in the answer.
		void Read(const nlohmann::json& in, nlohmann::json& out);
		void Drop();

		bool IsRunning() const { return anim != nullptr; }
		const std::string& Model() const { return graph->skeleton->model; }

		void Set(const nlohmann::json& values);                 // { "speed": 2.5, ... }
		void Play(const nlohmann::json& in);                    // { "montage" or "clip", "slot", "section", "loop", "hold", "speed" }
		void Stop(const std::string& slot);

		// One montage to look at, begun again when it is over: { "montage", "alone": without the graph around it, "loop" }. With
		// "time" it goes there, "held" stays at that moment; "jump" and "goOn" name a section. Without a name it is let go.
		void Watch(const nlohmann::json& in);

		void Advance(float deltaTime);
		AnimationPose Pose();

		bool HasRival() const { return rival != nullptr; }
		bool SetRival(bool on, Entity* owner);                  // false when the game has no other way
		const AnimationPose& RivalPose() const { return rivalPose; }

		glm::vec3 Walked() const { return walked; }             // over the ground, since the start

		// What every node does. "select": the id of a node, and "field": an expression of it whose parts are wanted.
		void Now(const nlohmann::json& in, nlohmann::json& out) const;

	private:

		struct Watched
		{
			std::string montage;                               // empty = none
			bool alone = false, loops = true, held = false, ended = false;
			float time = 0.0f;                                 // where it is held
			float over = 0.0f;                                 // since it ended
			MontageHandle handle;
		};
		void PlayWatched(float from);
		void MakeAlone();
		AnimInstance& Shown() const { return alone ? *alone : *anim; }
		int SlotOf(const AnimMontage& montage) const;

		Watched watched;
		nlohmann::json content;                                // the graph as it was read, for the one that shows a montage alone
		std::unique_ptr<AnimInstance> alone;
		std::deque<nlohmann::json> came;                       // the last notifies
		int cameCount = 0;
		std::shared_ptr<const AnimGraphAsset> graph;
		std::unique_ptr<AnimInstance> anim;
		std::unique_ptr<PreviewRival> rival;
		AnimationPose rivalPose;
		std::string forward, right;                            // the variables the ground moves by; empty = it stands
		glm::vec3 walked = glm::vec3(0.0f);
		glm::vec3 velocity = glm::vec3(0.0f);
	};
}
