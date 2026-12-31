#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "../glm.h"
#include "../json.hpp"
#include "AnimValue.h"
#include "Pose.h"


// How the feet of a clip meet the ground, for clips that walk together.
struct ClipSteps
{
	struct Landing { int foot = 0; float time = 0.0f; };

	std::vector<Landing> landings;             // in the order of the clip, as many for each foot
	int rounds = 0;                            // how often every foot lands in the clip; 0 = it does not walk
	glm::vec2 velocity = glm::vec2(0.0f);      // the walk it shows: to the right and forward, m/s

	// The place in the steps: 0 when the first foot lands, 1 when it lands again. Every round counts on.
	float PhaseAt(float time, float length) const;
	float TimeAt(float phase, float length) const;
};

ClipSteps FindSteps(const AnimSkeleton& skeleton, int clip);

// Clips on a field of one or two values, mixed by where a point is on it. What the values are is up to whoever makes it: speeds,
// angles, how tired somebody is. *.blendspace.json:
//
//   { "x": { "name": "Lean", "min": -1, "max": 1, "smooth": 0.2 },
//     "y": { "name": "Speed", "unit": "m/s", "min": 0, "max": 6 },
//     "points": [ { "clip": "idle", "at": [0, 0] }, { "clip": "run", "at": [0, 3.5], "rate": 1 } ] }
//
// Without "y" the clips are on a line. Between them the field is made of triangles: a point in one of them mixes its three clips.
class BlendSpace
{
public:

	struct Axis
	{
		std::string name, unit;
		float min = 0.0f, max = 1.0f;     // what is asked for is held in here
		float smooth = 0.0f;              // how fast the point follows, seconds
		bool wrap = false;                // the end is the beginning, like an angle
	};

	struct Point
	{
		std::string clipName;
		int clip = -1;
		glm::vec2 at = glm::vec2(0.0f);
		float rate = 1.0f;
		ClipSteps steps;
		float length = 0.0f;
	};

	// The mix for a place on the field.
	struct Mix
	{
		std::vector<float> weights;       // of every point
		float past = 1.0f;                // how many times farther out than the outermost clips the place is
	};

	std::string name;
	Axis axes[2];                         // across and up
	int axisCount = 1;
	bool faster = false;                  // past the outermost clips: plays them faster, by as much as the place is farther out
	float fastest = 1.6f;                 // but never more than this
	bool steps = true;                    // clips with steps keep step with each other; all others go by their length
	std::vector<Point> points;
	PoseKind kind = PoseKind::Whole;      // of its clips: with additive ones it is an aim offset, a lean, a recoil
	std::vector<std::array<int, 3>> triangles;
	std::vector<std::array<int, 2>> lines;                   // when the points are on one line there are no triangles

	std::vector<std::string> mistakes;

	static std::shared_ptr<const BlendSpace> Read(const nlohmann::json& file, const std::string& name, const AnimSkeleton& skeleton);

	glm::vec2 Held(const glm::vec2& asked) const;            // inside of the axes
	Mix MixAt(const glm::vec2& place) const;
	bool HasSteps(int point) const { return steps && points[point].steps.rounds > 0; }

private:

	struct Found { float away = 1e30f; glm::vec2 on = glm::vec2(0.0f); int points[3] = { -1, -1, -1 }; float shares[3] = {}; };

	glm::vec2 Scaled(const glm::vec2& at) const;             // so that both axes count the same
	void Connect();
	void NearestOnLine(int a, int b, const glm::vec2& at, Found& found) const;
	Found Nearest(const glm::vec2& at) const;
	float Edge(const glm::vec2& at) const;                   // the share of the way from zero to there that has clips; 0 = zero is outside
};

// Plays a blend space: which place is asked for, and where in the walk it is. The state of the node that owns it.
struct BlendSpacePlayer
{
	bool started = false;
	glm::vec2 place = glm::vec2(0.0f);     // follows what is asked for
	float phase = 0.0f;                    // in the steps; counts the rounds
	float share = 0.0f;                    // of their length, of the clips without steps
	float playback = 1.0f;
	std::vector<float> weights;
	float from = 0.0f, to = 0.0f;          // where its heaviest clip went in the last update; past its end when it goes round

	void Update(const BlendSpace& space, const glm::vec2& asked, float rate, float deltaTime);
	void GoTo(const BlendSpace& space, float share);   // of one round, instead of playing
	Pose Evaluate(const BlendSpace& space, const AnimSkeleton& skeleton) const;

	int Heaviest() const;
	float TimeOf(const BlendSpace& space, int point) const;

	// Where it is on the field and in the steps. The rest is worked out again with the next update. (Friends, as functions of
	// these names beside the struct get in the way of the macros of json.hpp.)
	friend void to_json(nlohmann::json& saved, const BlendSpacePlayer& player);
	friend void from_json(const nlohmann::json& saved, BlendSpacePlayer& player);
};
