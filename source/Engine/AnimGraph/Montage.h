#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../json.hpp"
#include "Notifies.h"
#include "Pose.h"

// Clips one after the other on a timeline, cut into sections that can loop, be jumped to and be played in any order. The game
// plays it in a slot of the graph by its name. Montages and the names of slots belong to the model, in its .skmm: every graph
// that runs on it or takes clips from it has them.
//
//   "slots": [ "Action", "Arms" ],
//   "montages": [ { "name": "sword_combo", "slot": "Action", "blendIn": 0.1, "blendOut": 0.25,
//     "clips": [ { "clip": "sword_draw" }, { "clip": "sword_attack_main", "from": 0.2, "to": 1.1, "rate": 1.2 } ],
//     "sections": [ { "name": "draw", "at": 0 }, { "name": "hold", "at": 0.6, "next": "hold" }, { "name": "release", "at": 1.0, "next": null } ],
//     "animationEvents": [ { "eventName": "whoosh", "time": 1.2 } ], "ranges": [ { "name": "damage", "start": 1.3, "end": 1.5 } ] } ]
//
// What the bone "root" does in its clips moves the character (AnimInstance::PullRootMotion); "rootMotion": false keeps it
// in place. An additive montage does not move it.
//
// Every clip begins where the one before it ends. A section reaches up to the next one; without "next" it goes on with that,
// null ends the montage. The events of the clips come as well, beside those of the montage.
class AnimMontage
{
public:

	struct Piece
	{
		std::string clipName;
		int clip = -1;
		float from = 0.0f, to = 0.0f;      // of the clip
		float rate = 1.0f;
		float start = 0.0f, end = 0.0f;    // on the timeline
	};

	struct Section
	{
		std::string name;
		float start = 0.0f, end = 0.0f;
		int next = -1;                     // -1: the montage ends
	};

	std::string name, slot;                // no slot: the first one of the graph
	std::vector<Piece> pieces;
	std::vector<Section> sections;         // there is always one, in the order of the timeline
	AnimMarks marks;                       // on the timeline, those of the clips as well
	float length = 0.0f;
	float blendIn = -1.0f, blendOut = -1.0f;   // below 0: what the slot says
	float speed = 1.0f;
	float change = 0.1f;                   // how long the motion takes over a cut: from one clip to the next, and to another section
	bool hold = false;                     // stays on the last frame until it is stopped
	bool isClip = false;                   // made of one clip by PlayClip
	bool rootMotion = true;                // the file says
	bool movesRoot = false;                // and one of its clips has a root that moves
	PoseKind kind = PoseKind::Whole;

	struct Mistake { std::string where, message; };    // "clips.0.clip"
	std::vector<Mistake> mistakes;

	static std::shared_ptr<const AnimMontage> Read(const nlohmann::json& file, const std::string& name, const AnimSkeleton& skeleton);
	static std::shared_ptr<const AnimMontage> OfClip(const AnimSkeleton& skeleton, int clip);

	int FindSection(std::string_view section) const;         // -1 = there is none
	int SectionAt(float time) const;
	int PieceAt(float time) const;                           // -1 = it has no clips
	float TimeIn(int piece, float time) const;               // of its clip
	bool GoesOn(int piece, int next) const;                  // the same clip without a cut
	std::vector<std::string> SectionNames() const;

private:

	void PutTogether(const AnimSkeleton& skeleton);
};
