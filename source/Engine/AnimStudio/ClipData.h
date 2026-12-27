#pragma once

#include <string>
#include <vector>

#include "../json.hpp"

// What a clip carries in a .skmm beside its events: event ranges, float curves and foot contacts. All of it is optional.
// Times are seconds from the start of the clip, the same as AnimationEvent::time.

// An event that lasts: the three texts are the ones an event has.
struct ClipRange
{
	std::string name = "";
	float start = 0.0f;
	float end = 0.0f;
	std::string userData1 = "";
	std::string userData2 = "";
	std::string userData3 = "";

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ClipRange, name, start, end, userData1, userData2, userData3)
};

// How a curve goes from a key to the next one. Smooth eases out of the first key and into the second, and never
// leaves the values between them.
enum class CurveMode { Linear, Step, Smooth };

struct CurveKey
{
	float time = 0.0f;
	float value = 0.0f;
	CurveMode mode = CurveMode::Linear;

	// Written out by hand: a global to_json for the enum would clash with nlohmann's own where a file imports its namespace.
	friend void to_json(nlohmann::json& j, const CurveKey& key)
	{
		const char* mode = key.mode == CurveMode::Step ? "step" : key.mode == CurveMode::Smooth ? "smooth" : "linear";

		j = { { "time", key.time }, { "value", key.value }, { "mode", mode } };
	}

	friend void from_json(const nlohmann::json& j, CurveKey& key)
	{
		key.time = j.value("time", 0.0f);
		key.value = j.value("value", 0.0f);

		const std::string mode = j.value("mode", std::string("linear"));
		key.mode = mode == "step" ? CurveMode::Step : mode == "smooth" ? CurveMode::Smooth : CurveMode::Linear;
	}
};

// Keys are kept in the order of their times.
struct FloatCurve
{
	std::string name = "";
	std::vector<CurveKey> keys;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(FloatCurve, name, keys)
};

// A foot is on the ground from start to end. An end before the start means the contact goes over the end of a looping
// clip and on from its beginning.
struct FootContact
{
	std::string foot = "";
	float start = 0.0f;
	float end = 0.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(FootContact, foot, start, end)
};

// An additive clip holds only how far it is from a base: a breath, a recoil, a lean that is added to any other pose. The
// clip itself stays as it was made; the anim graph takes the base off when it plays it.
struct ClipAdditive
{
	std::string space = "";      // "Local": turns are counted from the parent bone. "Mesh": from the character. Empty: not additive
	std::string base = "OwnFrame";   // OwnFrame, OtherFrame: a frame of this clip or of another one; OtherClip: another clip, in step with it; RestPose
	std::string clip = "";       // the other one
	float time = 0.0f;           // of the frame, seconds

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ClipAdditive, space, base, clip, time)
};

// The value of a curve at a time. Before the first key and after the last one it holds that key; no keys give 0.
float SampleCurve(const FloatCurve& curve, float time);

bool IsInContact(const FootContact& contact, float time);
