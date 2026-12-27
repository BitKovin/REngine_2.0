#include "Pose.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <span>

#include "../AnimStudio/AnimModel.h"
#include "../AssetRegistry.h"
#include "../FileSystem/FileSystem.h"
#include "../MathHelper.hpp"

namespace
{
	// Memory of poses that are gone, for the next ones. A character needs a handful a frame.
	struct Spare
	{
		std::vector<std::vector<BoneTransform>> buffers;
	};

	Spare& Spares()
	{
		thread_local Spare spare;
		return spare;
	}

	std::vector<BoneTransform> TakeBuffer(size_t size)
	{
		auto& buffers = Spares().buffers;
		if (buffers.empty()) return std::vector<BoneTransform>(size);

		std::vector<BoneTransform> buffer = std::move(buffers.back());
		buffers.pop_back();
		buffer.resize(size);
		return buffer;
	}

	void GiveBuffer(std::vector<BoneTransform>&& buffer)
	{
		auto& buffers = Spares().buffers;
		if (buffer.capacity() > 0 && buffers.size() < 32) buffers.push_back(std::move(buffer));
	}

	glm::quat Mix(const glm::quat& a, glm::quat b, float weight)
	{
		if (glm::dot(a, b) < 0.0f) b = -b;
		return glm::normalize(glm::slerp(a, b, weight));
	}

	BoneTransform Mix(const BoneTransform& a, const BoneTransform& b, float weight)
	{
		return { glm::mix(a.position, b.position, weight), Mix(a.rotation, b.rotation, weight), glm::mix(a.scale, b.scale, weight) };
	}

	const glm::quat NoTurn(1.0f, 0.0f, 0.0f, 0.0f);

	// A whole pose among additive ones is no difference.
	void SameKind(Pose& a, const Pose*& b, Pose& other)
	{
		if (a.kind == b->kind) return;
		if (a.kind == PoseKind::Whole) a = a.skeleton->NoDifference(b->kind);
		else other = a.skeleton->NoDifference(a.kind), b = &other;
	}

	// Which two keys a time lies between, and how far.
	struct Keys
	{
		size_t from = 0, to = 0;
		float share = 0.0f;
	};

	Keys FindKeys(std::span<const float> times, float time, float length, bool loop)
	{
		const size_t count = times.size();
		if (count < 2 || (time <= times[0] && loop == false)) return {};

		if (time >= times[count - 1] || time < times[0])
		{
			if (loop == false) return { count - 1, count - 1, 0.0f };

			// Between the last key and the first one of the next round.
			const float gap = times[0] + length - times[count - 1];
			const float after = time < times[0] ? time + length - times[count - 1] : time - times[count - 1];
			return { count - 1, 0, gap > 1e-6f ? std::clamp(after / gap, 0.0f, 1.0f) : 0.0f };
		}

		const size_t next = std::upper_bound(times.begin(), times.end(), time) - times.begin();
		const float gap = times[next] - times[next - 1];
		return { next - 1, next, gap > 1e-6f ? (time - times[next - 1]) / gap : 0.0f };
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// BoneTransform

glm::mat4 BoneTransform::ToMatrix() const
{
	return AnimationPose::ComposeBone({ position, scale, rotation });
}

BoneTransform BoneTransform::FromMatrix(const glm::mat4& matrix)
{
	const AnimationPose::BoneTRS parts = AnimationPose::DecomposeBone(matrix);
	return { parts.translation, parts.rotation, parts.scale };
}

BoneTransform BoneTransform::operator*(const BoneTransform& child) const
{
	return { position + rotation * (scale * child.position), glm::normalize(rotation * child.rotation), scale * child.scale };
}

// ---------------------------------------------------------------------------------------------------------------------
// RootMotion

RootMotion RootMotion::operator*(const RootMotion& then) const
{
	return { move + turn * then.move, glm::normalize(turn * then.turn) };
}

RootMotion RootMotion::Times(float by) const
{
	const glm::quat q = turn.w < 0.0f ? -turn : turn;
	const glm::vec3 axis(q.x, q.y, q.z);
	const float length = glm::length(axis);
	return { move * by, length < 1e-7f ? NoTurn : glm::angleAxis(2.0f * std::atan2(length, q.w) * by, axis / length) };
}

RootMotion RootMotion::Mirrored() const
{
	return { glm::vec3(-move.x, move.y, move.z), glm::quat(turn.w, turn.x, -turn.y, -turn.z) };
}

bool RootMotion::IsNone() const
{
	return glm::dot(move, move) < 1e-14f && glm::dot(glm::vec3(turn.x, turn.y, turn.z), glm::vec3(turn.x, turn.y, turn.z)) < 1e-12f;
}

RootMotion RootMotion::Mix(const RootMotion& a, const RootMotion& b, float weight)
{
	if (weight <= 0.0f) return a;
	if (weight >= 1.0f) return b;
	return { glm::mix(a.move, b.move, weight), ::Mix(a.turn, b.turn, weight) };
}

// ---------------------------------------------------------------------------------------------------------------------
// AnimSkeleton

namespace
{
	struct KnownSkeleton
	{
		std::shared_ptr<const AnimSkeleton> skeleton;
		const roj::SkeletonBone* bones = nullptr;
		uint64_t generation = 0;
		nlohmann::json meta;    // when it was handed over instead of read
	};

	std::mutex SkeletonsLock;
	std::map<std::string, KnownSkeleton>& KnownSkeletons()
	{
		static std::map<std::string, KnownSkeleton> known;
		return known;
	}
}

void AnimSkeleton::UseMeta(const std::string& modelPath, const nlohmann::json& meta)
{
	std::lock_guard lock(SkeletonsLock);
	KnownSkeleton& entry = KnownSkeletons()[modelPath];
	const auto read = [](const nlohmann::json& from)
	{
		nlohmann::json parts = from.is_object() ? nlohmann::json::array() : nlohmann::json();
		if (from.is_object()) for (const char* key : { "animations", "slots", "montages" }) parts.push_back(from.value(key, nlohmann::json::array()));
		return parts;
	};
	if (read(entry.meta) == read(meta)) return;
	entry.meta = meta;
	entry.skeleton = nullptr;
}

std::shared_ptr<const AnimSkeleton> AnimSkeleton::Of(const std::string& modelPath)
{
	roj::SkinnedModel* source = AssetRegistry::GetSkinnedAnimationFromFile(modelPath);
	if (source == nullptr || source->skeleton.boneCount == 0) return nullptr;

	std::lock_guard lock(SkeletonsLock);

	// A model that was unloaded and loaded again has new clips.
	KnownSkeleton& entry = KnownSkeletons()[modelPath];
	const uint64_t generation = source->loadState.generation.load();
	if (entry.skeleton && entry.bones == source->skeleton.bones && entry.generation == generation) return entry.skeleton;

	auto skeleton = std::make_shared<AnimSkeleton>();
	skeleton->model = modelPath;
	skeleton->tree = &source->defaultRoot;

	// A mesh may be called like a bone ("head"). Poses are handed over by name, so only one of them can count: the bone,
	// which is deeper in the tree. The other has nothing below it and is left out.
	const int inModel = source->skeleton.boneCount;
	const roj::SkeletonBone* bones = source->skeleton.bones;
	std::vector<int> depth(inModel, 0), number(inModel, -1);
	std::vector<bool> holds(inModel, false);
	for (int i = 0; i < inModel; ++i)
		if (bones[i].parentIdx != INVALID_BONE_IDX) depth[i] = depth[bones[i].parentIdx] + 1, holds[bones[i].parentIdx] = true;

	for (int i = 0; i < inModel; ++i)
	{
		const roj::SkeletonBone& bone = bones[i];
		bool counts = true;
		for (int other = 0; other < inModel && holds[i] == false; ++other)
			if (other != i && bones[other].name == bone.name && (depth[other] > depth[i] || (depth[other] == depth[i] && other < i))) counts = false;
		if (counts == false) continue;

		number[i] = static_cast<int>(skeleton->names.size());
		skeleton->keys.push_back(bone.name);
		skeleton->names.push_back(bone.name.str());
		skeleton->parents.push_back(bone.parentIdx == INVALID_BONE_IDX ? -1 : number[bone.parentIdx]);
		skeleton->inModel.push_back(i);
		skeleton->rest.push_back(BoneTransform::FromMatrix(bone.localBind));
	}
	skeleton->rootBone = skeleton->FindBone("root");

	for (const auto& [name, clip] : source->clips)
		if (clip) skeleton->clips.push_back({ name.str(), clip->duration / clip->ticksPerSec, clip });
	std::sort(skeleton->clips.begin(), skeleton->clips.end(), [](const AnimClip& a, const AnimClip& b) { return a.name < b.name; });
	for (size_t i = 0; i < skeleton->clips.size(); ++i) skeleton->clipNumbers[skeleton->clips[i].name] = static_cast<int>(i);

	const nlohmann::json meta = entry.meta.is_object() ? entry.meta : nlohmann::json::parse(FileSystemEngine::ReadFile(modelPath + ".skmm"), nullptr, false);
	if (meta.is_object())
	{
		for (const nlohmann::json& slot : meta.value("slots", nlohmann::json::array()))
			if (slot.is_string() && std::find(skeleton->slots.begin(), skeleton->slots.end(), slot.get<std::string>()) == skeleton->slots.end()) skeleton->slots.push_back(slot.get<std::string>());

		for (const nlohmann::json& montage : meta.value("montages", nlohmann::json::array()))
		{
			const std::string name = montage.is_object() && montage.contains("name") && montage["name"].is_string() ? montage["name"].get<std::string>() : std::string();
			if (name.empty()) { skeleton->mistakes.push_back("a montage in " + modelPath + ".skmm has no name"); continue; }
			if (skeleton->montages.emplace(name, montage).second == false) skeleton->mistakes.push_back("there are two montages \"" + name + "\" in " + modelPath + ".skmm");
		}

		for (const nlohmann::json& clip : meta.value("animations", nlohmann::json::array()))
		{
			if (clip.is_object() == false) continue;
			const std::string name = clip.value("animationName", std::string());
			if (clip.contains("contacts")) skeleton->contacts[name] = clip["contacts"].get<std::vector<FootContact>>();

			const int number = skeleton->FindClip(name);
			if (AnimMarks marks; number >= 0)
			{
				ReadMarks(clip, name, skeleton->clips[number].length, marks);
				if (marks.empty() == false) skeleton->clips[number].marks = std::make_shared<const AnimMarks>(std::move(marks));
			}

			const ClipAdditive additive = clip.value("additive", ClipAdditive());
			if (additive.space.empty() || number < 0) continue;

			AnimClip& own = skeleton->clips[number];
			own.kind = additive.space == "Mesh" ? PoseKind::Mesh : PoseKind::Local;
			own.base = additive.base == "OtherFrame" ? ClipBase::OtherFrame : additive.base == "OtherClip" ? ClipBase::OtherClip : additive.base == "RestPose" ? ClipBase::RestPose : ClipBase::OwnFrame;
			own.baseTime = additive.time;
			own.baseClip = own.base == ClipBase::OwnFrame ? number : own.base == ClipBase::RestPose ? -1 : skeleton->FindClip(additive.clip);
			if (own.baseClip < 0 && own.base != ClipBase::RestPose)
			{
				skeleton->mistakes.push_back("the additive clip \"" + name + "\" is compared with " + (additive.clip.empty() ? "no clip" : "\"" + additive.clip + "\", which is not there"));
				own.base = ClipBase::RestPose;
			}
		}
	}
	skeleton->FindBases();

	entry.skeleton = skeleton;
	entry.bones = source->skeleton.bones;
	entry.generation = generation;
	return skeleton;
}

std::shared_ptr<const AnimSkeleton> AnimSkeleton::Of(const std::string& modelPath, const std::vector<std::string>& clipsFrom)
{
	std::vector<std::shared_ptr<const AnimSkeleton>> parts = { Of(modelPath) };
	if (parts[0] == nullptr) return nullptr;
	for (const std::string& file : clipsFrom)
		if (file != modelPath)
			if (auto other = Of(file); other && std::find(parts.begin(), parts.end(), other) == parts.end()) parts.push_back(other);
	if (parts.size() == 1) return parts[0];

	// The parts are new ones after a model was loaded again.
	static std::mutex mutex;
	static std::map<std::vector<std::shared_ptr<const AnimSkeleton>>, std::weak_ptr<const AnimSkeleton>> known;
	std::lock_guard lock(mutex);
	if (auto whole = known[parts].lock()) return whole;
	std::erase_if(known, [](const auto& entry) { return entry.second.expired(); });

	auto whole = std::make_shared<AnimSkeleton>(*parts[0]);
	for (size_t part = 1; part < parts.size(); ++part)
	{
		const AnimSkeleton& other = *parts[part];
		const size_t slash = other.model.find_last_of('/') + 1;
		const std::string file = other.model.substr(slash, other.model.find_last_of('.') - slash);

		auto fit = std::make_shared<AnimClipFit>();
		fit->of = parts[part];
		for (size_t i = 0; i < whole->names.size(); ++i)
		{
			AnimClipFit::Bone& bone = fit->bones.emplace_back();
			const int there = other.FindBone(whole->names[i]);
			if (there < 0) continue;
			bone.inModel = other.inModel[there];
			bone.rest = other.rest[there].position;
			if (const float size = glm::length(bone.rest); size > 1e-4f) bone.size = glm::length(whole->rest[i].position) / size;
		}

		for (const AnimClip& clip : other.clips)
		{
			const int number = static_cast<int>(whole->clips.size());
			const std::string longer = clip.name + "_" + file;
			const bool isFree = whole->clipNumbers.emplace(clip.name, number).second;
			const bool longerIsFree = whole->clipNumbers.emplace(longer, number).second;
			if (isFree == false && longerIsFree == false) continue;

			const std::string name = isFree ? clip.name : longer;
			AnimClip taken = clip;
			taken.name = name;
			taken.from = other.model;
			taken.fit = fit;
			taken.there = static_cast<int>(&clip - other.clips.data());
			whole->clips.push_back(std::move(taken));
		}

		// What an additive one is compared with comes along.
		for (AnimClip& clip : whole->clips)
			if (clip.fit == fit && clip.baseClip >= 0)
				clip.baseClip = static_cast<int>(std::find_if(whole->clips.begin(), whole->clips.end(), [&](const AnimClip& each) { return each.fit == fit && each.there == clip.baseClip; }) - whole->clips.begin());
		whole->mistakes.insert(whole->mistakes.end(), other.mistakes.begin(), other.mistakes.end());

		for (const std::string& slot : other.slots)
			if (std::find(whole->slots.begin(), whole->slots.end(), slot) == whole->slots.end()) whole->slots.push_back(slot);
		whole->montages.insert(other.montages.begin(), other.montages.end());   // what is there already stays
	}
	whole->FindBases();
	known[parts] = whole;
	return whole;
}

std::shared_ptr<const AnimSkeleton> AnimSkeleton::With(const std::shared_ptr<const AnimSkeleton>& skeleton, const std::vector<VirtualBone>& bones)
{
	if (skeleton == nullptr || bones.empty()) return skeleton;

	// All graphs that make the same ones share them.
	static std::mutex mutex;
	static std::map<std::pair<std::shared_ptr<const AnimSkeleton>, std::vector<VirtualBone>>, std::weak_ptr<const AnimSkeleton>> known;
	std::lock_guard lock(mutex);
	if (const auto found = known.find({ skeleton, bones }); found != known.end())
		if (auto whole = found->second.lock()) return whole;
	std::erase_if(known, [](const auto& entry) { return entry.second.expired(); });

	// One may hang on another one, whichever of them comes first.
	auto whole = std::make_shared<AnimSkeleton>(*skeleton);
	std::vector<VirtualBone> left = bones;
	for (bool added = true; added;)
	{
		added = false;
		for (auto each = left.begin(); each != left.end();)
		{
			const int parent = whole->FindBone(each->parent), place = whole->FindBone(each->bone);
			if (parent < 0 || place < 0) { ++each; continue; }
			if (each->name.empty() == false && whole->FindBone(each->name) < 0)
			{
				whole->names.push_back(each->name);
				whole->keys.push_back(each->name);
				whole->parents.push_back(parent);
				whole->inModel.push_back(-1);
				whole->rest.push_back(BoneTransform());
				whole->virtuals.push_back(*each);
				whole->startAt.push_back(place);
				added = true;
			}
			each = left.erase(each);
		}
	}
	if (whole->virtuals.empty()) return skeleton;

	Pose rest = whole->RestPose();
	whole->PlaceVirtuals(rest);
	whole->rest.assign(rest.local.begin(), rest.local.end());
	whole->FindBases();
	known[{ skeleton, bones }] = whole;
	return whole;
}

void AnimSkeleton::PlaceVirtuals(Pose& pose) const
{
	for (int i = 0; i < static_cast<int>(startAt.size()); ++i)
		pose.SetModel(RealCount() + i, pose.GetModel(startAt[i]));
}

Pose AnimSkeleton::Taken(const Pose& other) const
{
	if (other.skeleton.get() == this) return other;
	Pose pose = other.kind == PoseKind::Whole ? RestPose() : NoDifference(other.kind);
	if (other.skeleton == nullptr || other.skeleton->RealCount() != RealCount()) return pose;
	std::copy(other.local.begin(), other.local.begin() + RealCount(), pose.local.begin());
	if (pose.kind == PoseKind::Whole) PlaceVirtuals(pose);
	return pose;
}

int AnimSkeleton::FindBone(const std::string& name) const
{
	const auto found = std::find(names.begin(), names.end(), name);
	return found == names.end() ? -1 : static_cast<int>(found - names.begin());
}

int AnimSkeleton::FindClip(std::string_view name) const
{
	const auto found = clipNumbers.find(name);
	return found == clipNumbers.end() ? -1 : found->second;
}

void AnimSkeleton::FindBases()
{
	for (AnimClip& clip : clips)
	{
		if (clip.kind == PoseKind::Whole) continue;
		if (clip.baseClip >= static_cast<int>(clips.size())) clip.baseClip = -1, clip.base = ClipBase::RestPose;
		if (clip.base == ClipBase::OtherClip) clip.basePose.clear();
		else clip.basePose = clip.base == ClipBase::RestPose ? rest : Sample(clip.baseClip, clip.baseTime, false).local;
	}
}

Pose AnimSkeleton::NoDifference(PoseKind kind) const
{
	Pose pose(*this);
	pose.local.assign(rest.size(), BoneTransform());
	pose.kind = kind;
	return pose;
}

Pose AnimSkeleton::Play(int clip, float time, bool loop) const
{
	Pose pose = Sample(clip, time, loop);
	LockRoot(pose);
	if (clip < 0 || clip >= static_cast<int>(clips.size()) || clips[clip].kind == PoseKind::Whole) return pose;

	const AnimClip& own = clips[clip];
	Pose base;
	if (own.basePose.empty())
		base = Sample(own.baseClip, own.length > 0.0f ? time / own.length * clips[own.baseClip].length : 0.0f, loop);
	else
	{
		base = Pose(*this);
		base.local.assign(own.basePose.begin(), own.basePose.end());
	}
	LockRoot(base);
	return Anim::MakeAdditive(std::move(pose), base, own.kind);
}

void AnimSkeleton::LockRoot(Pose& pose) const
{
	if (rootBone < 0) return;
	pose.local[rootBone].position = rest[rootBone].position;
	pose.local[rootBone].rotation = rest[rootBone].rotation;
	PlaceVirtuals(pose);
}

RootMotion AnimSkeleton::RootMoved(int clip, float from, float to) const
{
	if (rootBone < 0 || clip < 0 || clip >= static_cast<int>(clips.size()) || from == to) return {};

	const AnimClip& own = clips[clip];
	const float length = own.source->duration, ticks = own.source->ticksPerSec;

	// The root relative to the character, through the bones above it.
	const auto at = [&](float time)
	{
		BoneTransform result = SampleBone(own, rootBone, time * ticks, length, false);
		for (int parent = parents[rootBone]; parent >= 0; parent = parents[parent])
			result = SampleBone(own, parent, time * ticks, length, false) * result;
		return result;
	};
	BoneTransform made = rest[rootBone];
	for (int parent = parents[rootBone]; parent >= 0; parent = parents[parent]) made = rest[parent] * made;

	// The character has to be turned and placed so that the root at rest in it is where the clip has it.
	const BoneTransform a = at(from), b = at(to);
	const glm::quat back = glm::inverse(a.rotation);
	const glm::quat turn = glm::normalize(made.rotation * (back * b.rotation) * glm::inverse(made.rotation));
	return { made.position + made.rotation * (back * (b.position - a.position)) - turn * made.position, turn };
}

bool AnimSkeleton::MovesRoot(int clip) const
{
	if (rootBone < 0 || clip < 0 || clip >= static_cast<int>(clips.size()) || clips[clip].kind != PoseKind::Whole) return false;

	const AnimClip& own = clips[clip];
	for (int bone = rootBone; bone >= 0; bone = parents[bone])
	{
		const AnimClipFit::Bone* other = own.fit ? &own.fit->bones[bone] : nullptr;
		if (other && other->inModel < 0) continue;
		const roj::BoneTrack& track = own.source->tracks[other ? other->inModel : inModel[bone]];
		for (const glm::vec3& place : track.posValues)
			if (glm::distance(place, track.posValues[0]) > 1e-5f) return true;
		for (const glm::quat& turned : track.rotValues)
			if (std::abs(glm::dot(turned, track.rotValues[0])) < 1.0f - 1e-7f) return true;
	}
	return false;
}

Pose AnimSkeleton::From(const AnimationPose& from) const
{
	Pose pose = RestPose();
	for (int i = 0; i < RealCount(); ++i)
		if (const auto bone = from.boneTransforms.find(keys[i]); bone != from.boneTransforms.end()) pose.local[i] = BoneTransform::FromMatrix(bone->second);
	PlaceVirtuals(pose);
	return pose;
}

Pose AnimSkeleton::RestPose() const
{
	Pose pose(*this);
	pose.local.assign(rest.begin(), rest.end());
	return pose;
}

Pose AnimSkeleton::Sample(int clip, float time, bool loop) const
{
	if (clip < 0 || clip >= static_cast<int>(clips.size())) return RestPose();

	const roj::EvaluatableClip& source = *clips[clip].source;
	const float length = source.duration;

	time *= source.ticksPerSec;
	if (loop && length > 0.0f)
	{
		time = std::fmod(time, length);
		if (time < 0.0f) time += length;
	}

	Pose pose(*this);
	for (int i = 0; i < RealCount(); ++i)
		pose.local[i] = SampleBone(clips[clip], i, time, length, loop);

	PlaceVirtuals(pose);
	return pose;
}

// Without `loop`, before the first key and after the last one stands that key.
BoneTransform AnimSkeleton::SampleBone(const AnimClip& clip, int i, float time, float length, bool loop) const
{
	BoneTransform bone = rest[i];
	const AnimClipFit::Bone* other = clip.fit ? &clip.fit->bones[i] : nullptr;
	if (other && other->inModel < 0) return bone;
	const roj::BoneTrack& track = clip.source->tracks[other ? other->inModel : inModel[i]];

	if (track.posValues.empty() == false)
	{
		const Keys keys = FindKeys(track.posTimes, time, length, loop);
		const glm::vec3 place = glm::mix(track.posValues[keys.from], track.posValues[keys.to], keys.share);
		bone.position = other ? bone.position + (place - other->rest) * other->size : place;
	}

	if (track.rotValues.empty() == false)
	{
		const Keys keys = FindKeys(track.rotTimes, time, length, loop);
		bone.rotation = Mix(track.rotValues[keys.from], track.rotValues[keys.to], keys.share);
	}

	if (track.scaleValues.empty() == false)
	{
		const Keys keys = FindKeys(track.scaleTimes, time, length, loop);
		bone.scale = glm::mix(track.scaleValues[keys.from], track.scaleValues[keys.to], keys.share);
	}
	return bone;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pose

int AnimSkeleton::StepsBetween(int bone, int above) const
{
	for (int steps = 0; bone >= above && bone >= 0; bone = parents[bone], ++steps)
		if (bone == above) return steps;
	return -1;
}

Pose::Pose(const AnimSkeleton& of) : skeleton(of.shared_from_this()), local(TakeBuffer(of.names.size())) {}

Pose::Pose(const Pose& other) : skeleton(other.skeleton), kind(other.kind), rootMotion(other.rootMotion)
{
	if (other.local.empty()) return;
	local = TakeBuffer(other.local.size());
	std::copy(other.local.begin(), other.local.end(), local.begin());
}

Pose::Pose(Pose&& other) noexcept : skeleton(std::move(other.skeleton)), local(std::move(other.local)), kind(other.kind), rootMotion(other.rootMotion) {}

Pose& Pose::operator=(const Pose& other)
{
	if (this == &other) return *this;
	skeleton = other.skeleton;
	kind = other.kind;
	rootMotion = other.rootMotion;
	local.assign(other.local.begin(), other.local.end());
	return *this;
}

Pose& Pose::operator=(Pose&& other) noexcept
{
	skeleton = std::move(other.skeleton);
	kind = other.kind;
	rootMotion = other.rootMotion;
	local.swap(other.local);
	return *this;
}

Pose::~Pose()
{
	GiveBuffer(std::move(local));
}

BoneTransform Pose::GetModel(int bone) const
{
	BoneTransform result = local[bone];
	for (int parent = skeleton->parents[bone]; parent >= 0; parent = skeleton->parents[parent])
		result = local[parent] * result;
	return result;
}

void Pose::SetModel(int bone, const BoneTransform& transform)
{
	const int parent = skeleton->parents[bone];
	if (parent < 0)
	{
		local[bone] = transform;
		return;
	}

	const BoneTransform above = GetModel(parent);
	const glm::quat back = glm::inverse(above.rotation);
	local[bone] = { back * (transform.position - above.position) / above.scale, glm::normalize(back * transform.rotation), transform.scale / above.scale };
}

void Pose::AllModel(std::vector<BoneTransform>& out) const
{
	out.resize(local.size());
	for (size_t i = 0; i < local.size(); ++i)
		out[i] = skeleton->parents[i] < 0 ? local[i] : out[skeleton->parents[i]] * local[i];
}

AnimationPose Pose::ToAnimationPose() const
{
	AnimationPose pose;
	pose.boneTreeRoot = skeleton->tree;
	pose.boneTransforms.reserve(local.size());
	for (int i = 0; i < skeleton->RealCount(); ++i)
		pose.boneTransforms[skeleton->keys[i]] = local[i].ToMatrix();
	return pose;
}

// ---------------------------------------------------------------------------------------------------------------------
// Blending

Pose Anim::Blend(Pose a, const Pose& to, float weight)
{
	if (weight <= 0.0f) return a;
	if (weight >= 1.0f) return to;

	Pose other;
	const Pose* b = &to;
	SameKind(a, b, other);
	for (size_t i = 0; i < a.local.size(); ++i)
		a.local[i] = Mix(a.local[i], b->local[i], weight);
	a.rootMotion = RootMotion::Mix(a.rootMotion, b->rootMotion, weight);
	return a;
}

Pose Anim::BlendBones(Pose a, const Pose& to, const std::vector<float>& weights)
{
	Pose other;
	const Pose* b = &to;
	SameKind(a, b, other);
	for (size_t i = 0; i < a.local.size(); ++i)
		if (weights[i] > 0.0f) a.local[i] = Mix(a.local[i], b->local[i], weights[i]);
	if (const int root = a.skeleton->rootBone; root >= 0) a.rootMotion = RootMotion::Mix(a.rootMotion, b->rootMotion, weights[root]);
	return a;
}

Pose Anim::BlendBonesInModel(Pose a, const Pose& b, const std::vector<float>& weights)
{
	if (a.kind != PoseKind::Whole || b.kind != PoseKind::Whole) return BlendBones(std::move(a), b, weights);

	// Rotations toward the character, of both poses and of the result, from the root on.
	thread_local std::vector<glm::quat> turnedA, turnedB, turned;
	const size_t count = a.local.size();
	turnedA.resize(count);
	turnedB.resize(count);
	turned.resize(count);

	for (size_t i = 0; i < count; ++i)
	{
		const int parent = a.skeleton->parents[i];
		turnedA[i] = parent < 0 ? a.local[i].rotation : turnedA[parent] * a.local[i].rotation;
		turnedB[i] = parent < 0 ? b.local[i].rotation : turnedB[parent] * b.local[i].rotation;

		BoneTransform& bone = a.local[i];
		if (weights[i] > 0.0f)
		{
			turned[i] = Mix(turnedA[i], turnedB[i], weights[i]);
			bone.position = glm::mix(bone.position, b.local[i].position, weights[i]);
			bone.scale = glm::mix(bone.scale, b.local[i].scale, weights[i]);
			bone.rotation = parent < 0 ? turned[i] : glm::normalize(glm::inverse(turned[parent]) * turned[i]);
		}
		else
			turned[i] = parent < 0 ? turnedA[i] : turned[parent] * bone.rotation;
	}

	if (const int root = a.skeleton->rootBone; root >= 0) a.rootMotion = RootMotion::Mix(a.rootMotion, b.rootMotion, weights[root]);
	return a;
}

// ---------------------------------------------------------------------------------------------------------------------
// Additive poses. The same as AnimationPose::MakeAdditive and ApplyAdditiveInPlace, on the flat pose.

Pose Anim::MakeAdditive(Pose pose, const Pose& base, PoseKind space)
{
	if (space == PoseKind::Whole || pose.kind != PoseKind::Whole || base.kind != PoseKind::Whole || pose.local.size() != base.local.size()) return pose;

	thread_local std::vector<glm::quat> turned, turnedBase;   // toward the character
	const size_t count = pose.local.size();
	turned.resize(count);
	turnedBase.resize(count);

	for (size_t i = 0; i < count; ++i)
	{
		BoneTransform& bone = pose.local[i];
		const BoneTransform& from = base.local[i];
		glm::quat to = bone.rotation, own = from.rotation;
		if (space == PoseKind::Mesh)
		{
			if (const int parent = pose.skeleton->parents[i]; parent >= 0) to = turned[parent] * to, own = turnedBase[parent] * own;
			turned[i] = to;
			turnedBase[i] = own;
		}
		bone.rotation = glm::normalize(to * glm::inverse(own));
		bone.position -= from.position;
		for (int axis = 0; axis < 3; ++axis) bone.scale[axis] = std::abs(from.scale[axis]) > 1e-6f ? bone.scale[axis] / from.scale[axis] : 1.0f;
	}
	for (size_t i = pose.skeleton->RealCount(); i < count; ++i) pose.local[i] = BoneTransform();
	pose.kind = space;
	pose.rootMotion = {};
	return pose;
}

Pose Anim::ApplyAdditive(Pose pose, const Pose& additive, float weight, const std::vector<float>* shares)
{
	weight = std::clamp(weight, 0.0f, 1.0f);
	if (weight <= 0.0f || additive.kind == PoseKind::Whole || pose.kind != PoseKind::Whole || pose.local.size() != additive.local.size()) return pose;

	const bool mesh = additive.kind == PoseKind::Mesh;
	thread_local std::vector<glm::quat> before, after;        // toward the character
	const size_t count = pose.skeleton->RealCount();          // the virtual ones stay on their parents
	before.resize(count);
	after.resize(count);

	for (size_t i = 0; i < count; ++i)
	{
		BoneTransform& bone = pose.local[i];
		const BoneTransform& change = additive.local[i];
		const float share = shares ? std::clamp((*shares)[i], 0.0f, 1.0f) : 1.0f;

		if (mesh)
		{
			// A bone without a share goes along with its parent; one with all of it is turned from where it was before.
			const int parent = pose.skeleton->parents[i];
			before[i] = parent < 0 ? bone.rotation : before[parent] * bone.rotation;
			after[i] = parent < 0 ? bone.rotation : after[parent] * bone.rotation;
			if (share > 0.0f)
			{
				const glm::quat turned = Mix(NoTurn, change.rotation, weight) * before[i];
				after[i] = share >= 1.0f ? turned : Mix(after[i], turned, share);
				bone.rotation = glm::normalize(parent < 0 ? after[i] : glm::inverse(after[parent]) * after[i]);
			}
		}
		else if (share > 0.0f) bone.rotation = glm::normalize(Mix(NoTurn, change.rotation, weight * share) * bone.rotation);

		if (share <= 0.0f) continue;
		bone.position += change.position * (weight * share);
		bone.scale *= glm::mix(glm::vec3(1.0f), change.scale, weight * share);
	}
	return pose;
}

// ---------------------------------------------------------------------------------------------------------------------
// Left and right

std::vector<int> Anim::OtherSides(const AnimSkeleton& skeleton)
{
	std::vector<int> others(skeleton.names.size());
	for (size_t i = 0; i < others.size(); ++i)
	{
		const int other = skeleton.FindBone(AnimStudio::OtherSideName(skeleton.names[i]));
		others[i] = other >= 0 ? other : static_cast<int>(i);
	}
	return others;
}

Pose Anim::Mirror(const Pose& pose, const std::vector<int>& others, const std::vector<bool>& keep)
{
	if (pose.kind != PoseKind::Whole || others.size() != pose.local.size()) return pose;

	const AnimSkeleton& skeleton = *pose.skeleton;
	const auto flip = [](const glm::quat& q) { return glm::quat(q.w, q.x, -q.y, -q.z); };    // as seen in a mirror across x
	const size_t count = pose.local.size();
	thread_local std::vector<glm::quat> now, atRest, result;                                  // toward the character
	now.resize(count);
	atRest.resize(count);
	result.resize(count);
	for (size_t i = 0; i < count; ++i)
	{
		const int parent = skeleton.parents[i];
		now[i] = parent < 0 ? pose.local[i].rotation : now[parent] * pose.local[i].rotation;
		atRest[i] = parent < 0 ? skeleton.rest[i].rotation : atRest[parent] * skeleton.rest[i].rotation;
	}

	Pose mirrored(pose);
	mirrored.rootMotion = pose.rootMotion.Mirrored();
	for (size_t i = 0; i < static_cast<size_t>(skeleton.RealCount()); ++i)
	{
		const int parent = skeleton.parents[i], other = others[i], otherParent = skeleton.parents[other];
		if (i < keep.size() && keep[i])
		{
			result[i] = parent < 0 ? pose.local[i].rotation : result[parent] * pose.local[i].rotation;
			continue;
		}

		result[i] = glm::normalize(flip(now[other] * glm::inverse(atRest[other])) * atRest[i]);
		mirrored.local[i].rotation = parent < 0 ? result[i] : glm::normalize(glm::inverse(result[parent]) * result[i]);

		// How far the other one is from its place on its parent, on this side.
		glm::vec3 moved = pose.local[other].position - skeleton.rest[other].position;
		if (otherParent >= 0) moved = now[otherParent] * moved;
		moved.x = -moved.x;
		mirrored.local[i].position = skeleton.rest[i].position + (parent < 0 ? moved : glm::inverse(result[parent]) * moved);
		mirrored.local[i].scale = pose.local[other].scale;
	}
	skeleton.PlaceVirtuals(mirrored);
	return mirrored;
}

glm::quat Anim::Turn(float yaw, float pitch, float roll)
{
	return MathHelper::GetRotationQuaternion(glm::vec3(pitch, yaw, roll));
}
