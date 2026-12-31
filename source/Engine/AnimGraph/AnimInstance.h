#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "../MathHelper.hpp"
#include "AnimGraphAsset.h"
#include "Montage.h"
#include "Notifies.h"

// The animation of one character: all the game includes. What the graph asks for are its own variables; code sets them by
// name, and the same graph can animate anything with the bones and clips it names.
//
//   AnimInstance anim;
//   anim.Load("GameData/animations/npc/guard.animgraph.json");     // once; a second text runs it on another model
//
//   anim.Set("speed", length(velocity));                           // every frame
//   anim.Set("weapon", "Aimed");                                   // an enum by its entry, or a C++ enum of ANIM_ENUM
//   anim.Update(Time::DeltaTimeF, mesh->GetWorldMatrix());
//   if (mesh->WasRended) mesh->PasteAnimationPose(anim.GetPose().ToAnimationPose());
//
//   anim.OnNotify("footstep_l", [this](const AnimNotify&) { Step(); });      // once, at the start
//   MontageHandle parry = anim.Play("parry", { .speed = 1.2f });             // when it happens
//
// Montages move the character with what the bone "root" does in them: the pose never has that bone away from its place.
//
//   const MathHelper::Transform moved = anim.PullRootMotion();     // after Update
//   Position += moved.Position;
//   Rotation += moved.Rotation;
//
// An instance touches only itself and the graph, which never changes: many can be updated at the same time.

struct PlaySettings
{
	std::string slot;          // empty = what the montage says, else the first slot of the graph
	std::string section;       // where it begins; empty = at the start
	float blendIn = -1.0f;     // below 0 = what the montage says, else the slot
	float blendOut = -1.0f;
	float speed = 1.0f;        // times that of the montage. Below 0 it plays backwards
	float start = 0.0f;        // seconds, from the start of the section
	bool loop = false;         // from the end back to the start
	bool hold = false;         // stays on its last frame until it is stopped
	bool mirrored = false;
	bool rootMotion = true;    // false: it does not move the character, whatever its clips and the montage say
};

class AnimInstance;

// A montage or a clip that was started. It can be copied and kept: once it is over, or its character is gone, it answers
// "not playing" and changes nothing.
class MontageHandle
{
public:

	explicit operator bool() const { return id != 0; }     // it could be started
	bool operator==(const MontageHandle& other) const { return id == other.id; }
	unsigned Id() const { return id; }

	bool IsPlaying() const;                        // until it begins to blend out
	float Time() const;                            // on its timeline, seconds
	std::string Section() const;
	float RemainingTime() const;                   // until it blends out, at its speed; 0 when it is over, very long while it loops
	float TimeOf(std::string_view notify) const;   // until that notify comes next, or its range begins; -1 = it does not

	bool JumpTo(std::string_view section);         // at once
	bool GoOnWith(std::string_view section);       // when this section is over, instead of what the file says: out of a loop
	void SetSpeed(float speed);
	void Pause();
	void Resume();                                 // also: its own time again after FollowClock
	void FollowClock(float seconds);               // the game says where on the timeline it is, every frame anew
	void Stop(float blendOut = -1.0f);

private:

	friend class AnimInstance;
	unsigned id = 0;
	std::weak_ptr<AnimInstance*> anim;
};

enum class MontageEndReason { Finished, Stopped, Replaced, NotStarted };

struct MontageEnd
{
	MontageHandle montage;
	std::string name;                              // of the montage or the clip
	std::string slot;
	MontageEndReason reason = MontageEndReason::Finished;
};

class AnimInstance
{
public:

	AnimInstance();
	virtual ~AnimInstance();
	AnimInstance(const AnimInstance&) = delete;
	AnimInstance& operator=(const AnimInstance&) = delete;

	// Mistakes in the file are logged; a node with one passes its input through. False when nothing can be shown.
	bool Load(const std::string& path, const std::string& model = "");

	// Another graph for the same character. What the nodes of the old one were doing goes on where the ids are the same, and
	// a variable that was set keeps its value where the name is the same.
	bool Use(std::shared_ptr<const AnimGraphAsset> graph);

	const AnimGraphAsset* Graph() const { return graph.get(); }

	void Update(float deltaTime, const glm::mat4& world = glm::mat4(1.0f));   // every frame, also off screen
	const Pose& GetPose();                                                    // only when the pose is shown
	void Teleported() { restarted = true; rootMoved = {}; rootGoesOn = false; }   // nothing eases in from before

	// How montages have moved the character since the last call: Position in the world, as the character stood at the last
	// Update, and Rotation in degrees. Also off screen: while the root moves, Update works the pose out to know how much of
	// it shows.
	MathHelper::Transform PullRootMotion();

	// ---- the variables of the graph. A name it does not have, or a value of another type, is logged once and changes nothing.
	template<class T> void Set(std::string_view variable, const T& value);
	template<class T> T Get(std::string_view variable) const;       // T() when there is none
	bool Has(std::string_view variable) const { return graph && graph->variables.Find(variable) >= 0; }

	// ---- montages, and clips without one, in the slots of the graph. What plays in the slot is replaced
	MontageHandle Play(const std::string& montage, const PlaySettings& settings = {});
	MontageHandle PlayClip(const std::string& clip, const PlaySettings& settings = {});
	void Stop(std::string_view name, float blendOut = -1.0f);           // of a montage or a clip
	void StopSlot(std::string_view slot, float blendOut = -1.0f);
	bool IsPlaying(std::string_view name) const;                        // a montage or a clip
	bool IsSlotBusy(std::string_view slot) const;
	MontageHandle PlayingIn(std::string_view slot) const;
	float ClipLength(const std::string& clip) const;                    // 0 = there is none
	float MontageLength(const std::string& montage) const;

	// ---- what the animation tells. Listeners are set once, at the start, and are called at the end of Update, in order: they
	// may play, stop and set what they like. An empty name listens to all
	using NotifyListener = std::function<void(const AnimNotify&)>;
	void OnNotify(const std::string& name, NotifyListener listener);                                      // a moment, or the beginning of a range
	void OnNotifyRange(const std::string& name, NotifyListener begins, NotifyListener ends);              // the end always comes
	void OnMontageEnd(std::function<void(const MontageEnd&)> listener);                                   // once for every Play, after its last notify
	const std::vector<AnimNotify>& Came() const { return came; }                                          // the same for who would rather look: all of the last Update
	bool InRange(std::string_view range) const { return notifies.IsOpen(range); }

	// ---- a pose that is kept for the Pose Snapshot node: how a body lies when it stands up again
	void SavePose(const std::string& name);                             // the one that shows now
	void SavePose(const std::string& name, const AnimationPose& pose);  // that of a ragdoll
	const Pose* SavedPose(const std::string& name) const;               // null = nothing was kept

	// ---- a saved game: where everything is that the graph does, the montages in its slots and the poses that are kept. Not in
	// it: a blend that is running, as the new pose shows at once, and the variables, which code sets anyway. Restore comes
	// after Load; then set the variables and go on with Update.
	nlohmann::json Save() const;
	void Restore(const nlohmann::json& saved);      // what the graph no longer has is left out

	// ---- for nodes
	void RootMoves() { rootMoves = true; }            // in this Update: the pose has to be worked out for its root motion
	const AnimValue& Value(int expression) const;     // of this frame
	bool IsTrue(int expression) const { return expression >= 0 && Value(expression).AsBool(); }

	struct SlotPlay
	{
		unsigned id = 0;                     // 0 = nothing was played yet
		std::shared_ptr<const AnimMontage> montage;
		PlaySettings settings;
		float time = 0.0f;                   // on the timeline
		int section = 0;
		int next = -2;                       // the section after this one, when the game chose it; -1 = none
		bool over = true;                    // it is fading out, or gone
		bool paused = false, begins = false;
		bool follows = false;                // the game sets the time
		float clock = 0.0f;
		bool mirroredAbove = false;          // the slot is below a Mirror

		int piece = -1, clip = -1;           // what it shows
		float clipTime = 0.0f, pace = 1.0f;
		bool loops = false;                  // the clip goes round without a seam
		unsigned cuts = 0;                   // how often it went on somewhere else

		RootMotion moved;                    // by the root on the way of the last Update, not mirrored
		unsigned movedIn = 0;                // the frame that was

		float Speed() const { return montage->speed * settings.speed; }
		bool MovesRoot() const { return montage->movesRoot && settings.rootMotion; }
	};
	SlotPlay& Slot(int slot) { return slots[slot]; }
	const SlotPlay& Slot(int slot) const { return slots[slot]; }
	int SlotCount() const { return static_cast<int>(slots.size()); }
	AnimNotifies& Notifies() { return notifies; }

	AnimNode* Node(int number) const { return number >= 0 && number < static_cast<int>(nodes.size()) ? nodes[number].get() : nullptr; }
	int NodeCount() const { return static_cast<int>(nodes.size()); }
	unsigned FrameNumber() const { return number; }
	bool WasUpdated(const AnimNode& node) const { return node.place.lastUpdate == number && number > 0; }
	float DeltaTime() const { return deltaTime; }

	// For the editor. False when there is no such variable or the value does not fit.
	bool SetJson(std::string_view variable, const nlohmann::json& value);
	nlohmann::json GetJson(std::string_view variable) const;

protected:

	// For a derived class that keeps the variables of its graph as members: Update calls it first, with what it was given,
	// and it Sets them. Not called while there is no graph.
	virtual void BeforeUpdate(float deltaTime, const glm::mat4& world) {}

private:

	friend class MontageHandle;

	std::shared_ptr<const AnimGraphAsset> graph;
	std::vector<std::unique_ptr<AnimNode>> nodes;
	PoseLink output;
	std::vector<SlotPlay> slots;
	std::map<std::string, Pose> saved;

	AnimNotifies notifies;
	std::vector<AnimNotify> came;            // in the last Update
	std::vector<MontageEnd> endings;         // not told yet
	struct Listener { std::string name; NotifyListener begins, ends; };
	std::vector<std::shared_ptr<const Listener>> listeners;
	std::vector<std::shared_ptr<const std::function<void(const MontageEnd&)>>> endListeners;
	std::shared_ptr<AnimInstance*> self = std::make_shared<AnimInstance*>(this);   // for the handles

	struct Variable { AnimValue value; bool isSet = false; };
	std::vector<Variable> variables;         // as many as the graph has

	mutable std::vector<AnimValue> values;
	mutable std::vector<unsigned> valueFrames;

	unsigned number = 0, poseNumber = 0, lastId = 0;
	float deltaTime = 0.0f, sincePose = 0.0f;
	bool restarted = true;
	glm::mat4 world = glm::mat4(1.0f);
	Pose pose;

	RootMotion rootMoved;                    // not pulled yet
	bool rootMoves = false;                  // a slot says so
	bool rootGoesOn = false;                 // the last pose still moved: what eases out does so without a slot saying it

	AnimValue WorkOut(const AnimExpression& expression) const;
	void SetValue(std::string_view variable, ValueKind kind, const AnimValue& value);
	void SetName(std::string_view variable, std::string_view name);                    // of an enum's entry, a clip, a blend space
	const AnimValue* GetValue(std::string_view variable, ValueKind kind) const;        // null when it is of another kind
	std::string GetName(std::string_view variable) const;
	void Tell(std::string_view variable, const std::string& problem) const;
	void Tell(const std::string& problem) const;                                       // logged once
	int FindSlot(std::string_view name) const;
	SlotPlay* Find(unsigned id);
	MontageHandle HandleOf(unsigned id) const;
	MontageHandle Start(std::shared_ptr<const AnimMontage> montage, const std::string& name, const PlaySettings& settings, const std::string& problem);
	void End(SlotPlay& play, MontageEndReason reason, float after = 0.0f);
	void Advance(SlotPlay& play);
	void Travel(SlotPlay& play, float from, float to) const;   // adds what the root does between two times of the timeline
	void Show(SlotPlay& play);
	int NextSection(const SlotPlay& play) const;
	void Deliver();
	void RestorePlay(int slot, const nlohmann::json& saved);
};

nlohmann::json ValueToJson(const ValueType& type, const AnimValue& value, const AnimGraphAsset* graph);
bool ValueFromJson(const ValueType& type, const nlohmann::json& from, const AnimGraphAsset& graph, AnimValue& value);

// The C++ enums that ANIM_ENUM made: their entries are found in the graph by name, so the order may differ.
template<class T> concept NamedEnum = std::is_enum_v<T> && requires(T value) { AnimEnumOf(value); };

template<class T> void AnimInstance::Set(std::string_view variable, const T& value)
{
	if constexpr (std::is_same_v<T, bool>) SetValue(variable, ValueKind::Bool, AnimValue::Of(value));
	else if constexpr (std::is_integral_v<T>) SetValue(variable, ValueKind::Int, AnimValue::Of(static_cast<int>(value)));
	else if constexpr (std::is_floating_point_v<T>) SetValue(variable, ValueKind::Float, AnimValue::Of(static_cast<float>(value)));
	else if constexpr (std::is_same_v<T, glm::vec2>) SetValue(variable, ValueKind::Vec2, AnimValue::Of(value));
	else if constexpr (std::is_same_v<T, glm::vec3>) SetValue(variable, ValueKind::Vec3, AnimValue::Of(value));
	else if constexpr (std::is_convertible_v<const T&, std::string_view>) SetName(variable, value);
	else
	{
		static_assert(NamedEnum<T>, "a variable is a bool, a number, a vector or a name; an enum is declared with ANIM_ENUM(Name, First, Second)");
		const std::vector<std::string>& entries = AnimEnumOf(value).entries;
		const size_t entry = static_cast<size_t>(value);
		SetName(variable, entry < entries.size() ? std::string_view(entries[entry]) : std::string_view());
	}
}

template<class T> T AnimInstance::Get(std::string_view variable) const
{
	if constexpr (std::is_same_v<T, std::string>) return GetName(variable);
	else if constexpr (std::is_enum_v<T>)
	{
		static_assert(NamedEnum<T>, "an enum is declared with ANIM_ENUM(Name, First, Second)");
		return static_cast<T>(std::max(0, AnimEnumOf(T{}).Find(GetName(variable))));
	}
	else
	{
		static_assert(ValueOf<T>::Known, "a variable is a bool, a number, a vector or a name");
		T result{};
		if (const AnimValue* value = GetValue(variable, ValueOf<T>::Type().kind)) ValueOf<T>::Set(result, *value);
		return result;
	}
}
