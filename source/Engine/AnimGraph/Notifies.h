#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../json.hpp"

// What an animation tells the game: a foot comes down, a blade starts to cut. A moment comes once; a range begins and ends,
// and its end always comes, also when the clip is cut off.
struct AnimNotify
{
	enum class Kind { Moment, Begin, End };

	std::string name;
	std::string data, data2, data3;    // the texts that go with it
	std::string from;                  // the clip, the montage or the state it belongs to
	float time = 0.0f;                 // where in it, seconds
	float weight = 1.0f;               // how much of it showed
	Kind kind = Kind::Moment;
	bool cut = false;                  // an end that came early: what it belongs to was left
};

// A notify where it lies: on a clip, or on the timeline of a montage.
struct AnimMark
{
	std::string name;
	std::string data, data2, data3;
	std::string from;
	float start = 0.0f, end = 0.0f;    // of a moment the same
	bool lasts = false;                // a range
};
using AnimMarks = std::vector<AnimMark>;

// "animationEvents" and "ranges", as a clip has them in the .skmm and a montage in its file. What lies past the end comes at it.
void ReadMarks(const nlohmann::json& from, const std::string& of, float length, AnimMarks& marks);

std::string OtherSideOf(const std::string& notify);   // footstep_l and footstep_r; the same when it has none

// Collects what the clips of one character went over in a frame, and knows which ranges are open. Nothing is lost in a long
// frame and nothing comes twice in short ones: every player says from where to where it went.
class AnimNotifies
{
public:

	struct Player
	{
		const void* who = nullptr;         // ranges are open for each one by itself
		const AnimMarks* marks = nullptr;
		float weight = 1.0f;
		bool mirrored = false;
	};

	// A stretch of time that was played, forwards or backwards.
	struct Way
	{
		float from = 0.0f, to = 0.0f;
		bool withFrom = false;             // it starts here: else that moment came with the frame before
		bool withTo = true;                // false: it jumps away just before
		float round = 0.0f;                // above 0: it goes on from the other end of this length. A range over all of it stays open
		float after = 0.0f, pace = 1.0f;   // seconds of the frame that were over, and how fast it plays
	};

	float Went(const Player& player, const Way& way);                      // the seconds of the frame that are over then
	void IsAt(const Player& player, float time, float after);              // every frame, last: its ranges there are open, no others
	void Left(const void* who, float after);                               // it begins anew or is over: its open ranges end
	void Send(const std::string& name, const std::string& from, float weight);
	void Ended(unsigned montage, float after);                             // comes after all that is told until then
	void EndAll();

	// What came since the last time, in order. `montage`: that one ended, and there is no notify.
	struct Told { AnimNotify notify; unsigned montage = 0; float after = 0.0f; };
	std::vector<Told> Take();                                              // the ranges of players that were not heard of end

	bool IsOpen(std::string_view range) const;                             // as it was at the last Take

private:

	struct Open { const void* who; AnimNotify notify; bool heard; };

	std::vector<Open> open;
	std::vector<Told> told;
	std::vector<std::string> names;    // of the open ones, as they were last told

	void Begin(const Player& player, const AnimMark& mark, float time, float after);
	void End(const Player& player, const AnimMark& mark, float time, float after);
	AnimNotify Make(const Player& player, const AnimMark& mark, float time) const;
};
