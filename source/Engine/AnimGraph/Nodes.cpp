#include "Nodes.h"

#include <algorithm>
#include <cmath>

#include <random>

#include "AdditiveNodes.h"
#include "AnimInstance.h"
#include "BoneNodes.h"
#include "StateMachine.h"

namespace
{
	float Rounded(float value)
	{
		return std::isfinite(value) ? std::round(value * 1000.0f) / 1000.0f : 0.0f;
	}

}

void RegisterAnimNodes()
{
	// Being called is enough: the linker keeps this file, and with it the registrations of the classes above.
	StateMachineNode::AnimName();
	ApplyAdditiveNode::AnimName();
	ModifyBoneNode::AnimName();
}

// ---------------------------------------------------------------------------------------------------------------------
// Play Clip

void PlayClipNode::Update(const AnimUpdate& u)
{
	source = clip.index >= 0 ? &u.character->Graph()->skeleton->clips[clip.index] : nullptr;
	const float length = source ? source->length : 0.0f;

	const bool begins = clip.index != playing;
	const float before = time;
	if (begins)
	{
		if (playing >= 0) smoother.Start(change);
		playing = clip.index;
		time = start;
	}
	else
		time += u.deltaTime * rate;
	const float went = time;

	loops = loop;
	if (length <= 0.0f) time = 0.0f;
	else if (loops)
	{
		time = std::fmod(time, length);
		if (time < 0.0f) time += length;
	}
	else time = std::clamp(time, 0.0f, length);

	TellClip(*this, u, begins ? ClipWent{ playing, time, time, loops, true } : ClipWent{ playing, before, loops ? went : time, loops }, eventsFrom);
}

Pose PlayClipNode::Evaluate(const AnimFrame& frame)
{
	return smoother.Apply(frame.skeleton->Play(playing, time, loops), frame);
}

float PlayClipNode::TimeLeft() const
{
	if (loops || source == nullptr) return -1.0f;
	return rate > 0.0f ? (source->length - time) / rate : rate < 0.0f ? time / -rate : -1.0f;
}

void PlayClipNode::Describe(nlohmann::json& now) const
{
	if (source == nullptr) return;
	now["Clip"] = source->name;
	now["Time"] = Rounded(time);
	now["Length"] = Rounded(source->length);
}

// ---------------------------------------------------------------------------------------------------------------------
// Evaluate Clip

void EvaluateClipNode::Update(const AnimUpdate& u)
{
	source = clip.index >= 0 ? &u.character->Graph()->skeleton->clips[clip.index] : nullptr;
	if (clip.index != playing)
	{
		if (playing >= 0) smoother.Start(change);
		playing = clip.index;
	}

	loops = loop;
	const float length = source ? source->length : 0.0f;
	at = unit == ClipTime::Frames ? time / 30.0f : unit == ClipTime::Share ? time * length : time;
	if (loops == false) at = std::clamp(at, 0.0f, length);
	else if (length > 0.0f) at = std::fmod(std::fmod(at, length) + length, length);
}

Pose EvaluateClipNode::Evaluate(const AnimFrame& frame)
{
	return smoother.Apply(frame.skeleton->Play(playing, at, loops), frame);
}

void EvaluateClipNode::Describe(nlohmann::json& now) const
{
	if (source == nullptr) return;
	now["Clip"] = source->name;
	now["Time"] = Rounded(at);
	now["Length"] = Rounded(source->length);
}

// ---------------------------------------------------------------------------------------------------------------------
// Random Clips

namespace
{
	std::minstd_rand& Chance()
	{
		thread_local std::minstd_rand random(std::random_device{}());
		return random;
	}
}

int RandomClipsNode::Pick() const
{
	float all = 0.0f;
	const auto chanceOf = [this](size_t i) { return clips[i].clip.index < 0 || (repeats == false && clips.size() > 1 && static_cast<int>(i) == picked) ? 0.0f : std::max(0.0f, clips[i].chance); };
	for (size_t i = 0; i < clips.size(); ++i) all += chanceOf(i);
	if (all <= 0.0f) return picked >= 0 ? picked : clips.empty() ? -1 : 0;

	float at = std::uniform_real_distribution<float>(0.0f, all)(Chance());
	for (size_t i = 0; i < clips.size(); ++i)
		if (const float chance = chanceOf(i); chance > 0.0f && (at -= chance) <= 0.0f) return static_cast<int>(i);
	return picked >= 0 ? picked : 0;
}

void RandomClipsNode::Update(const AnimUpdate& u)
{
	const auto& known = u.character->Graph()->skeleton->clips;
	const float pace = std::max(0.0f, rate);
	float left = u.deltaTime * pace, after = 0.0f;

	for (int hops = 0; hops < 64; ++hops)
	{
		const int playing = picked >= 0 ? clips[picked].clip.index : -1;
		source = playing >= 0 ? &known[playing] : nullptr;
		if (picked >= 0 && source == nullptr) return;

		// The last round ends early enough for the change; the rounds before it go over into each other.
		if (source)
		{
			const float ends = rounds > 1 ? source->length : std::max(source->length - change * pace, source->length * 0.5f), before = time;
			if (time + left < ends || pace <= 0.0f)
			{
				time += left;
				TellClip(*this, u, { playing, before, time, false, false, after, pace }, eventsFrom);
				return;
			}

			// What lies in the end that is not shown any more comes when the next one begins.
			left -= ends - time;
			after = TellClip(*this, u, { playing, before, source->length, rounds > 1, false, after, pace * (source->length - before) / std::max(1e-6f, ends - before) }, eventsFrom);
			time = 0.0f;
			if (--rounds > 0) continue;
		}

		picked = Pick();
		if (picked < 0) return;
		const RandomClip& next = clips[picked];
		rounds = std::max(1, std::uniform_int_distribution<int>(next.least, std::max(next.least, next.most))(Chance()));
		time = 0.0f;
		if (next.clip.index < 0) return;
		if (source) smoother.Start(change);
		TellClip(*this, u, { next.clip.index, 0.0f, 0.0f, false, true, after, 1.0f }, eventsFrom);
	}
}

Pose RandomClipsNode::Evaluate(const AnimFrame& frame)
{
	return smoother.Apply(frame.skeleton->Play(picked >= 0 ? clips[picked].clip.index : -1, time, rounds > 1), frame);
}

void RandomClipsNode::Describe(nlohmann::json& now) const
{
	if (source == nullptr) return;
	now["Clip"] = source->name;
	now["Time"] = Rounded(time);
	now["Length"] = Rounded(source->length);
	now["Times left"] = rounds;
}

// ---------------------------------------------------------------------------------------------------------------------
// Cached poses, and those the game has kept

void CachePoseNode::Bind(AnimLoader& load)
{
	if (name.empty()) load.Mistake("name", "the pose has no name");
}

void SavedPoseNode::Bind(AnimLoader& load)
{
	if (name.empty()) load.Mistake("name", "the pose has no name");
}

Pose SavedPoseNode::Evaluate(const AnimFrame& frame)
{
	const Pose* kept = frame.character->SavedPose(name);
	return kept ? *kept : frame.skeleton->RestPose();
}

// ---------------------------------------------------------------------------------------------------------------------
// Blend Space

void BlendSpaceNode::Update(const AnimUpdate& u)
{
	graph = u.character->Graph();
	if (space.index != playing)
	{
		if (playing >= 0) smoother.Start(change);
		playing = space.index;
		player.weights.clear();
	}
	if (playing < 0) return;
	const bool begins = player.started == false;
	player.Update(*graph->blendSpaces[playing], glm::vec2(x, y), rate, u.deltaTime);
	if (const int heaviest = player.Heaviest(); heaviest >= 0) TellClip(*this, u, { graph->blendSpaces[playing]->points[heaviest].clip, player.from, player.to, true, begins }, eventsFrom);
}

Pose BlendSpaceNode::Evaluate(const AnimFrame& frame)
{
	return smoother.Apply(playing >= 0 ? player.Evaluate(*graph->blendSpaces[playing], *frame.skeleton) : frame.skeleton->RestPose(), frame);
}

namespace
{
	void DescribeSpace(const BlendSpace& shown, const BlendSpacePlayer& player, nlohmann::json& now)
	{
		now["File"] = shown.name;
		now["Place"] = { Rounded(player.place.x), Rounded(player.place.y) };

		nlohmann::json weights = nlohmann::json::object();
		for (size_t i = 0; i < player.weights.size(); ++i)
			if (player.weights[i] >= 0.005f) weights[shown.points[i].clipName] = Rounded(player.weights[i]);
		now["Clips"] = weights;
	}
}

void BlendSpaceNode::Describe(nlohmann::json& now) const
{
	if (graph == nullptr || playing < 0) return;
	DescribeSpace(*graph->blendSpaces[playing], player, now);
	now["Playback"] = Rounded(player.playback);
}

namespace
{
	int StillThere(int space, const AnimGraphAsset& graph) { return space < static_cast<int>(graph.blendSpaces.size()) ? space : -1; }
}

void BlendSpaceNode::Fit(const AnimGraphAsset& changed) { playing = StillThere(playing, changed); }
void EvaluateBlendSpaceNode::Fit(const AnimGraphAsset& changed) { playing = StillThere(playing, changed); }

void EvaluateBlendSpaceNode::Update(const AnimUpdate& u)
{
	graph = u.character->Graph();
	if (space.index != playing)
	{
		if (playing >= 0) smoother.Start(change);
		playing = space.index;
		player.weights.clear();
	}
	if (playing < 0) return;
	player.Update(*graph->blendSpaces[playing], { x, y }, 0.0f, u.deltaTime);
	player.GoTo(*graph->blendSpaces[playing], time);
}

Pose EvaluateBlendSpaceNode::Evaluate(const AnimFrame& frame)
{
	return smoother.Apply(playing >= 0 ? player.Evaluate(*graph->blendSpaces[playing], *frame.skeleton) : frame.skeleton->RestPose(), frame);
}

void EvaluateBlendSpaceNode::Describe(nlohmann::json& now) const
{
	if (graph == nullptr || playing < 0) return;
	DescribeSpace(*graph->blendSpaces[playing], player, now);
}

// ---------------------------------------------------------------------------------------------------------------------
// Blend By Bool

void BlendByBoolNode::Update(const AnimUpdate& u)
{
	const int wanted = value ? 1 : 0;
	change.Update(u.deltaTime);

	if (shown < 0) shown = wanted;
	else if (wanted != shown)
	{
		change.Start(shown, wanted ? toTrue : toFalse, blend, *u.character);
		shown = wanted;
	}

	const AnimUpdate below = u.GoingOn(again == ShownAgain::GoOn);
	Input(shown).Update(below);
	if (change.From() >= 0) Input(change.From()).Update(below.Weighted(1.0f - change.Share()));
}

Pose BlendByBoolNode::Evaluate(const AnimFrame& frame)
{
	const Pose fading = change.From() >= 0 ? Input(change.From()).Evaluate(frame) : Pose();
	return change.Apply(Input(shown).Evaluate(frame), fading, frame);
}

void BlendByBoolNode::Describe(nlohmann::json& now) const
{
	now["Shows"] = shown == 1 ? "True" : "False";
	now["Blended in"] = Rounded(change.Share());
}

// ---------------------------------------------------------------------------------------------------------------------
// Blend By Enum

void BlendByEnumNode::Bind(AnimLoader& load)
{
	const AnimEnum* of = nullptr;
	for (const Input& input : place.inputs)
		if (input.path == "value") of = load.graph.expressions.all[input.expression].type.of;

	for (size_t i = 0; i < entries.size(); ++i)
	{
		entries[i].entry = of ? of->Find(entries[i].value) : -1;
		if (of && entries[i].entry < 0) load.Mistake("entries." + std::to_string(i) + ".value", of->name + " has no \"" + entries[i].value + "\"" + DidYouMean(entries[i].value, of->entries));
		if (others.empty() == false && entries[i].value == others) other = static_cast<int>(i);
	}
	if (others.empty() == false && other < 0) load.Mistake("others", "there is no pose for \"" + others + "\"");
}

void BlendByEnumNode::Update(const AnimUpdate& u)
{
	int wanted = -1;
	for (size_t i = 0; i < entries.size(); ++i)
		if (entries[i].entry == value.entry) wanted = static_cast<int>(i);
	if (wanted < 0) wanted = other;
	if (wanted < 0) wanted = shown >= 0 ? shown : entries.empty() ? -1 : 0;

	change.Update(u.deltaTime);
	if (shown < 0) shown = wanted;
	else if (wanted != shown)
	{
		change.Start(shown, entries[wanted].time, blend, *u.character);
		shown = wanted;
	}
	if (shown < 0) return;

	const AnimUpdate below = u.GoingOn(again == ShownAgain::GoOn);
	entries[shown].pose.Update(below);
	if (change.From() >= 0) entries[change.From()].pose.Update(below.Weighted(1.0f - change.Share()));
}

Pose BlendByEnumNode::Evaluate(const AnimFrame& frame)
{
	if (shown < 0) return frame.skeleton->RestPose();
	const Pose fading = change.From() >= 0 ? entries[change.From()].pose.Evaluate(frame) : Pose();
	return change.Apply(entries[shown].pose.Evaluate(frame), fading, frame);
}

void BlendByEnumNode::Describe(nlohmann::json& now) const
{
	if (shown < 0) return;
	now["Shows"] = entries[shown].value;
	now["Blended in"] = Rounded(change.Share());
}

// ---------------------------------------------------------------------------------------------------------------------
// Blend By Int

void BlendByIntNode::Update(const AnimUpdate& u)
{
	const int wanted = entries.empty() ? -1 : std::clamp(value, 0, static_cast<int>(entries.size()) - 1);
	change.Update(u.deltaTime);
	if (wanted < 0) return;

	if (shown < 0) shown = wanted;
	else if (wanted != shown)
	{
		change.Start(shown, entries[wanted].time, blend, *u.character);
		shown = wanted;
	}

	const AnimUpdate below = u.GoingOn(again == ShownAgain::GoOn);
	entries[shown].pose.Update(below);
	if (change.From() >= 0) entries[change.From()].pose.Update(below.Weighted(1.0f - change.Share()));
}

Pose BlendByIntNode::Evaluate(const AnimFrame& frame)
{
	if (shown < 0) return frame.skeleton->RestPose();
	const Pose fading = change.From() >= 0 ? entries[change.From()].pose.Evaluate(frame) : Pose();
	return change.Apply(entries[shown].pose.Evaluate(frame), fading, frame);
}

void BlendByIntNode::Describe(nlohmann::json& now) const
{
	if (shown < 0) return;
	now["Shows"] = shown;
	now["Blended in"] = Rounded(change.Share());
}

// ---------------------------------------------------------------------------------------------------------------------
// Blend, Blend Multi

void BlendNode::Update(const AnimUpdate& u)
{
	const float asked = std::clamp(weight, 0.0f, 1.0f);
	shown = shown < 0.0f ? asked : Anim::Fade(shown, asked, fade, u.deltaTime);
	if (shown < 1.0f) a.Update(u.Weighted(1.0f - shown));
	if (shown > 0.0f) b.Update(u.Weighted(shown));
}

Pose BlendNode::Evaluate(const AnimFrame& frame)
{
	if (shown <= 0.0f) return a.Evaluate(frame);
	if (shown >= 1.0f) return b.Evaluate(frame);
	return Anim::Blend(a.Evaluate(frame), b.Evaluate(frame), shown);
}

void BlendNode::Describe(nlohmann::json& now) const
{
	now["B shows"] = Rounded(std::max(0.0f, shown));
}

void BlendMultiNode::Update(const AnimUpdate& u)
{
	shares.assign(poses.size(), 0.0f);
	float all = 0.0f;
	for (size_t i = 0; i < poses.size(); ++i) all += shares[i] = std::max(0.0f, poses[i].weight);
	if (all <= 1e-5f && shares.empty() == false) shares[0] = all = 1.0f;

	for (size_t i = 0; i < poses.size(); ++i)
		if ((shares[i] /= all) > 0.0f) poses[i].pose.Update(u.Weighted(shares[i]));
}

Pose BlendMultiNode::Evaluate(const AnimFrame& frame)
{
	Pose result;
	float done = 0.0f;
	for (size_t i = 0; i < shares.size() && i < poses.size(); ++i)
	{
		if (shares[i] <= 0.001f) continue;
		done += shares[i];
		Pose pose = poses[i].pose.Evaluate(frame);
		result = result.Empty() ? std::move(pose) : Anim::Blend(std::move(result), pose, shares[i] / done);
	}
	return result.Empty() ? frame.skeleton->RestPose() : result;
}

void BlendMultiNode::Describe(nlohmann::json& now) const
{
	for (size_t i = 0; i < shares.size(); ++i) now["Pose " + std::to_string(i + 1)] = Rounded(shares[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Layered Blend

// How a branch comes in over `depth` bones: 1/depth more with every step down from where it begins. Branches add up in
// their order, so that a later one with a depth below 0 takes a hand out of an arm.
const std::vector<float>& BoneCover::Get(const Pose& pose, const std::vector<BoneBranch>& branches, int mask, float weight, float fade, const AnimFrame& frame)
{
	const AnimSkeleton& skeleton = *pose.skeleton;
	if (chosenIn != &skeleton || chosenMask != mask)
	{
		chosenIn = &skeleton;
		chosenMask = mask;

		const std::vector<float>* fromMask = mask >= 0 ? &frame.character->Graph()->masks[mask].weights : nullptr;
		if (fromMask && fromMask->size() == skeleton.names.size()) chosen = *fromMask;
		else chosen.assign(skeleton.names.size(), branches.empty() ? 1.0f : 0.0f);

		for (const BoneBranch& branch : branches)
		{
			const int first = skeleton.FindBone(branch.bone.name);
			const float each = branch.depth == 0 ? 1.0f : 1.0f / static_cast<float>(branch.depth);
			for (int i = first; first >= 0 && i < skeleton.BoneCount(); ++i)
				if (const int steps = skeleton.StepsBetween(i, first); steps >= 0) chosen[i] = std::clamp(chosen[i] + each * static_cast<float>(steps + 1), 0.0f, 1.0f);
		}
	}

	// Every bone goes to its new share at the same pace, so a mask can change while something shows.
	const bool first = covers.size() != chosen.size() || frame.restarted;
	if (first) covers = chosen;
	shares.resize(covers.size());
	for (size_t i = 0; i < shares.size(); ++i)
	{
		if (first == false) covers[i] = Anim::Fade(covers[i], chosen[i], fade, frame.deltaTime);
		shares[i] = covers[i] * weight;
	}
	return shares;
}

void LayeredBlendNode::Update(const AnimUpdate& u)
{
	base.Update(u);
	for (PoseLayer& layer : layers)
	{
		const float asked = std::clamp(layer.weight, 0.0f, 1.0f);
		layer.shown = layer.shown < 0.0f ? asked : Anim::Fade(layer.shown, asked, layer.fade, u.deltaTime);
		if (layer.shown > 0.0f) layer.pose.Update(u.Weighted(layer.shown));
	}
}

Pose LayeredBlendNode::Evaluate(const AnimFrame& frame)
{
	Pose result = base.Evaluate(frame);
	for (PoseLayer& layer : layers)
	{
		if (layer.shown <= 0.0f || layer.pose.node == nullptr)
		{
			layer.cover.Forget();
			continue;
		}

		const std::vector<float>& shares = layer.cover.Get(result, layer.branches, layer.mask.index, layer.shown, layer.fade, frame);
		const Pose over = layer.pose.Evaluate(frame);
		result = layer.rotation == LayerRotation::Character ? Anim::BlendBonesInModel(std::move(result), over, shares) : Anim::BlendBones(std::move(result), over, shares);
	}
	return result;
}

void LayeredBlendNode::Describe(nlohmann::json& now) const
{
	for (size_t i = 0; i < layers.size(); ++i)
		now[layers.size() > 1 ? "Layer " + std::to_string(i + 1) : std::string("Layer")] = Rounded(std::max(0.0f, layers[i].shown));
}

// ---------------------------------------------------------------------------------------------------------------------
// Slot

void SlotNode::Bind(AnimLoader& load)
{
	if (name.empty()) load.Mistake("name", "the slot has no name");
	else
	{
		slot = load.Slot(name);
		if (std::find(load.graph.definedSlots.begin(), load.graph.definedSlots.end(), name) == load.graph.definedSlots.end()) load.Mistake("name", load.graph.NoSlot(name));
	}
}

void SlotNode::Update(const AnimUpdate& u)
{
	change.Update(u.deltaTime);
	old.time += u.deltaTime * old.pace;

	skeleton = u.character->Graph()->skeleton.get();
	const bool wasShown = updated + 1 == u.number;
	updated = u.number;
	lastStretch = false;

	if (slot >= 0)
	{
		AnimInstance::SlotPlay& play = u.character->Slot(slot);
		play.mirroredAbove = u.mirrored;
		const unsigned wanted = play.over ? 0 : play.id;
		const bool moved = play.movedIn == u.number;

		if (wanted != shown)
		{
			old = now;
			oldAt = now.time;
			oldMontage = shown != 0;
			lastStretch = wasShown && shown != 0 && play.over && play.id == shown && moved;   // it came to its end
			change.Start(shown ? 1 : 0, wanted ? play.settings.blendIn : play.settings.blendOut, blend, *u.character);
			cutSmoother = PoseSmoother();
			cuts = play.cuts;
			shown = wanted;
		}
		if (shown)
		{
			if (cuts != play.cuts) cutSmoother.Start(play.montage->change);
			cuts = play.cuts;
			const AnimMontage::Piece* piece = play.piece >= 0 ? &play.montage->pieces[play.piece] : nullptr;
			now = { play.clip, play.clipTime, play.pace, play.loops, play.settings.mirrored, piece ? piece->from : 0.0f, piece ? piece->to : 0.0f, play.MovesRoot(), moved ? play.moved : RootMotion() };
		}

		if (wasShown == false) old.moves = false;   // where it was is long ago

		if (lastStretch)
		{
			// The rest of the way, as far as the montage says.
			old.motion = old.moves ? play.moved : RootMotion();
			oldAt = play.clipTime;
		}
		else if (change.RootGoesOver()) MoveOld(u.deltaTime);

		if ((shown != 0 && now.moves) || (oldMontage && old.moves && (change.RootGoesOver() || lastStretch))) u.character->RootMoves();
	}

	const bool adds = (shown && IsAdditive(now)) || (change.From() == 1 && IsAdditive(old));
	if (shown == 0 || input == SlotInput::RunsOn || change.From() == 0 || adds) pose.Update(adds ? u : u.Heard(1.0f - Weight()));
}

void SlotNode::MoveOld(float deltaTime)
{
	old.motion = {};
	if (old.moves == false || old.clip < 0) return;

	float to = oldAt + deltaTime * old.pace;
	const float length = skeleton->clips[old.clip].length;
	if (old.loops && length > 0.0f && (to > length || to < 0.0f))
	{
		const bool back = to < 0.0f;
		old.motion = skeleton->RootMoved(old.clip, oldAt, back ? 0.0f : length);
		oldAt = back ? length : 0.0f;
		to = std::clamp(back ? to + length : to - length, 0.0f, length);
	}
	else to = std::clamp(to, std::min(oldAt, old.from), std::max(oldAt, old.to));

	old.motion = old.motion * skeleton->RootMoved(old.clip, oldAt, to);
	oldAt = to;
}

bool SlotNode::IsAdditive(const Played& played) const { return played.clip >= 0 && skeleton && skeleton->clips[played.clip].kind != PoseKind::Whole; }

Pose SlotNode::Evaluate(const AnimFrame& frame)
{
	// The input is asked once: it may be needed below an additive clip and on its way out as well.
	const bool alone = shown && IsAdditive(now) == false && change.From() != 0 && (change.From() != 1 || IsAdditive(old) == false);
	const Pose below = alone ? Pose() : pose.Evaluate(frame);
	const auto played = [&](const Played& each, bool isNow)
	{
		Pose own = frame.skeleton->Play(each.clip, each.time, each.loops);
		if (each.mirrored)
		{
			if (sidesOf != frame.skeleton) sidesOf = frame.skeleton, others = Anim::OtherSides(*sidesOf);
			own = Anim::Mirror(own, others, {});
		}
		if (isNow) own = cutSmoother.Apply(std::move(own), frame);
		if (own.kind != PoseKind::Whole) return Anim::ApplyAdditive(below, own);   // the root motion stays that of the input
		own.rootMotion = MotionOf(each);
		return own;
	};

	Pose result = shown ? played(now, true) : below;
	const Pose fading = change.From() == 1 ? played(old, false) : change.From() == 0 ? below : Pose();

	// A montage that goes on its way out says itself how it moves, also when its pose only eases out.
	const RootMotion going = MotionOf(old);
	result = change.Apply(std::move(result), fading, frame, oldMontage && IsAdditive(old) == false ? &going : nullptr);
	if (lastStretch && IsAdditive(old) == false) result.rootMotion = going;   // its last frame counts in full
	return result;
}

float SlotNode::Weight() const
{
	return shown ? change.Share() : now.clip >= 0 ? 1.0f - change.Share() : 0.0f;
}

void SlotNode::Describe(nlohmann::json& now) const
{
	now["Plays"] = shown != 0;
	now["Covers"] = Rounded(Weight());
}

// ---------------------------------------------------------------------------------------------------------------------
// Turn Chain

void TurnChainNode::Update(const AnimUpdate& u)
{
	const glm::vec3 wanted(std::clamp(yaw, -yawLimit, yawLimit), std::clamp(pitch, -pitchLimit, pitchLimit), roll);
	const float step = speed * u.deltaTime;

	turned = started && speed > 0.0f ? turned + glm::clamp(wanted - turned, glm::vec3(-step), glm::vec3(step)) : wanted;
	started = true;
	BoneControlNode::Update(u);
}

void TurnChainNode::Solve(Pose& changed, const AnimFrame&)
{
	if (turned == glm::vec3(0.0f)) return;

	TurnBones(changed, bones, turned, around);
}

void TurnBones(Pose& changed, const std::vector<TurnBone>& bones, const glm::vec3& turned, TurnAround around)
{
	for (const TurnBone& part : bones)
	{
		const int number = part.bone.In(changed);
		if (number < 0) continue;
		const glm::quat turn = Anim::Turn(turned.x * part.yaw, turned.y * part.pitch, turned.z * part.roll);

		if (around == TurnAround::Bone)
		{
			BoneTransform& bone = changed.local[number];
			bone.rotation = glm::normalize(bone.rotation * turn);
			continue;
		}

		BoneTransform bone = changed.GetModel(number);
		bone.rotation = glm::normalize(turn * bone.rotation);
		changed.SetModel(number, bone);
	}
}

void TurnChainNode::Describe(nlohmann::json& now) const
{
	BoneControlNode::Describe(now);
	now["Turned"] = { Rounded(turned.x), Rounded(turned.y), Rounded(turned.z) };
}
