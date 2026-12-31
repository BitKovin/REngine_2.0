#include "AnimInstance.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <set>
#include <utility>

#include "../Logger.hpp"
#include "Nodes.h"
#include "StateMachine.h"

// ---------------------------------------------------------------------------------------------------------------------
// Loading

AnimInstance::AnimInstance() = default;
AnimInstance::~AnimInstance() = default;

bool AnimInstance::Load(const std::string& path, const std::string& model)
{
	const std::shared_ptr<const AnimGraphAsset> loaded = AnimGraphAsset::Load(path, model);
	return loaded && Use(loaded);
}

bool AnimInstance::Use(std::shared_ptr<const AnimGraphAsset> next)
{
	if (next == nullptr || next->skeleton == nullptr) return false;

	std::vector<std::unique_ptr<AnimNode>> old = std::move(nodes);
	const std::vector<SlotPlay> oldSlots = std::move(slots);
	const std::shared_ptr<const AnimGraphAsset> oldGraph = graph;
	const bool sameModel = oldGraph && oldGraph->skeleton->model == next->skeleton->model;

	// By its name, as a clip or an entry can have another number now.
	std::vector<Variable> kept;
	for (const AnimVariable& variable : next->variables.all)
	{
		Variable& own = kept.emplace_back(Variable{ variable.start });
		const int before = oldGraph ? oldGraph->variables.Find(variable.name) : -1;
		if (before >= 0 && variables[before].isSet) own.isSet = ValueFromJson(variable.type, GetJson(variable.name), *next, own.value);
	}
	variables = std::move(kept);

	graph = std::move(next);
	if (sameModel) for (auto& [name, kept] : saved) kept = graph->skeleton->Taken(kept);
	nodes.clear();
	for (const auto& original : graph->nodes)
	{
		nodes.push_back(AnimRegistry::Find(original->TypeName())->clone(*original));
		nodes.back()->place.original = original.get();
	}

	const auto connect = [this](PoseLink& link) { link.node = link.target >= 0 ? nodes[link.target].get() : nullptr; };
	output = graph->output;
	connect(output);

	for (const auto& node : nodes)
	{
		AnimNode::Place& place = node->place;
		place.first = nullptr;
		AnimRegistry::ForFields(*node, [&](const AnimField& field, void* address, const std::string& path)
		{
			if (field.kind == FieldKind::Pose)
			{
				PoseLink& link = *static_cast<PoseLink*>(address);
				connect(link);
				if (place.first == nullptr) place.first = &link;
			}
			for (AnimNode::Input& input : place.inputs)
				if (input.path == path) input.field = address;
		});

		if (sameModel == false) continue;

		// The same node as before the change goes on with what it was doing.
		for (const auto& other : old)
		{
			if (other->place.id != place.id || std::string(other->TypeName()) != node->TypeName()) continue;
			for (const AnimOwner* owner : AnimRegistry::Find(node->TypeName())->owners)
				for (const AnimField& field : owner->fields)
					if (field.copy) field.copy(field.address(owner->cast(node.get())), field.address(owner->cast(other.get())));
			place.lastUpdate = other->place.lastUpdate;
			break;
		}
		node->Fit(*graph);
	}

	// What plays goes on in the slot of the same name, at the same time.
	notifies.EndAll();
	slots.assign(graph->slots.size(), {});
	for (size_t k = 0; k < oldSlots.size(); ++k)
	{
		if (oldSlots[k].montage == nullptr) continue;
		SlotPlay play = oldSlots[k];
		const auto slot = std::find(graph->slots.begin(), graph->slots.end(), oldGraph->slots[k]);
		const int clip = play.montage->isClip ? graph->skeleton->FindClip(play.montage->name) : -1, montage = play.montage->isClip ? -1 : graph->FindMontage(play.montage->name);
		if (sameModel == false || slot == graph->slots.end() || (clip < 0 && montage < 0))
		{
			if (play.over == false) End(play, MontageEndReason::Stopped), endings.back().slot = oldGraph->slots[k];
			continue;
		}
		const std::string section = play.montage->sections[play.section].name;
		play.montage = clip >= 0 ? AnimMontage::OfClip(*graph->skeleton, clip) : graph->montages[montage];
		play.time = std::min(play.time, play.montage->length);
		const int same = section.empty() ? -1 : play.montage->FindSection(section);
		play.section = same >= 0 && play.time >= play.montage->sections[same].start && play.time <= play.montage->sections[same].end ? same : play.montage->SectionAt(play.time);
		play.next = -2;
		Show(play);
		slots[slot - graph->slots.begin()] = std::move(play);
	}

	values.assign(graph->expressions.all.size(), {});
	valueFrames.assign(graph->expressions.all.size(), 0);
	restarted = true;
	pose = Pose();
	rootMoved = {};
	rootGoesOn = false;
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// One frame

void AnimInstance::Update(float delta, const glm::mat4& place)
{
	if (graph == nullptr) return;

	BeforeUpdate(std::max(0.0f, delta), place);

	++number;
	deltaTime = std::max(0.0f, delta);
	sincePose += deltaTime;
	world = place;
	for (SlotPlay& play : slots)
		if (play.over == false) Advance(play);

	AnimUpdate u;
	u.number = number;
	u.deltaTime = deltaTime;
	u.character = this;
	rootMoves = false;
	output.Update(u);

	// How much of the root motion shows is known only with the pose: every blend on the way has its share of it.
	if (rootMoves || rootGoesOn)
	{
		const RootMotion moved = GetPose().rootMotion;
		rootMoved = rootMoved * moved;
		rootGoesOn = moved.IsNone() == false;
	}
	Deliver();
}

MathHelper::Transform AnimInstance::PullRootMotion()
{
	const RootMotion moved = std::exchange(rootMoved, {});
	MathHelper::Transform result;
	result.Position = glm::mat3(world) * moved.move;
	result.RotationQuaternion = moved.turn;
	result.Rotation = MathHelper::ToYawPitchRoll(moved.turn);
	return result;
}

const Pose& AnimInstance::GetPose()
{
	if (graph == nullptr || (poseNumber == number && pose.Empty() == false)) return pose;

	AnimFrame frame;
	frame.number = number;
	frame.deltaTime = sincePose;
	frame.restarted = restarted || poseNumber + 1 != number;
	frame.skeleton = graph->skeleton.get();
	frame.world = world;
	frame.character = this;

	pose = output.Evaluate(frame);
	if (pose.kind != PoseKind::Whole) pose = Anim::ApplyAdditive(graph->skeleton->RestPose(), pose);
	poseNumber = number;
	sincePose = 0.0f;
	restarted = false;
	return pose;
}

void AnimInstance::SavePose(const std::string& name)
{
	Pose& kept = saved[name] = GetPose();
	kept.rootMotion = {};   // it is how the body lies, not a motion
}

void AnimInstance::SavePose(const std::string& name, const AnimationPose& from)
{
	if (graph) saved[name] = graph->skeleton->From(from);
}

const Pose* AnimInstance::SavedPose(const std::string& name) const
{
	const auto found = saved.find(name);
	return found != saved.end() && found->second.skeleton == graph->skeleton ? &found->second : nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Saving

nlohmann::json AnimInstance::Save() const
{
	if (graph == nullptr) return nullptr;

	nlohmann::json states = nlohmann::json::object(), plays = nlohmann::json::object(), poses = nlohmann::json::object();

	for (const auto& node : nodes)
	{
		if (node->place.lastUpdate == 0) continue;
		const nlohmann::json state = node->Save();
		if (state.empty() == false) states[node->place.id] = { { "shows", WasUpdated(*node) }, { "state", state } };
	}

	for (size_t i = 0; i < slots.size(); ++i)
	{
		const SlotPlay& play = slots[i];
		if (play.over || play.montage == nullptr) continue;

		const AnimMontage& montage = *play.montage;
		const PlaySettings& how = play.settings;
		nlohmann::json& own = plays[graph->slots[i]];
		own = { { "id", play.id }, { "name", montage.name }, { "isClip", montage.isClip }, { "time", play.time }, { "section", montage.sections[play.section].name },
			{ "begins", play.begins }, { "paused", play.paused }, { "follows", play.follows }, { "clock", play.clock },
			{ "speed", how.speed }, { "blendIn", how.blendIn }, { "blendOut", how.blendOut },
			{ "loop", how.loop }, { "hold", how.hold }, { "mirrored", how.mirrored }, { "rootMotion", how.rootMotion } };
		if (play.next >= 0) own["next"] = montage.sections[play.next].name;
		if (play.next == -1) own["next"] = nullptr;     // the game said that it ends after this section
	}

	for (const auto& [name, pose] : saved)
	{
		nlohmann::json& bones = poses[name];
		for (size_t i = 0; i < pose.local.size(); ++i)
		{
			const BoneTransform& bone = pose.local[i];
			bones[pose.skeleton->names[i]] = { bone.position.x, bone.position.y, bone.position.z, bone.rotation.w, bone.rotation.x, bone.rotation.y, bone.rotation.z,
				bone.scale.x, bone.scale.y, bone.scale.z };
		}
	}

	return { { "nodes", states }, { "slots", plays }, { "poses", poses } };
}

namespace
{
	// A part of what was saved, of the type that belongs there; else `otherwise`.
	template<class T> T SavedOr(const nlohmann::json& saved, const char* name, const T& otherwise)
	{
		const auto found = saved.find(name);
		if (found == saved.end()) return otherwise;
		if constexpr (std::is_same_v<T, bool>) return found->is_boolean() ? found->get<bool>() : otherwise;
		else if constexpr (std::is_arithmetic_v<T>) return found->is_number() ? found->get<T>() : otherwise;
		else if constexpr (std::is_same_v<T, std::string>) return found->is_string() ? found->get<std::string>() : otherwise;
		else return found->is_object() ? *found : otherwise;
	}
}

void AnimInstance::Restore(const nlohmann::json& from)
{
	if (graph == nullptr || from.is_object() == false) return;

	// Everything anew: what it did until now is over.
	for (SlotPlay& play : slots)
		if (play.over == false) End(play, MontageEndReason::Stopped);
	nodes.clear();
	slots.clear();
	saved.clear();
	Use(graph);

	// A node that was not shown begins anew when it is shown again, as it would have.
	number = 2;
	const nlohmann::json nothing = nlohmann::json::object();
	const nlohmann::json states = SavedOr(from, "nodes", nothing), plays = SavedOr(from, "slots", nothing), poses = SavedOr(from, "poses", nothing);
	for (const auto& node : nodes)
	{
		const nlohmann::json own = SavedOr(states, node->place.id.c_str(), nothing);
		if (own.empty()) continue;
		node->Restore(SavedOr(own, "state", nothing));
		node->Fit(*graph);
		node->place.lastUpdate = SavedOr(own, "shows", false) ? number : number - 1;
	}

	for (const auto& [slot, play] : plays.items())
		if (const int at = slot.empty() ? -1 : FindSlot(slot); at >= 0 && play.is_object()) RestorePlay(at, play);
	for (const auto& node : nodes)
		if (auto* slot = dynamic_cast<SlotNode*>(node.get()); slot && slot->slot >= 0 && slots[slot->slot].over == false) slot->shown = slots[slot->slot].id;   // it does not blend in again

	for (const auto& [name, bones] : poses.items())
	{
		Pose pose = graph->skeleton->RestPose();
		for (const auto& [bone, parts] : bones.items())
		{
			const int at = graph->skeleton->FindBone(bone);
			if (at < 0 || parts.is_array() == false || parts.size() != 10) continue;
			float part[10];
			for (int i = 0; i < 10; ++i) part[i] = parts[i].is_number() ? parts[i].get<float>() : 0.0f;
			pose.local[at] = { { part[0], part[1], part[2] }, glm::normalize(glm::quat(part[3], part[4], part[5], part[6])), { part[7], part[8], part[9] } };
		}
		saved[name] = std::move(pose);
	}

	// Until the next Update there is nothing to show yet.
	pose = graph->skeleton->RestPose();
	poseNumber = number;
	sincePose = 0.0f;
	restarted = true;
}

void AnimInstance::RestorePlay(int slot, const nlohmann::json& from)
{
	const std::string name = SavedOr(from, "name", std::string());
	const bool isClip = SavedOr(from, "isClip", false);
	const int number = isClip ? graph->skeleton->FindClip(name) : graph->FindMontage(name);
	const unsigned id = SavedOr(from, "id", 0u);
	lastId = std::max(lastId, id);
	if (number < 0 || id == 0) return;

	SlotPlay play;
	play.id = id;
	play.montage = isClip ? AnimMontage::OfClip(*graph->skeleton, number) : graph->montages[number];
	if (play.montage->length <= 0.0f) return;

	play.over = false;
	play.begins = SavedOr(from, "begins", false);
	play.paused = SavedOr(from, "paused", false);
	play.follows = SavedOr(from, "follows", false);
	play.clock = SavedOr(from, "clock", 0.0f);
	play.settings.slot = graph->slots[slot];
	play.settings.speed = SavedOr(from, "speed", 1.0f);
	play.settings.blendIn = SavedOr(from, "blendIn", 0.0f);
	play.settings.blendOut = SavedOr(from, "blendOut", 0.0f);
	play.settings.loop = SavedOr(from, "loop", false);
	play.settings.hold = SavedOr(from, "hold", false);
	play.settings.mirrored = SavedOr(from, "mirrored", false);
	play.settings.rootMotion = SavedOr(from, "rootMotion", true);

	// The montage may have been cut anew since then.
	play.time = std::clamp(SavedOr(from, "time", 0.0f), 0.0f, play.montage->length);
	const int same = play.montage->FindSection(SavedOr(from, "section", std::string()));
	play.section = same >= 0 && play.time >= play.montage->sections[same].start && play.time <= play.montage->sections[same].end ? same : play.montage->SectionAt(play.time);
	if (const auto next = from.find("next"); next != from.end())
	{
		const int named = next->is_string() ? play.montage->FindSection(next->get<std::string>()) : -1;
		if (named >= 0 || next->is_null()) play.next = named;
	}

	Show(play);
	slots[slot] = std::move(play);
}

// ---------------------------------------------------------------------------------------------------------------------
// Values

const AnimValue& AnimInstance::Value(int expression) const
{
	AnimValue& value = values[expression];
	if (valueFrames[expression] != number)
	{
		value = WorkOut(graph->expressions.all[expression]);
		valueFrames[expression] = number;
	}
	return value;
}

AnimValue AnimInstance::WorkOut(const AnimExpression& e) const
{
	const auto number3 = [this](int part) { return Value(part).vector; };
	const auto number1 = [this](int part) { return Value(part).vector.x; };
	const auto states = [this, &e]() -> const AnimStates* { return nodes[e.machine]->States(); };
	const bool whole = e.a >= 0 && graph->expressions.all[e.a].type.kind == ValueKind::Int;

	const auto compare = [&](auto test)
	{
		return AnimValue::Of(whole ? test(static_cast<float>(Value(e.a).number), static_cast<float>(Value(e.b).number)) : test(number1(e.a), number1(e.b)));
	};
	const auto same = [&]() { return Value(e.a) == Value(e.b); };

	switch (e.op)
	{
	case AnimOp::Constant: return e.constant;
	case AnimOp::Variable: return variables[e.index].value;
	case AnimOp::Not: return AnimValue::Of(Value(e.a).AsBool() == false);
	case AnimOp::Negate: return { -number3(e.a), -Value(e.a).number };
	case AnimOp::And: return AnimValue::Of(Value(e.a).AsBool() && Value(e.b).AsBool());
	case AnimOp::Or: return AnimValue::Of(Value(e.a).AsBool() || Value(e.b).AsBool());
	case AnimOp::Equal: return AnimValue::Of(same());
	case AnimOp::NotEqual: return AnimValue::Of(same() == false);
	case AnimOp::Less: return compare([](float a, float b) { return a < b; });
	case AnimOp::LessEqual: return compare([](float a, float b) { return a <= b; });
	case AnimOp::Greater: return compare([](float a, float b) { return a > b; });
	case AnimOp::GreaterEqual: return compare([](float a, float b) { return a >= b; });

	case AnimOp::Add:
		if (e.type.kind == ValueKind::Int) return AnimValue::Of(Value(e.a).number + Value(e.b).number);
		return { number3(e.a) + number3(e.b), 0 };
	case AnimOp::Subtract:
		if (e.type.kind == ValueKind::Int) return AnimValue::Of(Value(e.a).number - Value(e.b).number);
		return { number3(e.a) - number3(e.b), 0 };
	case AnimOp::Multiply:
	{
		if (e.type.kind == ValueKind::Int) return AnimValue::Of(Value(e.a).number * Value(e.b).number);
		const bool left = graph->expressions.all[e.a].type.kind == ValueKind::Float, right = graph->expressions.all[e.b].type.kind == ValueKind::Float;
		if (left) return { number1(e.a) * number3(e.b), 0 };
		if (right) return { number3(e.a) * number1(e.b), 0 };
		return { number3(e.a) * number3(e.b), 0 };
	}
	case AnimOp::Divide:
	{
		if (e.type.kind == ValueKind::Int) return AnimValue::Of(Value(e.b).number ? Value(e.a).number / Value(e.b).number : 0);
		const float by = number1(e.b);
		return { by != 0.0f ? number3(e.a) / by : glm::vec3(0.0f), 0 };
	}
	case AnimOp::Remainder:
		if (e.type.kind == ValueKind::Int) return AnimValue::Of(Value(e.b).number ? Value(e.a).number % Value(e.b).number : 0);
		return AnimValue::Of(number1(e.b) != 0.0f ? std::fmod(number1(e.a), number1(e.b)) : 0.0f);

	case AnimOp::Choose: return Value(Value(e.a).AsBool() ? e.b : e.c);
	case AnimOp::ToFloat: return AnimValue::Of(static_cast<float>(Value(e.a).number));
	case AnimOp::Part: return AnimValue::Of(number3(e.a)[e.index]);
	case AnimOp::Min: return AnimValue::Of(std::min(number1(e.a), number1(e.b)));
	case AnimOp::Max: return AnimValue::Of(std::max(number1(e.a), number1(e.b)));
	case AnimOp::Abs: return AnimValue::Of(std::abs(number1(e.a)));
	case AnimOp::Clamp: return AnimValue::Of(std::max(number1(e.b), std::min(number1(e.c), number1(e.a))));
	case AnimOp::Lerp: return AnimValue::Of(glm::mix(number1(e.a), number1(e.b), number1(e.c)));
	case AnimOp::Floor: return AnimValue::Of(std::floor(number1(e.a)));
	case AnimOp::Ceil: return AnimValue::Of(std::ceil(number1(e.a)));
	case AnimOp::Round: return AnimValue::Of(std::round(number1(e.a)));
	case AnimOp::Sqrt: return AnimValue::Of(std::sqrt(std::max(0.0f, number1(e.a))));
	case AnimOp::Sin: return AnimValue::Of(std::sin(number1(e.a)));
	case AnimOp::Cos: return AnimValue::Of(std::cos(number1(e.a)));
	case AnimOp::Sign: return AnimValue::Of(number1(e.a) > 0.0f ? 1.0f : number1(e.a) < 0.0f ? -1.0f : 0.0f);
	case AnimOp::Length: return AnimValue::Of(glm::length(number3(e.a)));
	case AnimOp::MakeVec2: return AnimValue::Of(glm::vec2(number1(e.a), number1(e.b)));
	case AnimOp::MakeVec3: return AnimValue::Of(glm::vec3(number1(e.a), number1(e.b), number1(e.c)));

	case AnimOp::Playing: return AnimValue::Of(slots[e.index].over == false);
	case AnimOp::Fired:
	{
		// Of the update before this one, for whoever asks: the clips of this one may not have been played yet.
		const std::string& name = graph->expressions.names[e.index];
		return AnimValue::Of(std::any_of(came.begin(), came.end(), [&](const AnimNotify& each) { return each.kind != AnimNotify::Kind::End && each.name == name; }));
	}
	case AnimOp::InRange: return AnimValue::Of(notifies.IsOpen(graph->expressions.names[e.index]));
	case AnimOp::SlotWeight:
		for (const auto& node : nodes)
			if (const auto* slot = dynamic_cast<const SlotNode*>(node.get()); slot && slot->slot == e.index) return AnimValue::Of(slot->Weight());
		return AnimValue::Of(0.0f);

	case AnimOp::TimeInState: return AnimValue::Of(states()->TimeInState(e.index));
	case AnimOp::TimeLeft:
	{
		const float left = states()->StateTimeLeft(e.index);
		return AnimValue::Of(left < 0.0f ? 1e6f : left);
	}
	case AnimOp::ClipEnds:
	{
		const float left = states()->StateTimeLeft(e.index);
		return AnimValue::Of(left >= 0.0f && left <= e.constant.AsFloat());
	}
	case AnimOp::TimeSince: return AnimValue::Of(states()->TimeSince(e.index));
	case AnimOp::StateWeight: return AnimValue::Of(states()->StateWeight(e.index));
	}
	return {};
}

// ---------------------------------------------------------------------------------------------------------------------
// Variables

// Once for all characters: a wrong name would be told every frame.
void AnimInstance::Tell(std::string_view variable, const std::string& problem) const
{
	Tell("variable \"" + std::string(variable) + "\": " + problem);
}

void AnimInstance::Tell(const std::string& problem) const
{
	static std::mutex mutex;
	static std::set<std::string> told;

	const std::string message = "[anim] " + (graph ? graph->name : std::string("no graph")) + ", " + problem;
	std::lock_guard lock(mutex);
	if (told.insert(message).second) Logger::Error("%s", message);
}

void AnimInstance::SetValue(std::string_view name, ValueKind kind, const AnimValue& value)
{
	const int number = graph ? graph->variables.Find(name) : -1;
	if (number < 0) return Tell(name, graph ? "there is none" + DidYouMean(std::string(name), graph->variables.Names()) : "set before a graph was loaded");

	const ValueType& type = graph->variables.all[number].type;
	if (type.kind == kind) variables[number] = { value, true };
	else if (type.kind == ValueKind::Float && kind == ValueKind::Int) variables[number] = { AnimValue::Of(static_cast<float>(value.number)), true };
	else Tell(name, "it is " + NameOf(type) + ", not " + NameOf({ kind }));
}

void AnimInstance::SetName(std::string_view name, std::string_view text)
{
	const int number = graph ? graph->variables.Find(name) : -1;
	if (number < 0) return Tell(name, graph ? "there is none" + DidYouMean(std::string(name), graph->variables.Names()) : "set before a graph was loaded");

	const ValueType& type = graph->variables.all[number].type;
	int found = -1;
	if (type.kind == ValueKind::Enum) found = type.of->Find(text);
	else if (type.kind == ValueKind::Clip) found = graph->skeleton->FindClip(text);
	else if (type.kind == ValueKind::BlendSpace) found = graph->FindBlendSpace(std::string(text));
	else return Tell(name, "it is " + NameOf(type) + ", not a name");

	if (found >= 0) variables[number] = { AnimValue::Of(found), true };
	else Tell(name, "it has no \"" + std::string(text) + "\"" + DidYouMean(std::string(text), type.kind == ValueKind::Enum ? type.of->entries : graph->NamesOf(type.kind)));
}

const AnimValue* AnimInstance::GetValue(std::string_view name, ValueKind kind) const
{
	const int number = graph ? graph->variables.Find(name) : -1;
	if (number >= 0 && graph->variables.all[number].type.kind == kind) return &variables[number].value;
	Tell(name, number < 0 ? "there is none" : "it is " + NameOf(graph->variables.all[number].type) + ", not " + NameOf({ kind }));
	return nullptr;
}

std::string AnimInstance::GetName(std::string_view name) const
{
	const nlohmann::json value = GetJson(name);
	if (value.is_string()) return value.get<std::string>();
	if (Has(name) == false) Tell(name, "there is none");
	return {};
}

bool AnimInstance::SetJson(std::string_view name, const nlohmann::json& value)
{
	const int number = graph ? graph->variables.Find(name) : -1;
	AnimValue to;
	if (number < 0 || ValueFromJson(graph->variables.all[number].type, value, *graph, to) == false) return false;
	variables[number] = { to, true };
	return true;
}

nlohmann::json AnimInstance::GetJson(std::string_view name) const
{
	const int number = graph ? graph->variables.Find(name) : -1;
	return number < 0 ? nlohmann::json(nullptr) : ValueToJson(graph->variables.all[number].type, variables[number].value, graph.get());
}

bool ValueFromJson(const ValueType& type, const nlohmann::json& from, const AnimGraphAsset& graph, AnimValue& value)
{
	switch (type.kind)
	{
	case ValueKind::Bool:
		if (from.is_boolean()) value = AnimValue::Of(from.get<bool>());
		return from.is_boolean();
	case ValueKind::Int:
		if (from.is_number()) value = AnimValue::Of(from.get<int>());
		return from.is_number();
	case ValueKind::Float:
		if (from.is_number()) value = AnimValue::Of(from.get<float>());
		return from.is_number();
	case ValueKind::Vec2:
	case ValueKind::Vec3:
	{
		const size_t count = type.kind == ValueKind::Vec2 ? 2 : 3;
		if (from.is_array() == false || from.size() != count) return false;
		AnimValue read;
		for (size_t i = 0; i < count; ++i)
		{
			if (from[i].is_number() == false) return false;
			read.vector[static_cast<int>(i)] = from[i].get<float>();
		}
		value = read;
		return true;
	}
	case ValueKind::Enum:
	case ValueKind::Clip:
	case ValueKind::BlendSpace:
	{
		if (from.is_null() && type.kind != ValueKind::Enum) { value = AnimValue::Of(-1); return true; }
		if (from.is_string() == false) return false;
		const std::string name = from.get<std::string>();
		const int found = type.kind == ValueKind::Enum ? (type.of ? type.of->Find(name) : -1) : type.kind == ValueKind::Clip ? graph.skeleton->FindClip(name) : graph.FindBlendSpace(name);
		if (found >= 0) value = AnimValue::Of(found);
		return found >= 0;
	}
	default: return false;
	}
}

nlohmann::json ValueToJson(const ValueType& type, const AnimValue& value, const AnimGraphAsset* graph)
{
	const auto round = [](float number) { return std::isfinite(number) ? std::round(number * 1000.0) / 1000.0 : 0.0; };
	switch (type.kind)
	{
	case ValueKind::Bool: return value.AsBool();
	case ValueKind::Int: return value.number;
	case ValueKind::Float: return round(value.vector.x);
	case ValueKind::Vec2: return { round(value.vector.x), round(value.vector.y) };
	case ValueKind::Vec3: return { round(value.vector.x), round(value.vector.y), round(value.vector.z) };
	case ValueKind::Enum:
		if (type.of && value.number >= 0 && value.number < static_cast<int>(type.of->entries.size())) return type.of->entries[value.number];
		return value.number;
	case ValueKind::Clip:
	case ValueKind::BlendSpace:
	case ValueKind::Mask:
		return graph && value.number >= 0 ? nlohmann::json(graph->NameOf(type.kind, value.number)) : nlohmann::json(nullptr);
	default: return nullptr;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Montages in slots

int AnimInstance::FindSlot(std::string_view name) const
{
	if (graph == nullptr || graph->slots.empty()) return -1;
	if (name.empty()) return 0;
	const auto found = std::find(graph->slots.begin(), graph->slots.end(), name);
	return found == graph->slots.end() ? -1 : static_cast<int>(found - graph->slots.begin());
}

MontageHandle AnimInstance::HandleOf(unsigned id) const
{
	MontageHandle handle;
	handle.id = id;
	handle.anim = self;
	return handle;
}

MontageHandle AnimInstance::Play(const std::string& name, const PlaySettings& settings)
{
	const int number = graph ? graph->FindMontage(name) : -1;
	if (number >= 0) return Start(graph->montages[number], name, settings, "");
	if (graph == nullptr) return Start(nullptr, name, settings, "played before a graph was loaded");
	return Start(nullptr, name, settings, "no montage \"" + name + "\"" + (graph->skeleton->FindClip(name) >= 0 ? ". There is a clip of that name: PlayClip" : DidYouMean(name, graph->MontageNames())));
}

MontageHandle AnimInstance::PlayClip(const std::string& name, const PlaySettings& settings)
{
	const int number = graph ? graph->skeleton->FindClip(name) : -1;
	if (number >= 0) return Start(AnimMontage::OfClip(*graph->skeleton, number), name, settings, "");
	if (graph == nullptr) return Start(nullptr, name, settings, "played before a graph was loaded");
	return Start(nullptr, name, settings, "no clip \"" + name + "\"" + DidYouMean(name, graph->NamesOf(ValueKind::Clip)));
}

MontageHandle AnimInstance::Start(std::shared_ptr<const AnimMontage> montage, const std::string& name, const PlaySettings& settings, const std::string& problem)
{
	const std::string slotName = settings.slot.empty() && montage ? montage->slot : settings.slot;
	const int slot = FindSlot(slotName);
	const int section = montage == nullptr || settings.section.empty() ? 0 : montage->FindSection(settings.section);

	std::string wrong = problem;
	if (wrong.empty() && slot < 0) wrong = graph->slots.empty() ? "the graph has no slot" : "no slot \"" + slotName + "\"" + DidYouMean(slotName, graph->slots);
	else if (wrong.empty() && section < 0) wrong = "no section \"" + settings.section + "\"" + DidYouMean(settings.section, montage->SectionNames());
	else if (wrong.empty() && montage->length <= 0.0f) wrong = "it has nothing to play";
	if (wrong.empty() == false)
	{
		Tell("playing \"" + name + "\": " + wrong);

		// Whoever waits for its end is not left waiting.
		const unsigned id = ++lastId;
		endings.push_back({ HandleOf(id), name, slotName, MontageEndReason::NotStarted });
		notifies.Ended(id, -1.0f);
		return {};
	}

	SlotPlay& play = slots[slot];
	if (play.over == false) End(play, MontageEndReason::Replaced, -1.0f);

	const bool mirroredAbove = play.mirroredAbove;
	play = SlotPlay();
	play.id = ++lastId;
	play.montage = std::move(montage);
	play.settings = settings;
	play.settings.hold = settings.hold || play.montage->hold;
	play.section = section;
	play.over = false;
	play.begins = true;
	play.mirroredAbove = mirroredAbove;

	const AnimMontage::Section& first = play.montage->sections[section];
	const bool fromEnd = play.Speed() < 0.0f && settings.start <= 0.0f;
	play.time = fromEnd ? first.end : std::min(first.start + std::max(0.0f, settings.start), play.montage->length);
	if (fromEnd == false && settings.start > 0.0f) play.section = play.montage->SectionAt(play.time);

	for (const auto& node : graph->nodes)
		if (const auto* own = dynamic_cast<const SlotNode*>(node.get()); own && own->slot == slot)
		{
			if (settings.blendIn < 0.0f) play.settings.blendIn = play.montage->blendIn >= 0.0f ? play.montage->blendIn : own->blendIn;
			if (settings.blendOut < 0.0f) play.settings.blendOut = play.montage->blendOut >= 0.0f ? play.montage->blendOut : own->blendOut;
			break;
		}

	Show(play);
	return HandleOf(play.id);
}

void AnimInstance::End(SlotPlay& play, MontageEndReason reason, float after)
{
	play.over = true;
	const auto slot = &play >= slots.data() && &play < slots.data() + slots.size() ? graph->slots[&play - slots.data()] : std::string();
	notifies.Left(&play, after);
	endings.push_back({ HandleOf(play.id), play.montage->name, slot, reason });
	notifies.Ended(play.id, after);
}

// Where it goes from the end of its section; backwards, from its start.
int AnimInstance::NextSection(const SlotPlay& play) const
{
	const AnimMontage& montage = *play.montage;
	const int last = static_cast<int>(montage.sections.size()) - 1;
	if (play.next != -2) return play.next;

	int next = montage.sections[play.section].next;
	if (play.Speed() < 0.0f && next != play.section) next = play.section - 1;
	if (next < 0 && play.settings.loop) next = play.Speed() < 0.0f ? last : 0;
	return next;
}

// What it shows at its time.
void AnimInstance::Show(SlotPlay& play)
{
	const AnimMontage& montage = *play.montage;
	const int piece = montage.PieceAt(play.time);
	if (piece < 0) return;

	if (play.piece >= 0 && piece != play.piece && montage.GoesOn(play.piece, piece) == false) ++play.cuts;
	const AnimMontage::Piece& of = montage.pieces[piece];
	const AnimMontage::Section& section = montage.sections[play.section];
	play.piece = piece;
	play.clip = of.clip;
	play.clipTime = montage.TimeIn(piece, play.time);
	play.pace = play.paused || play.follows ? 0.0f : of.rate * play.Speed();
	play.loops = NextSection(play) == play.section && of.start == section.start && std::abs(of.end - section.end) < 0.001f && of.from <= 0.0f && of.to >= graph->skeleton->clips[of.clip].length - 0.001f;
}

void AnimInstance::Advance(SlotPlay& play)
{
	const AnimMontage& montage = *play.montage;
	const AnimNotifies::Player player{ &play, &montage.marks, 1.0f, play.mirroredAbove != play.settings.mirrored };
	bool begins = std::exchange(play.begins, false);
	play.moved = {};
	play.movedIn = number;

	if (play.follows)
	{
		const float to = std::clamp(play.clock, 0.0f, montage.length);
		if (to >= play.time) notifies.Went(player, { play.time, to, begins, true, 0.0f, 0.0f, deltaTime > 0.0f ? (to - play.time) / deltaTime : 1.0f });
		Travel(play, play.time, to);
		play.time = to;
		play.section = montage.SectionAt(to);
		notifies.IsAt(player, to, deltaTime);
		Show(play);
		if (play.clock >= montage.length && play.settings.hold == false) End(play, MontageEndReason::Finished, deltaTime);
		return;
	}

	const bool back = play.Speed() < 0.0f;
	const float pace = std::abs(play.Speed());
	const float out = std::min(play.settings.blendOut * pace, montage.length * 0.5f);
	float left = play.paused ? 0.0f : deltaTime * pace, after = 0.0f;

	for (int hops = 0; hops < 64; ++hops)
	{
		const AnimMontage::Section& section = montage.sections[play.section];
		const int next = NextSection(play);
		const float edge = back ? section.start : section.end, room = std::max(0.0f, back ? play.time - edge : edge - play.time);
		const bool reaches = left >= room;

		// It ends with its blend out: what lies in there comes now, as it is not shown any more.
		if (next < 0 && play.settings.hold == false && play.paused == false && pace > 0.0f && room - left <= out)
		{
			const float shown = std::max(0.0f, room - out);
			const float at = back ? play.time - shown : play.time + shown;
			const float leaves = notifies.Went(player, { play.time, at, begins, true, 0.0f, after, pace });
			notifies.Went(player, { at, edge, false, true, 0.0f, leaves, 1e9f });
			Travel(play, play.time, at);
			play.time = at;
			Show(play);
			End(play, MontageEndReason::Finished, leaves);
			return;
		}

		const bool follows = next >= 0 && (back ? montage.sections[next].end == section.start : montage.sections[next].start == section.end) && next != play.section;
		const float to = reaches ? edge : back ? play.time - left : play.time + left;
		after = notifies.Went(player, { play.time, to, begins, reaches == false || next < 0 || follows || back || edge >= montage.length, reaches && next == play.section && section.start <= 0.0f && section.end >= montage.length ? montage.length : 0.0f, after, std::max(0.001f, pace) });
		Travel(play, play.time, to);
		play.time = to;
		if (reaches == false || next < 0) break;

		left -= room;
		begins = follows == false;
		if (begins)
		{
			play.time = back ? montage.sections[next].end : montage.sections[next].start;
			if (play.loops == false) ++play.cuts, play.piece = montage.PieceAt(play.time);
		}
		play.section = next;
		play.next = -2;
	}

	notifies.IsAt(player, play.time, deltaTime);
	Show(play);
}

// Clip by clip, as the way goes: from one to the next is a cut, which moves nothing. Neither does a jump, which is no way.
void AnimInstance::Travel(SlotPlay& play, float from, float to) const
{
	if (play.MovesRoot() == false || from == to) return;

	const AnimMontage& montage = *play.montage;
	const int count = static_cast<int>(montage.pieces.size());
	for (int k = 0; k < count; ++k)
	{
		const int i = to < from ? count - 1 - k : k;
		const AnimMontage::Piece& piece = montage.pieces[i];
		if (piece.clip < 0) continue;
		const float a = std::clamp(from, piece.start, piece.end), b = std::clamp(to, piece.start, piece.end);
		if (a != b) play.moved = play.moved * graph->skeleton->RootMoved(piece.clip, montage.TimeIn(i, a), montage.TimeIn(i, b));
	}
}

void AnimInstance::Stop(std::string_view name, float blendOut)
{
	for (const SlotPlay& play : slots)
		if (play.over == false && play.montage->name == name) HandleOf(play.id).Stop(blendOut);
}

void AnimInstance::StopSlot(std::string_view name, float blendOut)
{
	PlayingIn(name).Stop(blendOut);
}

bool AnimInstance::IsPlaying(std::string_view name) const
{
	return std::any_of(slots.begin(), slots.end(), [&](const SlotPlay& play) { return play.over == false && play.montage->name == name; });
}

bool AnimInstance::IsSlotBusy(std::string_view name) const
{
	const int slot = FindSlot(name);
	return slot >= 0 && slots[slot].over == false;
}

MontageHandle AnimInstance::PlayingIn(std::string_view name) const
{
	const int slot = FindSlot(name);
	return slot >= 0 && slots[slot].over == false ? HandleOf(slots[slot].id) : MontageHandle();
}

float AnimInstance::ClipLength(const std::string& clip) const
{
	const int number = graph ? graph->skeleton->FindClip(clip) : -1;
	return number >= 0 ? graph->skeleton->clips[number].length : 0.0f;
}

float AnimInstance::MontageLength(const std::string& montage) const
{
	const int number = graph ? graph->FindMontage(montage) : -1;
	return number >= 0 ? graph->montages[number]->length : 0.0f;
}

// ---------------------------------------------------------------------------------------------------------------------
// MontageHandle

AnimInstance::SlotPlay* AnimInstance::Find(unsigned id)
{
	for (SlotPlay& play : slots)
		if (id != 0 && play.id == id && play.over == false) return &play;
	return nullptr;
}

namespace
{
	AnimInstance* Alive(const std::weak_ptr<AnimInstance*>& anim)
	{
		const auto kept = anim.lock();
		return kept ? *kept : nullptr;
	}
}

#define PLAY_OR(otherwise) \
	AnimInstance* const of = Alive(anim); \
	AnimInstance::SlotPlay* const play = of ? of->Find(id) : nullptr; \
	if (play == nullptr) return otherwise

bool MontageHandle::IsPlaying() const { PLAY_OR(false); return true; }
float MontageHandle::Time() const { PLAY_OR(0.0f); return play->time; }
std::string MontageHandle::Section() const { PLAY_OR({}); return play->montage->sections[play->section].name; }

float MontageHandle::RemainingTime() const
{
	PLAY_OR(0.0f);
	const float pace = std::abs(play->Speed());
	if (pace <= 0.0f || play->settings.hold) return 1e6f;

	AnimInstance::SlotPlay walk = *play;
	float all = 0.0f;
	for (size_t i = 0; i <= walk.montage->sections.size(); ++i)
	{
		const AnimMontage::Section& section = walk.montage->sections[walk.section];
		all += walk.Speed() < 0.0f ? walk.time - section.start : section.end - walk.time;
		const int next = of->NextSection(walk);
		if (next < 0) return std::max(0.0f, all - std::min(walk.settings.blendOut * pace, walk.montage->length * 0.5f)) / pace;
		walk.section = next;
		walk.time = walk.Speed() < 0.0f ? walk.montage->sections[next].end : walk.montage->sections[next].start;
		walk.next = -2;
	}
	return 1e6f;
}

float MontageHandle::TimeOf(std::string_view notify) const
{
	PLAY_OR(-1.0f);
	const float pace = std::abs(play->Speed()), ends = RemainingTime();
	const bool mirrored = play->mirroredAbove != play->settings.mirrored, back = play->Speed() < 0.0f;
	if (pace <= 0.0f) return -1.0f;

	AnimInstance::SlotPlay walk = *play;
	float before = 0.0f;
	bool begins = walk.begins;
	for (size_t i = 0; i <= walk.montage->sections.size(); ++i)
	{
		const AnimMontage::Section& section = walk.montage->sections[walk.section];
		const float edge = back ? section.start : section.end;
		const int next = of->NextSection(walk);
		float nearest = -1.0f;
		for (const AnimMark& mark : walk.montage->marks)
		{
			if ((mirrored ? OtherSideOf(mark.name) : mark.name) != notify) continue;
			const float away = back ? walk.time - (mark.lasts ? mark.end : mark.start) : mark.start - walk.time;
			const float room = std::abs(edge - walk.time);
			if ((away > 0.0f || (begins && away >= 0.0f)) && (away < room || (away <= room && next < 0)) && (nearest < 0.0f || away < nearest)) nearest = away;
		}
		if (nearest >= 0.0f) return std::min((before + nearest) / pace, ends);

		before += std::abs(edge - walk.time);
		if (next < 0) break;
		walk.section = next;
		walk.time = back ? walk.montage->sections[next].end : walk.montage->sections[next].start;
		walk.next = -2;
		begins = true;
	}
	return -1.0f;
}

bool MontageHandle::JumpTo(std::string_view section)
{
	PLAY_OR(false);
	const int number = play->montage->FindSection(section);
	if (number < 0) return of->Tell("montage \"" + play->montage->name + "\": no section \"" + std::string(section) + "\"" + DidYouMean(std::string(section), play->montage->SectionNames())), false;

	play->section = number;
	play->next = -2;
	play->time = play->clock = play->Speed() < 0.0f ? play->montage->sections[number].end : play->montage->sections[number].start;
	play->piece = play->montage->PieceAt(play->time);
	play->begins = true;
	++play->cuts;
	of->Show(*play);
	return true;
}

bool MontageHandle::GoOnWith(std::string_view section)
{
	PLAY_OR(false);
	const int number = section.empty() ? -1 : play->montage->FindSection(section);
	if (number < 0 && section.empty() == false) return of->Tell("montage \"" + play->montage->name + "\": no section \"" + std::string(section) + "\"" + DidYouMean(std::string(section), play->montage->SectionNames())), false;
	play->next = number;
	return true;
}

void MontageHandle::SetSpeed(float speed) { PLAY_OR(); play->settings.speed = speed; }
void MontageHandle::Pause() { PLAY_OR(); play->paused = true; }
void MontageHandle::Resume() { PLAY_OR(); play->paused = play->follows = false; }
void MontageHandle::FollowClock(float seconds) { PLAY_OR(); play->follows = true; play->clock = seconds; }

void MontageHandle::Stop(float blendOut)
{
	PLAY_OR();
	if (blendOut >= 0.0f) play->settings.blendOut = blendOut;
	of->End(*play, MontageEndReason::Stopped, -1.0f);
}

#undef PLAY_OR

// ---------------------------------------------------------------------------------------------------------------------
// Notifies

void AnimInstance::OnNotify(const std::string& name, NotifyListener listener)
{
	listeners.push_back(std::make_shared<const Listener>(Listener{ name, std::move(listener), nullptr }));
}

void AnimInstance::OnNotifyRange(const std::string& name, NotifyListener begins, NotifyListener ends)
{
	listeners.push_back(std::make_shared<const Listener>(Listener{ name, std::move(begins), std::move(ends) }));
}

void AnimInstance::OnMontageEnd(std::function<void(const MontageEnd&)> listener)
{
	endListeners.push_back(std::make_shared<const std::function<void(const MontageEnd&)>>(std::move(listener)));
}

// A listener may play, stop, listen or load another graph: nothing it can change is held on to here. What it starts or stops
// is told after the next Update.
void AnimInstance::Deliver()
{
	const std::vector<AnimNotifies::Told> told = notifies.Take();
	const std::vector<MontageEnd> ended = std::exchange(endings, {});
	const auto heard = listeners;
	const auto heardEnds = endListeners;

	came.clear();
	for (const AnimNotifies::Told& each : told)
		if (each.montage == 0) came.push_back(each.notify);

	for (const AnimNotifies::Told& each : told)
	{
		if (each.montage != 0)
		{
			for (const MontageEnd& end : ended)
				if (end.montage.Id() == each.montage)
					for (const auto& listener : heardEnds) (*listener)(end);
			continue;
		}

		const bool isEnd = each.notify.kind == AnimNotify::Kind::End, isMoment = each.notify.kind == AnimNotify::Kind::Moment;
		for (const auto& listener : heard)
		{
			if (listener->name.empty() == false && listener->name != each.notify.name) continue;
			if (isEnd) { if (listener->ends) listener->ends(each.notify); }
			else if (listener->begins && (isMoment == false || listener->ends == nullptr)) listener->begins(each.notify);
		}
	}
}
