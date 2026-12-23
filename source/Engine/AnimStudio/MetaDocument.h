#pragma once

#include <optional>
#include <string>
#include <vector>

#include "../SkeletalMesh.hpp"

// A .skmm opened for editing. The file is kept as JSON, so whatever this class does not know stays in it. Typed values
// are read out, changed and put back; a value that did not change keeps the text it had.

// The joint between a part and its parent. It says which limits the part has and how they are edited.
enum class JointKind { Hinge, Ball, Stiff };

// The swing a hinge has unless the clips of its model use more, degrees.
constexpr float HingeSwing = 10.0f;

const char* JointName(JointKind kind);   // as the file has it

// A typed value together with what the file held for it, so that fields unknown here travel with the value when it is
// moved or when others are removed.
template<class T>
struct DocumentItem
{
	T value{};
	nlohmann::json original = nlohmann::json::object();
};

struct DocumentClip
{
	std::string name;
	std::vector<DocumentItem<AnimationEvent>> events;
	std::vector<DocumentItem<ClipRange>> ranges;
	std::vector<DocumentItem<FloatCurve>> curves;
	std::vector<DocumentItem<FootContact>> contacts;
};

struct BodyPart
{
	HitboxData data;
	std::optional<JointKind> kind;   // "joint" in the file; absent in files made before it
	nlohmann::json original = nlohmann::json::object();
};

// The kind of a part's joint: the stored one, otherwise read from its limits.
JointKind JointKindOf(const BodyPart& part);

class MetaDocument
{
public:

	// False when the file is missing or is not a JSON object.
	bool Load(const std::string& path);
	bool Parse(const std::string& text);
	bool Save(const std::string& path) const;

	// dump(4), as SaveMetaToFile writes it, with the line ends the file was read with.
	std::string ToText() const;

	const nlohmann::json& Json() const { return root; }

	std::vector<std::string> ClipNames() const;
	DocumentClip GetClip(const std::string& name) const;
	void SetClip(const DocumentClip& clip);

	std::vector<BodyPart> GetParts() const;
	void SetParts(const std::vector<BodyPart>& parts);

private:

	nlohmann::json root = nlohmann::json::object();
	bool windowsLineEnds = false;
	bool lineEndAtEnd = false;
};
