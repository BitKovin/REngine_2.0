#include "Notifies.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

#include "../AnimStudio/AnimModel.h"

using nlohmann::json;

namespace
{
	std::string TextOf(const json& from, const char* key)
	{
		const auto found = from.find(key);
		return found != from.end() && found->is_string() ? found->get<std::string>() : std::string();
	}

	float NumberOf(const json& from, const char* key, float otherwise)
	{
		const auto found = from.find(key);
		return found != from.end() && found->is_number() ? found->get<float>() : otherwise;
	}

	const json& ListOf(const json& from, const char* key)
	{
		static const json none = json::array();
		const auto found = from.find(key);
		return found != from.end() && found->is_array() ? *found : none;
	}
}

void ReadMarks(const json& from, const std::string& of, float length, AnimMarks& marks)
{
	const auto add = [&](const json& each, const char* name, float start, float end, bool lasts)
	{
		if (TextOf(each, name).empty()) return;
		marks.push_back({ TextOf(each, name), TextOf(each, "userData1"), TextOf(each, "userData2"), TextOf(each, "userData3"), of, std::clamp(start, 0.0f, length), std::clamp(end, 0.0f, length), lasts });
	};
	for (const json& each : ListOf(from, "animationEvents")) add(each, "eventName", NumberOf(each, "time", 0.0f), NumberOf(each, "time", 0.0f), false);
	for (const json& each : ListOf(from, "ranges")) add(each, "name", NumberOf(each, "start", 0.0f), NumberOf(each, "end", 0.0f), true);
	std::stable_sort(marks.begin(), marks.end(), [](const AnimMark& a, const AnimMark& b) { return a.start < b.start; });
}

std::string OtherSideOf(const std::string& notify)
{
	const std::string other = AnimStudio::OtherSideName(notify);
	return other.empty() ? notify : other;
}

AnimNotify AnimNotifies::Make(const Player& player, const AnimMark& mark, float time) const
{
	return { player.mirrored ? OtherSideOf(mark.name) : mark.name, mark.data, mark.data2, mark.data3, mark.from, time, player.weight };
}

void AnimNotifies::Begin(const Player& player, const AnimMark& mark, float time, float after)
{
	AnimNotify notify = Make(player, mark, time);
	for (Open& each : open)
		if (each.who == player.who && each.notify.name == notify.name) { each.heard = true; return; }

	notify.kind = AnimNotify::Kind::Begin;
	open.push_back({ player.who, notify, true });
	told.push_back({ std::move(notify), 0, after });
}

void AnimNotifies::End(const Player& player, const AnimMark& mark, float time, float after)
{
	const std::string name = player.mirrored ? OtherSideOf(mark.name) : mark.name;
	const auto found = std::find_if(open.begin(), open.end(), [&](const Open& each) { return each.who == player.who && each.notify.name == name; });
	if (found == open.end()) return;

	AnimNotify notify = std::move(found->notify);
	open.erase(found);
	notify.kind = AnimNotify::Kind::End;
	notify.time = time;
	told.push_back({ std::move(notify), 0, after });
}

float AnimNotifies::Went(const Player& player, const Way& way)
{
	const bool back = way.to < way.from;
	const auto afterOf = [&](float time) { return way.after + std::abs(time - way.from) / std::max(0.001f, way.pace); };
	if (player.marks == nullptr || player.marks->empty()) return afterOf(way.to);
	const auto isPassed = [&](float time, bool withFrom, bool withTo)
	{
		if (time == way.from) return withFrom && (withTo || way.to != way.from);
		if (time == way.to) return withTo;
		return back ? time < way.from && time > way.to : time > way.from && time < way.to;
	};

	// In the order of their times. Where several are at the same one: what ends, what begins, what lies in it.
	struct Passed { float time; int order; const AnimMark* mark; };
	std::vector<Passed> passed;
	for (const AnimMark& mark : *player.marks)
	{
		if (mark.lasts == false)
		{
			if (isPassed(mark.start, way.withFrom, way.withTo)) passed.push_back({ mark.start, 2, &mark });
			continue;
		}
		if (mark.end <= mark.start) continue;
		const bool goesOn = way.round > 0.0f && mark.start <= 0.001f && mark.end >= way.round - 0.001f;

		// It is open from its start up to its end, without that.
		const float in = back ? mark.end : mark.start, out = back ? mark.start : mark.end;
		if (isPassed(in, back || way.withFrom, back ? false : way.withTo)) passed.push_back({ in, 1, &mark });
		if (isPassed(out, back, back == false) && goesOn == false) passed.push_back({ out, 0, &mark });
	}

	std::stable_sort(passed.begin(), passed.end(), [back](const Passed& a, const Passed& b) { return a.time != b.time ? (a.time < b.time) != back : a.order < b.order; });
	for (const Passed& each : passed)
	{
		const float after = afterOf(each.time);
		if (each.order == 0) End(player, *each.mark, each.time, after);
		else if (each.order == 1) Begin(player, *each.mark, each.time, after);
		else told.push_back({ Make(player, *each.mark, each.time), 0, after });
	}
	return afterOf(way.to);
}

void AnimNotifies::IsAt(const Player& player, float time, float after)
{
	if (player.marks)
		for (const AnimMark& mark : *player.marks)
			if (mark.lasts && time >= mark.start && time < mark.end) Begin(player, mark, time, after);

	for (size_t i = 0; i < open.size();)
	{
		Open& each = open[i];
		const bool isHere = each.who != player.who || (player.marks && std::any_of(player.marks->begin(), player.marks->end(), [&](const AnimMark& mark)
		{
			return mark.lasts && time >= mark.start && time < mark.end && (player.mirrored ? OtherSideOf(mark.name) : mark.name) == each.notify.name;
		}));
		if (isHere) { ++i; continue; }

		AnimNotify notify = std::move(each.notify);
		open.erase(open.begin() + i);
		notify.kind = AnimNotify::Kind::End;
		notify.cut = true;
		told.push_back({ std::move(notify), 0, after });
	}
}

void AnimNotifies::Left(const void* who, float after)
{
	for (size_t i = 0; i < open.size();)
	{
		if (open[i].who != who) { ++i; continue; }
		AnimNotify notify = std::move(open[i].notify);
		open.erase(open.begin() + i);
		notify.kind = AnimNotify::Kind::End;
		notify.cut = true;
		told.push_back({ std::move(notify), 0, after });
	}
}

void AnimNotifies::EndAll()
{
	while (open.empty() == false) Left(open.front().who, 0.0f);
}

void AnimNotifies::Send(const std::string& name, const std::string& from, float weight)
{
	AnimNotify notify;
	notify.name = name;
	notify.from = from;
	notify.weight = weight;
	told.push_back({ std::move(notify) });
}

void AnimNotifies::Ended(unsigned montage, float after)
{
	told.push_back({ {}, montage, after });
}

std::vector<AnimNotifies::Told> AnimNotifies::Take()
{
	std::vector<const void*> gone;
	for (const Open& each : open)
		if (each.heard == false) gone.push_back(each.who);
	std::vector<Told> late = std::move(told);
	told.clear();
	for (const void* who : gone) Left(who, 0.0f);                  // what is no longer shown ends before anything new begins
	told.insert(told.end(), std::make_move_iterator(late.begin()), std::make_move_iterator(late.end()));
	names.clear();
	for (Open& each : open) each.heard = false, names.push_back(each.notify.name);

	std::stable_sort(told.begin(), told.end(), [](const Told& a, const Told& b) { return a.after < b.after; });
	return std::exchange(told, {});
}

bool AnimNotifies::IsOpen(std::string_view range) const
{
	return std::find(names.begin(), names.end(), range) != names.end();
}
