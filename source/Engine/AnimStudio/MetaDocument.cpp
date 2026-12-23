#include "MetaDocument.h"

#include <algorithm>
#include <cmath>

#include "../FileSystem/FileSystem.h"

using nlohmann::json;

namespace
{
	// The new value, but with the old text where both mean the same as a float, and with what only the old one holds.
	json MergeValue(const json& old, const json& now)
	{
		if (old.is_object() && now.is_object())
		{
			json result = old;
			for (const auto& [key, value] : now.items())
				result[key] = old.contains(key) ? MergeValue(old[key], value) : value;
			return result;
		}

		if (old.is_array() && now.is_array() && old.size() == now.size())
		{
			json result = json::array();
			for (size_t i = 0; i < now.size(); ++i)
				result.push_back(MergeValue(old[i], now[i]));
			return result;
		}

		if (old.is_number() && now.is_number() && old.get<float>() == now.get<float>())
			return old;

		return now;
	}

	// The object to write for a typed value. A field that the file did not have is only added when it differs from the
	// default, so that saving does not fill a file with fields it never had.
	template<class T>
	json Merged(const json& old, const T& value)
	{
		const json now = value;
		const json defaults = T{};

		if (old.is_object() == false || old.empty())
			return now;

		json result = old;

		for (const auto& [key, field] : now.items())
		{
			if (old.contains(key))
				result[key] = MergeValue(old[key], field);
			else if (defaults.contains(key) == false || defaults[key] != field)
				result[key] = field;
		}

		return result;
	}

	template<class T>
	std::vector<DocumentItem<T>> ReadItems(const json& object, const char* key)
	{
		std::vector<DocumentItem<T>> items;

		const auto array = object.find(key);
		if (array == object.end() || array->is_array() == false) return items;

		for (const json& element : *array)
			items.push_back({ element.get<T>(), element });

		return items;
	}

	template<class T>
	void WriteItems(json& object, const char* key, const std::vector<DocumentItem<T>>& items)
	{
		// An absent list stays absent while there is nothing to put in it.
		if (items.empty() && object.contains(key) == false) return;

		json array = json::array();
		for (const DocumentItem<T>& item : items)
			array.push_back(Merged(item.original, item.value));

		object[key] = array;
	}

}

const char* JointName(JointKind kind)
{
	switch (kind)
	{
	case JointKind::Hinge: return "hinge";
	case JointKind::Ball: return "ball";
	default: return "stiff";
	}
}

JointKind JointKindOf(const BodyPart& part)
{
	if (part.kind) return *part.kind;

	// Files made by hand: a joint that can swing no more than a hinge does and turns far is a hinge, one that can
	// barely move is stiff.
	const glm::vec3 limits = part.data.twistParameters;
	const float twist = std::max(std::abs(limits.x), std::abs(limits.y));

	if (limits.z <= HingeSwing && twist > 25.0f) return JointKind::Hinge;
	if (limits.z <= 20.0f && twist <= 25.0f) return JointKind::Stiff;

	return JointKind::Ball;
}

bool MetaDocument::Load(const std::string& path)
{
	return Parse(FileSystemEngine::ReadFile(path));
}

bool MetaDocument::Parse(const std::string& text)
{
	json parsed = json::parse(text, nullptr, false);

	if (parsed.is_discarded() || parsed.is_object() == false) return false;

	root = std::move(parsed);
	windowsLineEnds = text.find("\r\n") != std::string::npos;
	lineEndAtEnd = text.empty() == false && text.back() == '\n';

	return true;
}

std::string MetaDocument::ToText() const
{
	std::string text = root.dump(4);

	if (lineEndAtEnd) text += '\n';

	if (windowsLineEnds == false) return text;

	std::string result;
	result.reserve(text.size() + text.size() / 16);

	// Line ends inside strings are escaped by the dump, so every one here ends a line of the file.
	for (const char c : text)
	{
		if (c == '\n') result += '\r';
		result += c;
	}

	return result;
}

bool MetaDocument::Save(const std::string& path) const
{
	return FileSystemEngine::WriteFile(path, ToText());
}

std::vector<std::string> MetaDocument::ClipNames() const
{
	std::vector<std::string> names;

	const auto animations = root.find("animations");
	if (animations == root.end()) return names;

	for (const json& animation : *animations)
		names.push_back(animation.value("animationName", std::string()));

	return names;
}

DocumentClip MetaDocument::GetClip(const std::string& name) const
{
	DocumentClip clip;
	clip.name = name;

	const auto animations = root.find("animations");
	if (animations == root.end()) return clip;

	for (const json& animation : *animations)
	{
		if (animation.value("animationName", std::string()) != name) continue;

		clip.events = ReadItems<AnimationEvent>(animation, "animationEvents");
		clip.ranges = ReadItems<ClipRange>(animation, "ranges");
		clip.curves = ReadItems<FloatCurve>(animation, "curves");
		clip.contacts = ReadItems<FootContact>(animation, "contacts");
		break;
	}

	return clip;
}

void MetaDocument::SetClip(const DocumentClip& clip)
{
	json* target = nullptr;

	if (root.contains("animations"))
	{
		for (json& animation : root["animations"])
		{
			if (animation.value("animationName", std::string()) != clip.name) continue;
			target = &animation;
			break;
		}
	}

	if (target == nullptr)
	{
		if (clip.events.empty() && clip.ranges.empty() && clip.curves.empty() && clip.contacts.empty()) return;

		root["animations"].push_back({ { "animationName", clip.name }, { "animationEvents", json::array() } });
		target = &root["animations"].back();
	}

	WriteItems(*target, "animationEvents", clip.events);
	WriteItems(*target, "ranges", clip.ranges);
	WriteItems(*target, "curves", clip.curves);
	WriteItems(*target, "contacts", clip.contacts);
}

std::vector<BodyPart> MetaDocument::GetParts() const
{
	std::vector<BodyPart> parts;

	const auto hitboxes = root.find("hitboxes");
	if (hitboxes == root.end() || hitboxes->is_array() == false) return parts;

	for (const json& hitbox : *hitboxes)
	{
		BodyPart part;
		part.data = hitbox.get<HitboxData>();
		part.original = hitbox;

		const std::string joint = hitbox.value("joint", std::string());
		for (const JointKind kind : { JointKind::Hinge, JointKind::Ball, JointKind::Stiff })
			if (joint == JointName(kind)) part.kind = kind;

		parts.push_back(std::move(part));
	}

	return parts;
}

void MetaDocument::SetParts(const std::vector<BodyPart>& parts)
{
	if (parts.empty() && root.contains("hitboxes") == false) return;

	json array = json::array();

	for (const BodyPart& part : parts)
	{
		json hitbox = Merged(part.original, part.data);
		if (part.kind) hitbox["joint"] = JointName(*part.kind);
		array.push_back(std::move(hitbox));
	}

	root["hitboxes"] = array;
}
