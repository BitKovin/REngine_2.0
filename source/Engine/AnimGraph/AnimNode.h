#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../json.hpp"
#include "AnimValue.h"
#include "Pose.h"
#include "PoseSmoother.h"

// All that the author of a node includes. A node is one class:
//
//   class BlendByBoolNode : public AnimNode
//   {
//       ANIM_NODE(BlendByBoolNode, "Blend By Bool", "Blends", "Switches between two poses");
//
//       ANIM_POSE_IN(whenTrue, "Pose when true");
//       ANIM_POSE_IN(whenFalse, "Pose when false");
//       ANIM_PIN(bool, value, "Which pose to show") = false;
//       ANIM_SETTING(float, blendTime, "How long the change takes", Unit{ "s" }) = 0.2f;
//       ANIM_STATE(bool, shown) = false;
//       PoseSmoother smoother;
//
//       void Update(const AnimUpdate& u) override
//       {
//           if (value != shown) { shown = value; smoother.Start(blendTime); }
//           (shown ? whenTrue : whenFalse).Update(u);
//       }
//       Pose Evaluate(const AnimFrame& frame) override { return smoother.Apply((shown ? whenTrue : whenFalse).Evaluate(frame), frame); }
//   };
//
// It is in the editor with its pins and its details panel, and nothing else is written for it. What the fields mean:
//
//   ANIM_POSE_IN   a pose that comes in
//   ANIM_PIN       a value: a constant, an expression or a wire. The node just reads the field
//   ANIM_SETTING   a value that is fixed while the game runs; also a struct of fields, or a list of such structs
//   ANIM_STATE     what the character is doing. It starts over when the node is shown again after a while, and is saved with
//                  the character (AnimInstance::Save)
//   (a plain member is a working value: the editor does not know it)

class AnimGraphAsset;
class AnimInstance;
class AnimLoader;
struct AnimNode;
struct AnimOwner;

// ---------------------------------------------------------------------------------------------------------------------
// One frame

// Goes down the graph every frame, also off screen: time, choices, weights.
struct AnimUpdate
{
	unsigned number = 1;       // of the frame
	float deltaTime = 0.0f;
	float weight = 1.0f;       // how much of this branch shows in the end
	bool goesOn = false;       // what is shown again goes on where it was
	float heard = 1.0f;        // how much its notifies count: less while it runs on below something that covers it
	bool mirrored = false;     // left and right are swapped above: so are the names of notifies
	AnimInstance* character = nullptr;

	AnimUpdate Weighted(float by) const { AnimUpdate copy = *this; copy.weight *= by; return copy; }
	AnimUpdate Heard(float by) const { AnimUpdate copy = *this; copy.heard *= by; return copy; }
	AnimUpdate Mirrored(bool on) const { AnimUpdate copy = *this; copy.mirrored = mirrored != on; return copy; }
	AnimUpdate GoingOn(bool on) const { AnimUpdate copy = *this; copy.goesOn = goesOn || on; return copy; }
};

// Comes back up with the bones, only when a pose is needed. All a node knows about the world.
struct AnimFrame
{
	unsigned number = 1;
	float deltaTime = 0.0f;
	bool restarted = false;    // this node gave no pose last frame: nothing may ease in from an old value
	const AnimSkeleton* skeleton = nullptr;
	glm::mat4 world = glm::mat4(1.0f);
	const AnimInstance* character = nullptr;
};

// ---------------------------------------------------------------------------------------------------------------------
// Fields

// Options that follow the text of a field.
struct AnimRange { float from = 0.0f, to = 1.0f; };       // a slider
struct AnimGroup { const char* name = ""; };              // the heading in the details panel
struct AnimUnit { const char* text = ""; };               // shown behind the number
struct AnimLabel { const char* text = ""; };              // when the field's own name does not say it well
struct AnimInPanel {};                                    // a pin that is not on the node from the start
struct AnimShowIf { const char* field = ""; const char* entry = ""; };   // the row is there only when `field` is `entry`
struct AnimWhole {};                                      // a pose input that takes no additive pose
struct AnimAdditive {};                                   // a pose input that takes only additive poses. Without either: any, but all of the node the same

enum class FieldKind { Pin, Pose, Setting, Rule, State };

// A pose input. In a file it is the id of a node, or a whole graph of its own.
struct PoseLink
{
	int target = -1;            // the number of the node
	AnimNode* node = nullptr;   // the character's own copy of it

	void Update(const AnimUpdate& u);
	Pose Evaluate(const AnimFrame& frame) const;   // the rest pose when nothing is connected
	float TimeLeft() const;
	explicit operator bool() const { return node != nullptr; }
};

// A bone that is named in the settings.
struct BoneRef
{
	std::string name;

	// Its number in the skeleton of a pose, -1 = that one has no such bone.
	int In(const Pose& pose) const;

	BoneRef() = default;
	BoneRef(const char* bone) : name(bone) {}

private:

	mutable const AnimSkeleton* known = nullptr;   // the one it was looked up in last
	mutable int index = -1;
};

// An expression that the node works out itself, when it wants to know: AnimInstance::Value.
struct RuleRef
{
	std::string text;
	ValueType type;
	int expression = -1;

	RuleRef() = default;
	explicit RuleRef(ValueType of, const char* start = "") : text(start), type(of) {}
};

struct AnimField
{
	int line = 0;
	FieldKind kind = FieldKind::Setting;
	std::string name, label, doc, group, unit;
	bool inPanel = false, hasRange = false;
	bool wantsWhole = false, wantsAdditive = false;   // of a pose input
	AnimRange range;
	std::string showIfField, showIfEntry;

	ValueType value;               // of a pin or a setting that is one value
	bool isBone = false, isText = false, isRule = false, isTexts = false;
	const AnimOwner* structure = nullptr;   // a struct, or a list of them
	bool isList = false;

	void* (*address)(void* owner) = nullptr;
	void (*set)(void* field, const AnimValue& value) = nullptr;
	AnimValue (*get)(const void* field) = nullptr;
	void (*copy)(void* to, const void* from) = nullptr;       // state: into another character's node, or back to the start
	nlohmann::json (*save)(const void* field) = nullptr;      // state: into a saved game
	void (*restore)(void* field, const nlohmann::json& saved) = nullptr;
	size_t (*count)(const void* field) = nullptr;             // of a list
	void* (*at)(void* field, size_t index) = nullptr;
	void (*resize)(void* field, size_t count) = nullptr;

	void Add(const char* text) { doc = text; }
	void Add(const AnimRange& of) { range = of; hasRange = true; }
	void Add(const AnimGroup& of) { group = of.name; }
	void Add(const AnimUnit& of) { unit = of.text; }
	void Add(const AnimLabel& of) { label = of.text; }
	void Add(const AnimInPanel&) { inPanel = true; }
	void Add(const AnimWhole&) { wantsWhole = true; }
	void Add(const AnimAdditive&) { wantsAdditive = true; }
	void Add(const AnimShowIf& of) { showIfField = of.field; showIfEntry = of.entry; }
};

// A class or struct with fields.
struct AnimOwner
{
	std::string name;
	std::vector<AnimField> fields;                       // in the order they are written
	void* (*cast)(AnimNode* node) = nullptr;             // null for a struct

	void Add(AnimField&& field);
	const AnimField* Find(const std::string& field) const;
};

template<class T> AnimOwner& AnimOwnerOf()
{
	static AnimOwner owner;
	return owner;
}

struct AnimNodeType
{
	std::string name, title, category, doc;
	std::unique_ptr<AnimNode> (*create)() = nullptr;
	std::unique_ptr<AnimNode> (*clone)(const AnimNode& from) = nullptr;
	std::vector<const AnimOwner*> owners;                // the class itself, then what it derives from
};

namespace AnimRegistry
{
	std::map<std::string, AnimNodeType>& Types();
	std::vector<AnimOwner*>& Owners();                   // the classes, not the structs

	const AnimNodeType* Find(const std::string& name);

	// Every field of a node, those of structs and lists as well: "layers.0.mask".
	void ForFields(AnimNode& node, const std::function<void(const AnimField& field, void* address, const std::string& path)>& visit);
}

// ---------------------------------------------------------------------------------------------------------------------
// Nodes

// What a rule can ask the machine it belongs to.
struct AnimStates
{
	virtual ~AnimStates() = default;
	virtual float TimeInState(int state) const = 0;    // 0 when it is another one
	virtual float StateTimeLeft(int state) const = 0;  // of its clip; below 0 = it does not end
	virtual float TimeSince(int state) const = 0;      // since it was left; very long when it was never shown
	virtual float StateWeight(int state) const = 0;
};

// Asked when a graph is loaded: is it a whole pose that a node gives, or an additive one?
struct AnimKinds
{
	PoseKind first = PoseKind::Whole;                             // of the first pose that comes into the node
	std::function<PoseKind(const std::string& field)> chosen;     // of the clips or blend spaces this field can be
};

struct AnimNode
{
	// A value that is worked out before the node is updated.
	struct Input
	{
		int expression = -1;
		std::string path;                  // of the field: "layers.0.mask"
		void* field = nullptr;
		void (*set)(void* field, const AnimValue& value) = nullptr;
	};

	// What the graph keeps about the node. Its own code has no use for it.
	struct Place
	{
		std::string id;                    // permanent, as in the file; behind the ids of what it is inside of
		int number = -1;                   // in the graph
		std::vector<Input> inputs;
		const AnimNode* original = nullptr;   // the node as the file has it
		bool muted = false;                // tried without it: its first pose passes through

		unsigned lastUpdate = 0;           // the frame it was updated in
		unsigned lastEvaluate = 0;
		float weight = 0.0f;               // how much of it showed then
		PoseLink* first = nullptr;         // its first pose input, for a muted one
		bool shared = false;               // several nodes take its pose
		PoseKind gives = PoseKind::Whole;
		Pose kept;                         // the pose of a shared one
	};

	Place place;

	virtual ~AnimNode() = default;
	virtual const char* TypeName() const = 0;

	virtual void Update(const AnimUpdate&) {}
	virtual Pose Evaluate(const AnimFrame& frame) = 0;

	virtual void Bind(AnimLoader&) {}                       // once, when the graph is loaded: names to numbers, mistakes
	virtual PoseKind Gives(const AnimKinds& kinds) const { return kinds.first; }
	virtual void Fit(const AnimGraphAsset&) {}              // the graph was changed in the editor: numbers that are too large now
	virtual bool GoesOn() const { return false; }           // shown again: goes on where it was
	virtual float TimeLeft() const { return -1.0f; }        // until the clip it shows ends; below 0 = it does not
	virtual void Describe(nlohmann::json&) const {}         // "Now" in the details panel
	virtual const AnimStates* States() const { return nullptr; }   // of a state machine

	void StartOver();   // every ANIM_STATE field back to its default

	// Every ANIM_STATE field by its name. A field that is not in what was saved, or is something else there, stays as it is.
	virtual nlohmann::json Save() const;
	virtual void Restore(const nlohmann::json& saved);
};

// Nodes that change a few bones derive from this and write only Solve().
struct BoneControlNode;

// ---------------------------------------------------------------------------------------------------------------------
// The macros

template<class T> struct AnimListItem { static constexpr bool IsList = false; using Type = T; };
template<class T> struct AnimListItem<std::vector<T>> { static constexpr bool IsList = true; using Type = T; };

template<class T, class = void> struct IsAnimStruct : std::false_type {};
template<class T> struct IsAnimStruct<T, std::void_t<typename T::AnimSelf>> : std::is_same<typename T::AnimSelf, T> {};

// What can be an ANIM_STATE: it goes into a saved game. A struct needs to_json and from_json.
template<class T> concept AnimSaveable = requires(T value, nlohmann::json saved) { saved = value; saved.get_to(value); };

template<class Self, class T> struct AnimFieldRegistrar
{
	template<class... Options> AnimFieldRegistrar(int line, FieldKind kind, const char* name, void* (*address)(void*), Options... options)
	{
		using Item = typename AnimListItem<T>::Type;

		AnimField field;
		field.line = line;
		field.kind = kind;
		field.name = name;
		field.address = address;
		(field.Add(options), ...);

		if constexpr (IsAnimStruct<Item>::value)
		{
			field.structure = &AnimOwnerOf<Item>();
			if constexpr (AnimListItem<T>::IsList)
			{
				field.isList = true;
				field.count = [](const void* list) { return static_cast<const T*>(list)->size(); };
				field.at = [](void* list, size_t index) -> void* { return &(*static_cast<T*>(list))[index]; };
				field.resize = [](void* list, size_t count) { static_cast<T*>(list)->resize(count); };
			}
		}
		else if constexpr (std::is_same_v<T, std::vector<std::string>>) field.isTexts = true;
		else if constexpr (std::is_same_v<T, std::string>) field.isText = true;
		else if constexpr (std::is_same_v<T, BoneRef>) field.isBone = true;
		else if constexpr (std::is_same_v<T, RuleRef>) field.isRule = true;
		else if constexpr (std::is_same_v<T, PoseLink> == false && ValueOf<T>::Known)
		{
			field.value = ValueOf<T>::Type();
			field.set = [](void* to, const AnimValue& value) { ValueOf<T>::Set(*static_cast<T*>(to), value); };
			field.get = [](const void* from) { return ValueOf<T>::Get(*static_cast<const T*>(from)); };
		}

		if (kind == FieldKind::State)
			field.copy = [](void* to, const void* from) { *static_cast<T*>(to) = *static_cast<const T*>(from); };
		if constexpr (AnimSaveable<T>)
			if (kind == FieldKind::State)
			{
				field.save = [](const void* from) { nlohmann::json saved; saved = *static_cast<const T*>(from); return saved; };
				field.restore = [](void* to, const nlohmann::json& saved) { saved.get_to(*static_cast<T*>(to)); };
			}

		AnimOwner& owner = AnimOwnerOf<Self>();
		owner.name = Self::AnimName();
		if constexpr (std::is_base_of_v<AnimNode, Self>)
			if (owner.cast == nullptr)
			{
				owner.cast = [](AnimNode* node) -> void* { return dynamic_cast<Self*>(node); };
				AnimRegistry::Owners().push_back(&owner);
			}
		owner.Add(std::move(field));
	}
};

template<class Node> struct AnimNodeRegistrar
{
	AnimNodeRegistrar(const char* title, const char* category, const char* doc)
	{
		AnimNodeType& type = AnimRegistry::Types()[Node::AnimName()];
		type.name = Node::AnimName();
		type.title = title;
		type.category = category;
		type.doc = doc;
		type.create = []() -> std::unique_ptr<AnimNode> { return std::make_unique<Node>(); };
		type.clone = [](const AnimNode& from) -> std::unique_ptr<AnimNode> { return std::make_unique<Node>(static_cast<const Node&>(from)); };
	}
};

#define ANIM_TYPE_(Self) \
	public: \
	using AnimSelf = Self; \
	static const char* AnimName() { return #Self; } \
	using Range = AnimRange; using Group = AnimGroup; using Unit = AnimUnit; using Label = AnimLabel; using InPanel = AnimInPanel; using ShowIf = AnimShowIf; \
	using Whole = AnimWhole; using Additive = AnimAdditive

#define ANIM_STRUCT(Self) ANIM_TYPE_(Self)
#define ANIM_NODE_BASE(Self) ANIM_TYPE_(Self)

// The name in files is that of the class without "Node".
#define ANIM_NODE(Self, Title, Category, Doc) \
	ANIM_TYPE_(Self); \
	const char* TypeName() const override { return #Self; } \
	static inline AnimNodeRegistrar<Self> animNode_{ Title, Category, Doc }

#define ANIM_FIELD_(Kind, Type, Name, ...) \
	static void* AnimAddress_##Name(void* owner) { return &static_cast<AnimSelf*>(owner)->Name; } \
	static inline AnimFieldRegistrar<AnimSelf, Type> animField_##Name{ __LINE__, Kind, #Name, &AnimAddress_##Name, __VA_ARGS__ }; \
	Type Name

#define ANIM_PIN(Type, Name, ...) ANIM_FIELD_(FieldKind::Pin, Type, Name, __VA_ARGS__)
#define ANIM_SETTING(Type, Name, ...) ANIM_FIELD_(FieldKind::Setting, Type, Name, __VA_ARGS__)
#define ANIM_STATE(Type, Name) \
	static_assert(AnimSaveable<Type>, "a state is saved: its type needs to_json and from_json"); \
	ANIM_FIELD_(FieldKind::State, Type, Name, "")
#define ANIM_POSE_IN(Name, ...) ANIM_FIELD_(FieldKind::Pose, PoseLink, Name, __VA_ARGS__)
#define ANIM_RULE(Name, ...) ANIM_FIELD_(FieldKind::Rule, RuleRef, Name, __VA_ARGS__)

// ---------------------------------------------------------------------------------------------------------------------
// Parts that nodes own

ANIM_ENUM(BlendKind, Inertia, CrossFade);
ANIM_ENUM(BlendCurve, Smooth, Linear, EaseIn, EaseOut);
ANIM_ENUM(ShownAgain, StartOver, GoOn);

float ApplyCurve(BlendCurve curve, float share);

namespace Anim
{
	// A value that follows another one, reaching most of the way in `time` seconds.
	float Follow(float from, float to, float time, float deltaTime);

	// The same at a steady pace: from 0 to 1 in `time` seconds.
	float Fade(float from, float to, float time, float deltaTime);
}

// How a node changes from one of its inputs to another. A struct of settings, so that all of them have the same rows.
struct BlendStyle
{
	ANIM_STRUCT(BlendStyle);

	ANIM_SETTING(BlendKind, kind, "Inertia: the old motion runs out while the new pose takes over. Cross-fade: both play and are mixed", Group{ "Blend" }) = BlendKind::Inertia;
	ANIM_SETTING(BlendCurve, curve, "The course of the cross-fade", Group{ "Blend" }, ShowIf{ "kind", "CrossFade" }) = BlendCurve::Smooth;
	ANIM_SETTING(MaskRef, fasterBones, "The bones of this mask change over in half the time", Group{ "Blend" });
};

// Does the change. The node calls Start() when it shows something else, asks which input is still needed, and hands over
// the poses of both. Root motion goes over from the old to the new one over the same time, also where the pose does not mix
// them: `old` is that of what goes, when the node knows better than the pose that fades.
class PoseSwitch
{
public:

	void Start(int from, float blendTime, const BlendStyle& style, const AnimInstance& character);
	void Update(float deltaTime);

	int From() const { return from; }             // the input that is still fading out, -1 = none
	float Share() const;                          // how much of the new one shows, 0 to 1
	bool RootGoesOver() const { return rootTime < seconds; }   // the root motion is still on its way from the old one
	Pose Apply(Pose shown, const Pose& fading, const AnimFrame& frame, const RootMotion* old = nullptr);

private:

	PoseSmoother smoother;
	int from = -1;
	bool crossFade = false, frozen = false;
	BlendCurve curve = BlendCurve::Smooth;
	std::vector<float> speeds;
	float seconds = 0.0f, time = 0.0f;
	Pose last, held;

	float rootTime = 0.0f;                  // like `time`, but it goes on where the pose starts anew: off screen too
	RootMotion pace, heldPace;              // of the root, a second: that shown last, and at the last Start()
};

// A clip went on this frame, `to` past its end when it goes round. Its events come when `least` of it shows. Every node that
// plays something calls this. `begins`: it starts at `from`, else what lies exactly there came with the frame before.
struct ClipWent
{
	int clip = -1;
	float from = 0.0f, to = 0.0f;
	bool loops = false, begins = false;
	float after = 0.0f, pace = 0.0f;     // when a frame has several: the seconds that were over, and how fast it plays. 0: it took the whole frame
};
float TellClip(const AnimNode& node, const AnimUpdate& u, const ClipWent& went, float least);   // the seconds that are over then

struct BoneControlNode : AnimNode
{
	ANIM_NODE_BASE(BoneControlNode);

	ANIM_POSE_IN(pose, "The pose to change", Whole{});
	ANIM_PIN(float, weight, "How much of it shows. A yes or no fits too", Group{ "Weight" }, Range{ 0.0f, 1.0f }) = 1.0f;
	ANIM_SETTING(float, fade, "How long it takes to come and go", Group{ "Weight" }, Unit{ "s" }) = 0.2f;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	void Describe(nlohmann::json& now) const override;
	float TimeLeft() const override { return pose.TimeLeft(); }

	virtual void Solve(Pose& changed, const AnimFrame& frame) = 0;

private:

	float shownWeight = -1.0f;   // follows `weight`; below 0 = not shown yet
};
