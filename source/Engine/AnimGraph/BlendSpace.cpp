#include "BlendSpace.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "../AnimStudio/FootContacts.h"
#include "../MathHelper.hpp"
#include "AnimExpression.h"
#include "AnimNode.h"
#include "Pose.h"

namespace
{
	constexpr float StandingBelow = 0.15f;     // m/s: a clip that is slower stands
	constexpr float OnePlace = 0.001f;         // of the field: points that are closer are in the same place
	constexpr float CountsAgain = 60.0f;       // rounds after which the phase begins anew; divisible by the rounds of any clip

	// To the right and forward, as MathHelper::GetRightVector and GetForwardVector have it without a rotation.
	glm::vec2 OnField(const glm::vec3& velocity)
	{
		return { glm::dot(velocity, MathHelper::GetRightVector(glm::vec3(0.0f))), glm::dot(velocity, MathHelper::GetForwardVector(glm::vec3(0.0f))) };
	}

	float Cross(const glm::vec2& a, const glm::vec2& b) { return a.x * b.y - a.y * b.x; }

	BlendSpace::Axis ReadAxis(const nlohmann::json& file, const char* where, std::vector<std::string>& mistakes)
	{
		BlendSpace::Axis axis;
		axis.name = file.value("name", std::string());
		axis.unit = file.value("unit", std::string());
		axis.min = file.value("min", axis.min);
		axis.max = file.value("max", axis.max);
		axis.smooth = std::max(0.0f, file.value("smooth", axis.smooth));
		axis.wrap = file.value("wrap", axis.wrap);
		if (axis.max - axis.min < 1e-4f)
		{
			mistakes.push_back(std::string("the ") + where + " axis has to end above its beginning");
			axis.max = axis.min + 1.0f;
		}
		return axis;
	}

	float Wrap(float value, float round)
	{
		const float rest = std::fmod(value, round);
		return rest < 0.0f ? rest + round : rest;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// ClipSteps

float ClipSteps::PhaseAt(float time, float length) const
{
	const int count = static_cast<int>(landings.size());
	const int feet = count / std::max(1, rounds);

	for (int i = 0; i < count; ++i)
	{
		const float from = landings[i].time;
		const float gap = Wrap(landings[(i + 1) % count].time - from, length);
		const float after = Wrap(time - from, length);
		if (after < gap || i == count - 1) return (i + (gap > 0.0f ? std::min(1.0f, after / gap) : 0.0f)) / feet;
	}
	return 0.0f;
}

float ClipSteps::TimeAt(float phase, float length) const
{
	const int count = static_cast<int>(landings.size());
	if (count == 0) return 0.0f;

	const float place = Wrap(phase, static_cast<float>(rounds)) * (count / std::max(1, rounds));
	const int i = std::min(count - 1, static_cast<int>(place));
	const float gap = Wrap(landings[(i + 1) % count].time - landings[i].time, length);
	return Wrap(landings[i].time + gap * (place - i), length);
}

namespace
{
	std::vector<int> FeetOf(const AnimSkeleton& skeleton)
	{
		std::vector<int> feet;
		for (int i = 0; i < skeleton.BoneCount(); ++i)
			if (AnimStudio::RoleOfBone(skeleton.names[i]) == AnimStudio::BoneRole::Foot) feet.push_back(i);
		return feet;
	}

	// From the hip to the foot.
	float LegOf(const AnimSkeleton& skeleton, int foot)
	{
		const int knee = skeleton.parents[foot];
		return glm::length(skeleton.rest[foot].position) + (knee >= 0 ? glm::length(skeleton.rest[knee].position) : 0.0f);
	}

	void StartWithFoot(ClipSteps& steps, int foot)
	{
		const auto first = std::find_if(steps.landings.begin(), steps.landings.end(), [foot](const auto& landing) { return landing.foot == foot; });
		std::rotate(steps.landings.begin(), first, steps.landings.end());
	}

	// Where the feet land belongs to the clip, so it is measured on the model it was made for: on legs of another length the
	// feet end above or below the ground. Shorter legs take shorter steps.
	ClipSteps StepsOfOther(const AnimSkeleton& skeleton, const AnimClip& clip)
	{
		const AnimSkeleton& other = *clip.fit->of;
		ClipSteps steps = FindSteps(other, clip.there);
		const std::vector<int> here = FeetOf(skeleton), there = FeetOf(other);
		if (here.empty() || there.empty()) return ClipSteps();

		if (const float leg = LegOf(other, there[0]); leg > 1e-4f) steps.velocity *= LegOf(skeleton, here[0]) / leg;

		// The feet by the numbers they have here.
		std::vector<int> numbers;
		for (const int foot : there)
			numbers.push_back(static_cast<int>(std::find_if(here.begin(), here.end(), [&](int bone) { return skeleton.names[bone] == other.names[foot]; }) - here.begin()));
		for (ClipSteps::Landing& landing : steps.landings) landing.foot = numbers[landing.foot];
		StartWithFoot(steps, 0);
		return steps;
	}
}

ClipSteps FindSteps(const AnimSkeleton& skeleton, int clip)
{
	ClipSteps steps;
	const AnimClip& source = skeleton.clips[clip];
	if (source.length <= 0.0f) return steps;
	if (source.fit) return StepsOfOther(skeleton, source);

	const std::vector<int> bones = FeetOf(skeleton);
	std::vector<AnimStudio::FootPath> feet;
	for (const int bone : bones) feet.push_back({ skeleton.names[bone] });
	if (feet.empty()) return steps;

	const AnimStudio::FootContactOptions options;
	const int root = skeleton.FindBone("root");
	const int count = std::max(2, static_cast<int>(std::ceil(source.length * options.samplesPerSecond)));

	for (int i = 0; i < count; ++i)
	{
		const Pose pose = skeleton.Sample(clip, source.length / count * i, false);
		const glm::vec3 centre = root >= 0 ? pose.GetModel(root).position : glm::vec3(0.0f);
		for (size_t f = 0; f < feet.size(); ++f)
		{
			const glm::vec3 position = pose.GetModel(bones[f]).position;
			feet[f].places.push_back(position - centre);
			feet[f].heights.push_back(position.y);
		}
	}

	const AnimStudio::ClipFeet found = AnimStudio::FindFootContacts(feet, source.length, options);
	steps.velocity = OnField(found.ownVelocity);
	if (glm::length(steps.velocity) < StandingBelow) return steps;

	// Contacts that were set by hand are in the .skmm and win.
	const auto byHand = skeleton.contacts.find(source.name);
	const std::vector<FootContact>& contacts = byHand != skeleton.contacts.end() ? byHand->second : found.contacts;

	for (const FootContact& contact : contacts)
		for (size_t f = 0; f < feet.size(); ++f)
			if (feet[f].name == contact.foot) steps.landings.push_back({ static_cast<int>(f), contact.start });

	std::sort(steps.landings.begin(), steps.landings.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
	StartWithFoot(steps, 0);

	// It walks in step with others when its feet land in turn.
	bool inTurn = steps.landings.empty() == false && steps.landings.size() % feet.size() == 0;
	for (size_t i = 0; i < steps.landings.size(); ++i)
		inTurn = inTurn && steps.landings[i].foot == static_cast<int>(i % feet.size());

	if (inTurn) steps.rounds = static_cast<int>(steps.landings.size() / feet.size());
	else steps.landings.clear();
	return steps;
}

// ---------------------------------------------------------------------------------------------------------------------
// BlendSpace

std::shared_ptr<const BlendSpace> BlendSpace::Read(const nlohmann::json& file, const std::string& name, const AnimSkeleton& skeleton)
{
	auto space = std::make_shared<BlendSpace>();
	space->name = name;
	space->axes[0] = ReadAxis(file.value("x", nlohmann::json::object()), "horizontal", space->mistakes);
	if (file.contains("y"))
	{
		space->axisCount = 2;
		space->axes[1] = ReadAxis(file.value("y", nlohmann::json::object()), "vertical", space->mistakes);
	}
	space->faster = file.value("past", std::string("Hold")) == "Faster";
	space->fastest = std::max(1.0f, file.value("fastest", space->fastest));
	space->steps = file.value("steps", space->steps);

	std::vector<std::string> clipNames;
	for (const AnimClip& clip : skeleton.clips) clipNames.push_back(clip.name);

	for (const nlohmann::json& entry : file.value("points", nlohmann::json::array()))
	{
		Point point;
		point.clipName = entry.value("clip", std::string());
		point.rate = std::max(0.01f, entry.value("rate", 1.0f));
		point.clip = skeleton.FindClip(point.clipName);

		if (point.clip < 0)
			space->mistakes.push_back("no clip \"" + point.clipName + "\"" + DidYouMean(point.clipName, clipNames));
		else
		{
			const PoseKind kind = skeleton.clips[point.clip].kind;
			const auto first = std::find_if(space->points.begin(), space->points.end(), [](const Point& other) { return other.clip >= 0; });
			if (first == space->points.end()) space->kind = kind;
			else if (kind != space->kind)
				space->mistakes.push_back("\"" + first->clipName + "\" and \"" + point.clipName + "\" do not go together: " + (kind == PoseKind::Whole || space->kind == PoseKind::Whole ? "only one of them is additive" : "they are additive in different spaces"));

			if (kind == PoseKind::Whole) point.steps = FindSteps(skeleton, point.clip);
			point.length = skeleton.clips[point.clip].length;
		}

		if (entry.contains("at") && entry["at"].is_array() && entry["at"].size() == 2 && entry["at"][0].is_number() && entry["at"][1].is_number())
			point.at = glm::vec2(entry["at"][0].get<float>(), entry["at"][1].get<float>());
		else space->mistakes.push_back("\"" + point.clipName + "\" has no place");

		for (const Point& other : space->points)
			if (point.clip >= 0 && other.clip >= 0 && glm::distance(space->Scaled(other.at), space->Scaled(point.at)) < OnePlace)
				space->mistakes.push_back("\"" + other.clipName + "\" and \"" + point.clipName + "\" are in the same place");

		space->points.push_back(std::move(point));
	}

	if (space->points.empty()) space->mistakes.push_back("it has no clips");
	space->Connect();
	return space;
}

glm::vec2 BlendSpace::Held(const glm::vec2& asked) const
{
	glm::vec2 held = glm::vec2(0.0f);
	for (int i = 0; i < axisCount; ++i)
	{
		const Axis& axis = axes[i];
		held[i] = axis.wrap ? axis.min + Wrap(asked[i] - axis.min, axis.max - axis.min) : std::clamp(asked[i], axis.min, axis.max);
	}
	return held;
}

glm::vec2 BlendSpace::Scaled(const glm::vec2& at) const
{
	return { at.x / (axes[0].max - axes[0].min), axisCount > 1 ? at.y / (axes[1].max - axes[1].min) : 0.0f };
}

// Triangles between the points, so that no point is in the circle round another triangle: that makes them as little stretched as
// possible (Delaunay, by adding one point after the other).
void BlendSpace::Connect()
{
	std::vector<int> used;
	for (int i = 0; i < static_cast<int>(points.size()); ++i)
		if (points[i].clip >= 0 && std::none_of(used.begin(), used.end(), [&](int other) { return glm::distance(Scaled(points[i].at), Scaled(points[other].at)) < OnePlace; }))
			used.push_back(i);
	if (used.size() < 2) return;

	// All on one line: from one to the next.
	glm::vec2 way = glm::vec2(0.0f);
	for (int i : used) if (const glm::vec2 to = Scaled(points[i].at) - Scaled(points[used[0]].at); glm::length(to) > glm::length(way)) way = to;
	way = glm::normalize(way);
	if (std::all_of(used.begin(), used.end(), [&](int i) { return std::abs(Cross(way, Scaled(points[i].at) - Scaled(points[used[0]].at))) < OnePlace; }))
	{
		std::sort(used.begin(), used.end(), [&](int a, int b) { return glm::dot(way, Scaled(points[a].at)) < glm::dot(way, Scaled(points[b].at)); });
		for (size_t i = 1; i < used.size(); ++i) lines.push_back({ used[i - 1], used[i] });
		return;
	}

	// Points on a grid have several ways to be connected; moved by next to nothing they have one.
	std::vector<glm::dvec2> places;
	for (int i : used)
	{
		const glm::vec2 at = Scaled(points[i].at);
		const double number = static_cast<double>(places.size()) + 1.0;
		places.push_back(glm::dvec2(at) + 1e-5 * glm::dvec2(std::sin(number * 12.9898), std::sin(number * 78.233)));
	}
	const int count = static_cast<int>(places.size());
	places.push_back({ -1e4, -1e4 });
	places.push_back({ 1e4, -1e4 });
	places.push_back({ 0.0, 1e4 });

	const auto isInCircle = [&places](const std::array<int, 3>& triangle, const glm::dvec2& at)
	{
		const glm::dvec2 a = places[triangle[0]] - at, b = places[triangle[1]] - at, c = places[triangle[2]] - at;
		return glm::dot(a, a) * (b.x * c.y - c.x * b.y) - glm::dot(b, b) * (a.x * c.y - c.x * a.y) + glm::dot(c, c) * (a.x * b.y - b.x * a.y) > 0.0;
	};

	std::vector<std::array<int, 3>> found = { { count, count + 1, count + 2 } };          // the other way round than a clock, all of them
	for (int i = 0; i < count; ++i)
	{
		std::vector<std::array<int, 2>> edges;
		std::erase_if(found, [&](const std::array<int, 3>& triangle)
		{
			if (isInCircle(triangle, places[i]) == false) return false;
			for (int k = 0; k < 3; ++k)
			{
				const std::array<int, 2> edge = { triangle[k], triangle[(k + 1) % 3] };
				const auto twin = std::find(edges.begin(), edges.end(), std::array<int, 2>{ edge[1], edge[0] });
				if (twin != edges.end()) edges.erase(twin); else edges.push_back(edge);
			}
			return true;
		});
		for (const auto& edge : edges) found.push_back({ edge[0], edge[1], i });
	}

	for (const auto& triangle : found)
	{
		if (std::max({ triangle[0], triangle[1], triangle[2] }) >= count) continue;
		const std::array<int, 3> of = { used[triangle[0]], used[triangle[1]], used[triangle[2]] };
		const glm::vec2 a = Scaled(points[of[0]].at), b = Scaled(points[of[1]].at), c = Scaled(points[of[2]].at);
		if (Cross(b - a, c - a) > 1e-5f) triangles.push_back(of);
	}
}

void BlendSpace::NearestOnLine(int a, int b, const glm::vec2& at, Found& found) const
{
	const glm::vec2 from = Scaled(points[a].at), way = Scaled(points[b].at) - from;
	const float part = std::clamp(glm::dot(at - from, way) / std::max(1e-12f, glm::dot(way, way)), 0.0f, 1.0f);
	const glm::vec2 on = from + way * part;
	if (const float away = glm::distance(at, on); away < found.away) found = { away, on, { a, b, -1 }, { 1.0f - part, part, 0.0f } };
}

BlendSpace::Found BlendSpace::Nearest(const glm::vec2& at) const
{
	Found found;
	for (const auto& triangle : triangles)
	{
		const glm::vec2 a = Scaled(points[triangle[0]].at), b = Scaled(points[triangle[1]].at), c = Scaled(points[triangle[2]].at);
		const float all = Cross(b - a, c - a), second = Cross(at - a, c - a) / all, third = Cross(b - a, at - a) / all, first = 1.0f - second - third;
		if (first >= 0.0f && second >= 0.0f && third >= 0.0f) return { 0.0f, at, { triangle[0], triangle[1], triangle[2] }, { first, second, third } };
		for (int k = 0; k < 3; ++k) NearestOnLine(triangle[k], triangle[(k + 1) % 3], at, found);
	}
	for (const auto& line : lines) NearestOnLine(line[0], line[1], at, found);

	// Only one place has clips.
	if (triangles.empty() && lines.empty())
		for (int i = 0; i < static_cast<int>(points.size()) && found.points[0] < 0; ++i)
			if (points[i].clip >= 0) found = { 0.0f, Scaled(points[i].at), { i, -1, -1 }, { 1.0f, 0.0f, 0.0f } };
	return found;
}

float BlendSpace::Edge(const glm::vec2& at) const
{
	if (Nearest(glm::vec2(0.0f)).away > OnePlace) return 0.0f;

	float farthest = 0.0f;
	const auto cross = [&](int a, int b)
	{
		const glm::vec2 from = Scaled(points[a].at), way = Scaled(points[b].at) - from;
		const float flat = Cross(at, way);
		if (std::abs(flat) < 1e-9f)
		{
			// The line goes the same way as the edge: as far as its ends.
			for (const glm::vec2& end : { from, from + way })
				if (std::abs(Cross(at, end)) < 1e-6f) farthest = std::max(farthest, glm::dot(end, at) / glm::dot(at, at));
			return;
		}
		const float along = Cross(from, way) / flat, part = Cross(from, at) / flat;
		if (part >= -1e-4f && part <= 1.0f + 1e-4f) farthest = std::max(farthest, along);
	};
	for (const auto& triangle : triangles) for (int k = 0; k < 3; ++k) cross(triangle[k], triangle[(k + 1) % 3]);
	for (const auto& line : lines) cross(line[0], line[1]);
	return farthest;
}

BlendSpace::Mix BlendSpace::MixAt(const glm::vec2& place) const
{
	Mix mix;
	mix.weights.assign(points.size(), 0.0f);

	const glm::vec2 at = Scaled(place);
	Found found = Nearest(at);
	if (faster && found.away > 1e-5f)
		if (const float edge = Edge(at); edge > 0.01f && edge < 1.0f)
		{
			found = Nearest(at * edge);
			mix.past = std::min(1.0f / edge, fastest);
		}

	for (int i = 0; i < 3; ++i) if (found.points[i] >= 0) mix.weights[found.points[i]] += found.shares[i];
	return mix;
}

// ---------------------------------------------------------------------------------------------------------------------
// BlendSpacePlayer

void BlendSpacePlayer::Update(const BlendSpace& space, const glm::vec2& asked, float rate, float deltaTime)
{
	const glm::vec2 held = space.Held(asked);
	for (int i = 0; i < 2; ++i)
	{
		const BlendSpace::Axis& axis = space.axes[i];
		if (started == false || axis.smooth <= 0.0f || i >= space.axisCount) { place[i] = held[i]; continue; }

		const float round = axis.max - axis.min;
		float way = held[i] - place[i];
		if (axis.wrap) way = Wrap(way + round / 2.0f, round) - round / 2.0f;       // the shorter way round
		place[i] += Anim::Follow(0.0f, way, axis.smooth, deltaTime);
	}
	place = space.Held(place);

	BlendSpace::Mix mix = space.MixAt(place);
	weights = std::move(mix.weights);
	playback = mix.past * rate;

	int leader = -1;
	float round = 0.0f, walking = 0.0f, length = 0.0f, others = 0.0f;
	for (size_t i = 0; i < weights.size(); ++i)
	{
		const BlendSpace::Point& point = space.points[i];
		if (weights[i] <= 0.0f) continue;
		if (space.HasSteps(static_cast<int>(i)) == false)
		{
			length += weights[i] * point.length / point.rate;
			others += weights[i];
			continue;
		}
		if (leader < 0 || weights[i] > weights[leader]) leader = static_cast<int>(i);
		round += weights[i] * point.length / point.steps.rounds / point.rate;
		walking += weights[i];
	}

	const int heaviest = Heaviest();
	started = true;
	from = to = heaviest >= 0 ? TimeOf(space, heaviest) : 0.0f;

	if (leader >= 0)
	{
		// The heaviest clip goes at its own pace between two landings; the others are taken along.
		const BlendSpace::Point& point = space.points[leader];
		const float own = point.length / point.steps.rounds;
		const float now = point.steps.TimeAt(phase, point.length);
		const float then = now + deltaTime * playback * own / (round / walking);
		const float went = point.steps.PhaseAt(Wrap(then, point.length), point.length) - point.steps.PhaseAt(now, point.length);
		if (heaviest == leader) to = then;
		phase = Wrap(phase + (playback >= 0.0f ? Wrap(went, static_cast<float>(point.steps.rounds)) : -Wrap(-went, static_cast<float>(point.steps.rounds))), CountsAgain);
	}

	// All others are at the same share of their length.
	if (length > 1e-4f)
	{
		const float went = deltaTime * playback * others / length;
		if (heaviest >= 0 && heaviest != leader && space.HasSteps(heaviest) == false) to = from + went * space.points[heaviest].length;
		share = Wrap(share + went, 1.0f);
	}
}

void BlendSpacePlayer::GoTo(const BlendSpace& space, float to)
{
	// The very end is the last frame, not the first one again.
	share = to >= 1.0f ? 0.99999f : std::max(0.0f, to);
	if (const int leader = Heaviest(); leader >= 0 && space.HasSteps(leader)) phase = space.points[leader].steps.PhaseAt(share * space.points[leader].length, space.points[leader].length);
}

float BlendSpacePlayer::TimeOf(const BlendSpace& space, int point) const
{
	const BlendSpace::Point& at = space.points[point];
	return space.HasSteps(point) ? at.steps.TimeAt(phase, at.length) : share * at.length;
}

void to_json(nlohmann::json& saved, const BlendSpacePlayer& player)
{
	saved = { { "started", player.started }, { "x", player.place.x }, { "y", player.place.y }, { "phase", player.phase }, { "share", player.share } };
}

void from_json(const nlohmann::json& saved, BlendSpacePlayer& player)
{
	const auto number = [&saved](const char* name)
	{
		const auto found = saved.find(name);
		return found != saved.end() && found->is_number() ? found->get<float>() : 0.0f;
	};

	player = BlendSpacePlayer();
	player.started = saved.contains("started") && saved["started"] == true;
	player.place = glm::vec2(number("x"), number("y"));
	player.phase = number("phase");
	player.share = number("share");
}

int BlendSpacePlayer::Heaviest() const
{
	return weights.empty() ? -1 : static_cast<int>(std::max_element(weights.begin(), weights.end()) - weights.begin());
}

Pose BlendSpacePlayer::Evaluate(const BlendSpace& space, const AnimSkeleton& skeleton) const
{
	Pose result;
	float done = 0.0f;

	for (size_t i = 0; i < weights.size() && i < space.points.size(); ++i)
	{
		if (weights[i] < 0.001f) continue;
		Pose pose = skeleton.Play(space.points[i].clip, TimeOf(space, static_cast<int>(i)), true);
		done += weights[i];
		result = result.Empty() ? std::move(pose) : Anim::Blend(std::move(result), pose, weights[i] / done);
	}

	return result.Empty() == false ? result : space.kind == PoseKind::Whole ? skeleton.RestPose() : skeleton.NoDifference(space.kind);
}
