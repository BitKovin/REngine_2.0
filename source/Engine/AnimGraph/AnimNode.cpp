#include "AnimNode.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "AnimInstance.h"

int BoneRef::In(const Pose& pose) const
{
	if (known != pose.skeleton.get())
	{
		known = pose.skeleton.get();
		index = known ? known->FindBone(name) : -1;
	}
	return index;
}

// ---------------------------------------------------------------------------------------------------------------------
// Names

AnimEnum MakeAnimEnum(const char* name, const char* entries)
{
	AnimEnum result;
	result.name = name;

	std::string word;
	for (const char* c = entries;; ++c)
	{
		if (*c == ',' || *c == 0)
		{
			if (word.empty() == false) result.entries.push_back(word);
			word.clear();
			if (*c == 0) break;
		}
		else if (std::isalnum(static_cast<unsigned char>(*c)) || *c == '_') word += *c;
	}
	return result;
}

int AnimEnum::Find(std::string_view entry) const
{
	const auto found = std::find(entries.begin(), entries.end(), entry);
	return found == entries.end() ? -1 : static_cast<int>(found - entries.begin());
}

std::string NameOf(const ValueType& type)
{
	switch (type.kind)
	{
	case ValueKind::Bool: return "bool";
	case ValueKind::Int: return "int";
	case ValueKind::Float: return "float";
	case ValueKind::Vec2: return "vec2";
	case ValueKind::Vec3: return "vec3";
	case ValueKind::Enum: return type.of ? type.of->name : "enum";
	case ValueKind::Clip: return "clip";
	case ValueKind::BlendSpace: return "blend space";
	case ValueKind::Mask: return "mask";
	default: return "nothing";
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Fields

void AnimOwner::Add(AnimField&& field)
{
	const auto place = std::upper_bound(fields.begin(), fields.end(), field.line, [](int line, const AnimField& other) { return line < other.line; });
	fields.insert(place, std::move(field));
}

const AnimField* AnimOwner::Find(const std::string& field) const
{
	for (const AnimField& each : fields)
		if (each.name == field) return &each;
	return nullptr;
}

std::map<std::string, AnimNodeType>& AnimRegistry::Types()
{
	static std::map<std::string, AnimNodeType> types;
	return types;
}

std::vector<AnimOwner*>& AnimRegistry::Owners()
{
	static std::vector<AnimOwner*> owners;
	return owners;
}

const AnimNodeType* AnimRegistry::Find(const std::string& name)
{
	auto& types = Types();
	const auto found = types.find(name);
	if (found == types.end()) return nullptr;

	// Which classes with fields it derives from is asked of a node once: the class itself first.
	AnimNodeType& type = found->second;
	if (type.owners.empty())
	{
		const std::unique_ptr<AnimNode> node = type.create();
		for (const AnimOwner* owner : Owners())
			if (owner->cast(node.get()))
				type.owners.insert(owner->name == name ? type.owners.begin() : type.owners.end(), owner);
	}
	return &type;
}

namespace
{
	void VisitFields(const AnimOwner& owner, void* self, const std::string& prefix, const std::function<void(const AnimField&, void*, const std::string&)>& visit)
	{
		for (const AnimField& field : owner.fields)
		{
			void* address = field.address(self);
			const std::string path = prefix + field.name;
			visit(field, address, path);

			if (field.structure == nullptr) continue;
			if (field.isList == false) VisitFields(*field.structure, address, path + ".", visit);
			else
				for (size_t i = 0; i < field.count(address); ++i)
					VisitFields(*field.structure, field.at(address, i), path + "." + std::to_string(i) + ".", visit);
		}
	}
}

void AnimRegistry::ForFields(AnimNode& node, const std::function<void(const AnimField&, void*, const std::string&)>& visit)
{
	const AnimNodeType* type = Find(node.TypeName());
	for (const AnimOwner* owner : type->owners)
		VisitFields(*owner, owner->cast(&node), "", visit);
}

// ---------------------------------------------------------------------------------------------------------------------
// Nodes

void AnimNode::StartOver()
{
	if (place.original == nullptr) return;

	for (const AnimOwner* owner : AnimRegistry::Find(TypeName())->owners)
	{
		void* self = owner->cast(this);
		void* fresh = owner->cast(const_cast<AnimNode*>(place.original));
		for (const AnimField& field : owner->fields)
			if (field.copy) field.copy(field.address(self), field.address(fresh));
	}
}

nlohmann::json AnimNode::Save() const
{
	nlohmann::json saved = nlohmann::json::object();
	for (const AnimOwner* owner : AnimRegistry::Find(TypeName())->owners)
	{
		void* self = owner->cast(const_cast<AnimNode*>(this));
		for (const AnimField& field : owner->fields)
			if (field.save) saved[field.name] = field.save(field.address(self));
	}
	return saved;
}

void AnimNode::Restore(const nlohmann::json& saved)
{
	// The node may have been written anew since the game was saved.
	const auto fits = [](const nlohmann::json& kept, const nlohmann::json& now)
	{
		if (now.is_number()) return kept.is_number();
		if (now.is_array()) return kept.is_array() && std::all_of(kept.begin(), kept.end(), [](const nlohmann::json& each) { return each.is_number(); });
		return kept.type() == now.type();
	};

	for (const AnimOwner* owner : AnimRegistry::Find(TypeName())->owners)
	{
		void* self = owner->cast(this);
		for (const AnimField& field : owner->fields)
		{
			if (field.save == nullptr) continue;
			void* own = field.address(self);
			const auto kept = saved.find(field.name);
			if (kept != saved.end() && fits(*kept, field.save(own))) field.restore(own, *kept);
		}
	}
}

void PoseLink::Update(const AnimUpdate& u)
{
	if (node == nullptr || u.weight <= 0.001f) return;

	AnimNode::Place& place = node->place;
	if (place.muted)
	{
		place.lastUpdate = u.number;
		if (place.first) place.first->Update(u);
		return;
	}

	// Of two nodes that take its pose, the first one updates it.
	if (place.lastUpdate == u.number)
	{
		place.weight = std::max(place.weight, u.weight);
		return;
	}

	// The branch was off and is on again.
	if (place.lastUpdate != 0 && place.lastUpdate + 1 != u.number && u.goesOn == false && node->GoesOn() == false) node->StartOver();

	place.lastUpdate = u.number;
	place.weight = u.weight;
	for (const AnimNode::Input& input : place.inputs)
		input.set(input.field, u.character->Value(input.expression));

	node->Update(u);
}

Pose PoseLink::Evaluate(const AnimFrame& frame) const
{
	if (node == nullptr) return frame.skeleton->RestPose();

	AnimNode::Place& place = node->place;
	if (place.muted) return place.first ? place.first->Evaluate(frame) : frame.skeleton->RestPose();
	if (place.shared && place.lastEvaluate == frame.number && place.kept.Empty() == false) return place.kept;

	// It is told when it gave no pose last frame, so that nothing eases in from an old value.
	AnimFrame own = frame;
	own.restarted = frame.restarted || place.lastEvaluate + 1 != frame.number;
	place.lastEvaluate = frame.number;

	Pose pose = node->Evaluate(own);
	if (place.shared) place.kept = pose;
	return pose;
}

float PoseLink::TimeLeft() const
{
	if (node == nullptr) return -1.0f;
	if (node->place.muted) return node->place.first ? node->place.first->TimeLeft() : -1.0f;
	return node->TimeLeft();
}

// ---------------------------------------------------------------------------------------------------------------------
// Parts

float ApplyCurve(BlendCurve curve, float share)
{
	share = std::clamp(share, 0.0f, 1.0f);
	switch (curve)
	{
	case BlendCurve::Smooth: return share * share * (3.0f - 2.0f * share);
	case BlendCurve::EaseIn: return share * share;
	case BlendCurve::EaseOut: return share * (2.0f - share);
	default: return share;
	}
}

float Anim::Follow(float from, float to, float time, float deltaTime)
{
	return time <= 0.0f ? to : to + (from - to) * std::exp(-3.0f * deltaTime / time);
}

float Anim::Fade(float from, float to, float time, float deltaTime)
{
	if (time <= 0.0f) return to;
	const float step = deltaTime / time;
	return from < to ? std::min(to, from + step) : std::max(to, from - step);
}

void PoseSwitch::Start(int old, float blendTime, const BlendStyle& style, const AnimInstance& character)
{
	speeds.clear();
	if (style.fasterBones.index >= 0)
		for (float weight : character.Graph()->masks[style.fasterBones.index].weights) speeds.push_back(1.0f + weight);

	const bool busy = crossFade && time < seconds;
	crossFade = style.kind == BlendKind::CrossFade && blendTime > 0.0f;
	curve = style.curve;
	seconds = blendTime;
	time = 0.0f;
	rootTime = 0.0f;
	heldPace = pace;
	from = -1;
	frozen = false;

	if (crossFade == false)
	{
		smoother.Start(blendTime, speeds.empty() ? nullptr : &speeds);
		return;
	}

	// In the middle of another cross-fade the pose as it is now fades out: there is no input that has it.
	smoother.Start(0.0f);
	if (busy)
	{
		held = last;
		frozen = true;
	}
	else from = old;
}

void PoseSwitch::Update(float deltaTime)
{
	// Also off screen, where nobody asks for a pose.
	time += deltaTime;
	rootTime = std::min(rootTime + deltaTime, seconds);
	if (time < seconds) return;

	time = seconds;
	from = -1;
	frozen = false;
}

float PoseSwitch::Share() const
{
	const float share = seconds > 0.0f ? std::min(1.0f, time / seconds) : 1.0f;
	return crossFade ? ApplyCurve(curve, share) : share;
}

Pose PoseSwitch::Apply(Pose shown, const Pose& fading, const AnimFrame& frame, const RootMotion* old)
{
	const RootMotion own = shown.rootMotion;
	if (frame.restarted)
	{
		pace = heldPace = {};
		last = Pose();
		if (crossFade) time = seconds;
	}

	if (crossFade && time < seconds)
	{
		const Pose& old = frozen ? held : fading;
		if (old.Empty() == false)
		{
			std::vector<float> weights(shown.local.size());
			for (size_t i = 0; i < weights.size(); ++i)
				weights[i] = ApplyCurve(curve, time / seconds * (speeds.empty() ? 1.0f : speeds[i]));
			shown = Anim::BlendBones(old, shown, weights);
		}
	}

	shown = smoother.Apply(std::move(shown), frame);

	// Root motion is how fast something goes: it is mixed, never carried on like a pose that eases out.
	const float deltaTime = frame.character->DeltaTime();
	const int root = shown.skeleton ? shown.skeleton->rootBone : -1;
	shown.rootMotion = own;
	if (root >= 0 && rootTime < seconds)
	{
		float share = rootTime / seconds * (speeds.empty() ? 1.0f : speeds[root]);
		share = crossFade ? ApplyCurve(curve, share) : std::min(1.0f, share);
		const RootMotion before = old ? *old : crossFade && frozen == false && fading.Empty() == false ? fading.rootMotion : heldPace.Times(deltaTime);
		shown.rootMotion = RootMotion::Mix(before, own, share);
	}
	if (deltaTime > 1e-6f) pace = shown.rootMotion.Times(1.0f / deltaTime);

	if (crossFade) last = shown;
	return shown;
}

float TellClip(const AnimNode& node, const AnimUpdate& u, const ClipWent& went, float least)
{
	const float way = std::abs(went.to - went.from), pace = went.pace > 0.0f ? went.pace : u.deltaTime > 0.0f && way > 0.0f ? way / u.deltaTime : 1.0f;
	const float ends = went.after + way / pace;

	AnimNotifies& notifies = u.character->Notifies();
	if (went.begins) notifies.Left(&node, went.after);
	if (went.clip < 0 || u.weight * u.heard < least) return ends;  // its open ranges end, as nothing is heard of them

	const AnimClip& clip = u.character->Graph()->skeleton->clips[went.clip];
	if (clip.marks == nullptr || clip.length <= 0.0f) return ends;

	const AnimNotifies::Player player{ &node, clip.marks.get(), u.weight * u.heard, u.mirrored };
	const bool back = went.to < went.from;

	float at = went.from, left = went.loops ? std::min(way, clip.length * 16.0f) : way;
	float after = went.after;
	bool begins = went.begins;
	for (;;)
	{
		const float edge = back ? 0.0f : clip.length, room = std::abs(edge - at);
		AnimNotifies::Way each{ at, back ? at - std::min(left, room) : at + std::min(left, room), begins };
		each.after = after;
		each.pace = pace;
		if (went.loops && left >= room) each.to = edge, each.round = clip.length;
		after = notifies.Went(player, each);
		at = each.to;
		if (went.loops == false || left < room) break;

		left -= room;
		at = back ? clip.length : 0.0f;
		begins = true;
	}
	notifies.IsAt(player, at, after);
	return after;
}

// ---------------------------------------------------------------------------------------------------------------------
// BoneControlNode

void BoneControlNode::Update(const AnimUpdate& u)
{
	const float asked = std::clamp(weight, 0.0f, 1.0f);
	shownWeight = shownWeight < 0.0f ? asked : Anim::Fade(shownWeight, asked, fade, u.deltaTime);
	pose.Update(u);
}

Pose BoneControlNode::Evaluate(const AnimFrame& frame)
{
	Pose before = pose.Evaluate(frame);
	if (shownWeight <= 0.0f) return before;
	if (shownWeight >= 1.0f)
	{
		Solve(before, frame);
		return before;
	}

	Pose solved = before;
	Solve(solved, frame);
	return Anim::Blend(std::move(before), solved, ApplyCurve(BlendCurve::Smooth, shownWeight));
}

void BoneControlNode::Describe(nlohmann::json& now) const
{
	now["Weight"] = std::max(0.0f, shownWeight);
}
