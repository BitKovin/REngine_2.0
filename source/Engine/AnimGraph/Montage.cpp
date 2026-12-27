#include "Montage.h"

#include <algorithm>
#include <cmath>

#include "AnimExpression.h"

using nlohmann::json;

namespace
{
	constexpr float Shortest = 0.001f;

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

std::shared_ptr<const AnimMontage> AnimMontage::Read(const json& file, const std::string& name, const AnimSkeleton& skeleton)
{
	auto montage = std::make_shared<AnimMontage>();
	montage->name = name;
	montage->slot = TextOf(file, "slot");
	montage->blendIn = NumberOf(file, "blendIn", -1.0f);
	montage->blendOut = NumberOf(file, "blendOut", -1.0f);
	montage->speed = NumberOf(file, "speed", 1.0f);
	montage->change = std::max(0.0f, NumberOf(file, "change", montage->change));
	montage->hold = file.contains("hold") && file["hold"].is_boolean() && file["hold"].get<bool>();
	montage->rootMotion = file.contains("rootMotion") == false || file["rootMotion"] != false;

	const auto mistake = [&montage](const std::string& where, const std::string& message) { montage->mistakes.push_back({ where, message }); };

	std::vector<std::string> clipNames;
	for (const AnimClip& clip : skeleton.clips) clipNames.push_back(clip.name);

	const json& clips = ListOf(file, "clips");
	for (size_t i = 0; i < clips.size(); ++i)
	{
		const std::string where = "clips." + std::to_string(i) + ".clip";
		Piece piece;
		piece.clipName = TextOf(clips[i], "clip");
		piece.clip = skeleton.FindClip(piece.clipName);
		piece.rate = std::max(0.01f, NumberOf(clips[i], "rate", 1.0f));
		const float whole = piece.clip >= 0 ? skeleton.clips[piece.clip].length : 0.0f;
		piece.from = std::max(0.0f, NumberOf(clips[i], "from", 0.0f));
		piece.to = NumberOf(clips[i], "to", whole);

		if (piece.clip < 0) mistake(where, piece.clipName.empty() ? "a clip has to be chosen" : "no clip \"" + piece.clipName + "\"" + DidYouMean(piece.clipName, clipNames));
		else
		{
			piece.to = std::min(piece.to, whole);
			if (piece.to - piece.from < Shortest) mistake(where, "nothing is left of \"" + piece.clipName + "\""), piece.from = 0.0f, piece.to = whole;

			const PoseKind kind = skeleton.clips[piece.clip].kind;
			const auto first = std::find_if(montage->pieces.begin(), montage->pieces.end(), [](const Piece& other) { return other.clip >= 0; });
			if (first == montage->pieces.end()) montage->kind = kind;
			else if (kind != montage->kind) mistake(where, "\"" + first->clipName + "\" and \"" + piece.clipName + "\" do not go together: " + (kind == PoseKind::Whole || montage->kind == PoseKind::Whole ? "only one of them is additive" : "they are additive in different spaces"));
		}
		montage->pieces.push_back(piece);
	}
	if (clips.empty()) mistake("clips", "it has no clips");
	montage->PutTogether(skeleton);

	// Sections, in the order of the timeline. What lies before the first one is one too.
	struct Given { const json* from; float at; size_t number; };
	std::vector<Given> given;
	const json& sections = ListOf(file, "sections");
	for (size_t i = 0; i < sections.size(); ++i) given.push_back({ &sections[i], std::max(0.0f, NumberOf(sections[i], "at", 0.0f)), i });
	std::stable_sort(given.begin(), given.end(), [](const Given& a, const Given& b) { return a.at < b.at; });

	std::vector<const Given*> of;
	if (given.empty() || given[0].at > Shortest) montage->sections.push_back({}), of.push_back(nullptr);
	for (const Given& each : given)
	{
		const std::string section = TextOf(*each.from, "name"), where = "sections." + std::to_string(each.number) + ".";
		if (each.at >= montage->length && montage->length > 0.0f) { mistake(where + "at", "\"" + section + "\" is after the end"); continue; }
		if (of.empty() == false && montage->sections.back().start >= each.at - Shortest && each.at > 0.0f) mistake(where + "at", "two sections begin at the same place");
		if (section.empty()) mistake(where + "name", "a section has no name");
		else if (montage->FindSection(section) >= 0) mistake(where + "name", "two sections are called \"" + section + "\"");
		montage->sections.push_back({ section, of.empty() ? 0.0f : each.at });
		of.push_back(&each);
	}
	for (size_t i = 0; i < montage->sections.size(); ++i)
	{
		Section& section = montage->sections[i];
		const bool last = i + 1 == montage->sections.size();
		section.end = last ? montage->length : montage->sections[i + 1].start;
		section.next = last ? -1 : static_cast<int>(i) + 1;
		if (of[i] == nullptr || of[i]->from->contains("next") == false) continue;

		const std::string next = TextOf(*of[i]->from, "next");
		section.next = next.empty() ? -1 : montage->FindSection(next);
		if (next.empty() == false && section.next < 0) mistake("sections." + std::to_string(of[i]->number) + ".next", "no section \"" + next + "\"" + DidYouMean(next, montage->SectionNames()));
	}

	ReadMarks(file, name, montage->length, montage->marks);
	return montage;
}

std::shared_ptr<const AnimMontage> AnimMontage::OfClip(const AnimSkeleton& skeleton, int clip)
{
	const AnimClip& source = skeleton.clips[clip];
	auto montage = std::make_shared<AnimMontage>();
	montage->name = source.name;
	montage->isClip = true;
	montage->kind = source.kind;
	montage->pieces.push_back({ source.name, clip, 0.0f, source.length });
	montage->PutTogether(skeleton);
	montage->sections.push_back({ "", 0.0f, montage->length, -1 });
	return montage;
}

// Puts the clips behind each other, and what they tell where it comes on the timeline.
void AnimMontage::PutTogether(const AnimSkeleton& skeleton)
{
	for (Piece& piece : pieces)
	{
		piece.start = length;
		if (piece.clip < 0) { piece.end = length; continue; }
		piece.end = length += (piece.to - piece.from) / piece.rate;
		movesRoot = movesRoot || (rootMotion && skeleton.MovesRoot(piece.clip));

		const AnimClip& clip = skeleton.clips[piece.clip];
		if (clip.marks == nullptr) continue;
		for (AnimMark mark : *clip.marks)
		{
			const bool isIn = mark.lasts ? mark.end > piece.from && mark.start < piece.to : mark.start >= piece.from && (mark.start < piece.to || piece.to >= clip.length - Shortest);
			if (isIn == false) continue;
			mark.start = piece.start + (std::max(mark.start, piece.from) - piece.from) / piece.rate;
			mark.end = mark.lasts ? piece.start + (std::min(mark.end, piece.to) - piece.from) / piece.rate : mark.start;
			marks.push_back(std::move(mark));
		}
	}
}

int AnimMontage::FindSection(std::string_view section) const
{
	for (size_t i = 0; i < sections.size(); ++i)
		if (sections[i].name == section) return static_cast<int>(i);
	return -1;
}

int AnimMontage::SectionAt(float time) const
{
	for (size_t i = sections.size(); i-- > 1;)
		if (time >= sections[i].start) return static_cast<int>(i);
	return 0;
}

int AnimMontage::PieceAt(float time) const
{
	int found = -1;
	for (size_t i = 0; i < pieces.size(); ++i)
		if (pieces[i].clip >= 0 && (found < 0 || time >= pieces[i].start)) found = static_cast<int>(i);
	return found;
}

float AnimMontage::TimeIn(int piece, float time) const
{
	const Piece& of = pieces[piece];
	return std::clamp(of.from + (time - of.start) * of.rate, of.from, of.to);
}

bool AnimMontage::GoesOn(int piece, int next) const
{
	return piece >= 0 && next >= 0 && pieces[piece].clip == pieces[next].clip && std::abs(pieces[piece].to - pieces[next].from) < 0.01f && next == piece + 1;
}

std::vector<std::string> AnimMontage::SectionNames() const
{
	std::vector<std::string> names;
	for (const Section& section : sections)
		if (section.name.empty() == false) names.push_back(section.name);
	return names;
}
