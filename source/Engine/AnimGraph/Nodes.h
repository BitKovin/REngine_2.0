#pragma once

#include "AnimNode.h"
#include "BlendSpace.h"

// The nodes of the anim graph, except the state machine (StateMachine.h).

class AnimGraphAsset;

// ---------------------------------------------------------------------------------------------------------------------
// What plays

struct PlayClipNode : AnimNode
{
	ANIM_NODE(PlayClipNode, "Play Clip", "Clips", "Plays a clip of the model");

	ANIM_PIN(ClipRef, clip, "Which clip", Group{ "Clip" });
	ANIM_PIN(float, rate, "How fast. Negative plays backwards", Group{ "Clip" }, Unit{ "x" }, InPanel{}) = 1.0f;
	ANIM_PIN(float, start, "Where it begins", Group{ "Clip" }, Unit{ "s" }, InPanel{}) = 0.0f;
	ANIM_PIN(bool, loop, "Off: it stays on its last frame", Group{ "Clip" }, InPanel{}) = true;
	ANIM_SETTING(ShownAgain, again, "Where the clip is when its branch is shown again after a while", Label{ "Shown again" }, Group{ "Clip" }) = ShownAgain::StartOver;
	ANIM_SETTING(float, change, "How long it takes when another clip is chosen", Label{ "Change" }, Group{ "Clip" }, Unit{ "s" }) = 0.2f;
	ANIM_SETTING(float, eventsFrom, "Its events come only while at least this much of it shows.", Label{ "From weight" }, Group{ "Events" }, Range{ 0.0f, 1.0f }) = 0.5f;

	ANIM_STATE(int, playing) = -1;
	ANIM_STATE(float, time) = 0.0f;
	PoseSmoother smoother;
	bool loops = true;
	const AnimClip* source = nullptr;   // the one that plays

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds& kinds) const override { return kinds.chosen("clip"); }
	bool GoesOn() const override { return again == ShownAgain::GoOn; }
	float TimeLeft() const override;
	void Describe(nlohmann::json& now) const override;
};

ANIM_ENUM(ClipTime, Seconds, Frames, Share);

struct EvaluateClipNode : AnimNode
{
	ANIM_NODE(EvaluateClipNode, "Evaluate Clip", "Clips", "Shows one moment of a clip: the time is a value, it does not play by itself");

	ANIM_PIN(ClipRef, clip, "Which clip", Group{ "Clip" });
	ANIM_PIN(float, time, "The moment it shows", Group{ "Clip" }) = 0.0f;
	ANIM_SETTING(ClipTime, unit, "What the time is counted in. Frames: 30 a second. Share: 0 is the start of the clip, 1 its end", Label{ "Time in" }, Group{ "Clip" }) = ClipTime::Seconds;
	ANIM_PIN(bool, loop, "On: past the end it begins again. Off: it stays on the last frame", Group{ "Clip" }, InPanel{}) = false;
	ANIM_SETTING(float, change, "How long it takes when another clip is chosen", Label{ "Change" }, Group{ "Clip" }, Unit{ "s" }) = 0.2f;

	ANIM_STATE(int, playing) = -1;
	PoseSmoother smoother;
	const AnimClip* source = nullptr;
	float at = 0.0f;                    // seconds
	bool loops = false;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds& kinds) const override { return kinds.chosen("clip"); }
	void Describe(nlohmann::json& now) const override;
};

struct RandomClip
{
	ANIM_STRUCT(RandomClip);

	ANIM_SETTING(ClipRef, clip, "Which clip");
	ANIM_SETTING(float, chance, "How often, compared with the others") = 1.0f;
	ANIM_SETTING(int, least, "It plays at least this many times in a row", Label{ "From" }) = 1;
	ANIM_SETTING(int, most, "And at most this many times", Label{ "To" }) = 1;
};

struct RandomClipsNode : AnimNode
{
	ANIM_NODE(RandomClipsNode, "Random Clips", "Clips", "One clip after the other, by chance: an idle that is never the same");

	ANIM_SETTING(std::vector<RandomClip>, clips, "", Label{ "Clip" }, Group{ "Clips" });
	ANIM_PIN(float, rate, "How fast", Group{ "Play" }, Unit{ "x" }, InPanel{}) = 1.0f;
	ANIM_SETTING(float, change, "How long it takes from one clip to the next", Label{ "Change" }, Group{ "Play" }, Unit{ "s" }) = 0.3f;
	ANIM_SETTING(bool, repeats, "On: the same clip may be picked twice in a row", Label{ "May repeat" }, Group{ "Play" }) = false;
	ANIM_SETTING(float, eventsFrom, "Its events come only while at least this much of it shows.", Label{ "From weight" }, Group{ "Events" }, Range{ 0.0f, 1.0f }) = 0.5f;

	ANIM_STATE(int, picked) = -1;
	ANIM_STATE(int, rounds) = 0;        // that are left of it
	ANIM_STATE(float, time) = 0.0f;
	PoseSmoother smoother;
	const AnimClip* source = nullptr;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds& kinds) const override { return clips.empty() ? PoseKind::Whole : kinds.chosen("clips"); }
	void Fit(const AnimGraphAsset&) override { if (picked >= static_cast<int>(clips.size())) picked = -1; }
	void Describe(nlohmann::json& now) const override;

private:

	int Pick() const;
};

struct RestPoseNode : AnimNode
{
	ANIM_NODE(RestPoseNode, "Rest Pose", "Clips", "The model as it was made, without any clip");

	Pose Evaluate(const AnimFrame& frame) override { return frame.skeleton->RestPose(); }
};

// Gives a pose a name, so that it can be used in other places without a wire: in states and in functions. It is worked out once
// a frame, however many use it.
struct CachePoseNode : AnimNode
{
	ANIM_NODE(CachePoseNode, "Cache Pose", "Cached Poses", "Gives the pose a name. Use Cached Pose has it anywhere, in states and functions too");

	ANIM_POSE_IN(pose, "The pose");
	ANIM_SETTING(std::string, name, "What Use Cached Pose calls it", Group{ "Pose" });

	void Bind(AnimLoader& load) override;
	void Update(const AnimUpdate& u) override { pose.Update(u); }
	Pose Evaluate(const AnimFrame& frame) override { return pose.Evaluate(frame); }
	float TimeLeft() const override { return pose.TimeLeft(); }
};

// Never in a graph that runs: the loader takes the node that caches the pose instead.
struct UseCachedPoseNode : AnimNode
{
	ANIM_NODE(UseCachedPoseNode, "Use Cached Pose", "Cached Poses", "A pose that Cache Pose has given a name");

	ANIM_SETTING(std::string, name, "The name it was given in Cache Pose", Label{ "Pose" }, Group{ "Pose" });

	Pose Evaluate(const AnimFrame& frame) override { return frame.skeleton->RestPose(); }
};

struct SavedPoseNode : AnimNode
{
	ANIM_NODE(SavedPoseNode, "Pose Snapshot", "Cached Poses", "A pose the game has kept with SavePose: how a body lies when it stands up again");

	ANIM_SETTING(std::string, name, "What the game calls it in SavePose", Group{ "Pose" });

	void Bind(AnimLoader& load) override;
	Pose Evaluate(const AnimFrame& frame) override;
};

struct BlendSpaceNode : AnimNode
{
	ANIM_NODE(BlendSpaceNode, "Blend Space", "Clips", "Mixes clips by where one or two values are between them");

	ANIM_PIN(BlendSpaceRef, space, "Which one. Changing it keeps the time", Label{ "File" }, Group{ "Blend space" });
	ANIM_PIN(float, x, "Where it is on the horizontal axis", Label{ "X" }, Group{ "Blend space" }) = 0.0f;
	ANIM_PIN(float, y, "Where it is on the vertical axis", Label{ "Y" }, Group{ "Blend space" }) = 0.0f;
	ANIM_PIN(float, rate, "How fast it plays", Group{ "Blend space" }, Unit{ "x" }, InPanel{}) = 1.0f;
	ANIM_SETTING(ShownAgain, again, "What happens when its branch is shown again after a while", Label{ "Shown again" }, Group{ "Blend space" }) = ShownAgain::StartOver;
	ANIM_SETTING(float, change, "How long it takes when another file is chosen", Label{ "Change" }, Group{ "Blend space" }, Unit{ "s" }) = 0.3f;
	ANIM_SETTING(float, eventsFrom, "The events of its heaviest clip come only while at least this much of the node shows", Label{ "From weight" }, Group{ "Events" }, Range{ 0.0f, 1.0f }) = 0.5f;

	ANIM_STATE(BlendSpacePlayer, player);
	ANIM_STATE(int, playing) = -1;
	PoseSmoother smoother;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds& kinds) const override { return kinds.chosen("space"); }
	void Fit(const AnimGraphAsset& changed) override;
	bool GoesOn() const override { return again == ShownAgain::GoOn; }
	void Describe(nlohmann::json& now) const override;

private:

	const AnimGraphAsset* graph = nullptr;
};

struct EvaluateBlendSpaceNode : AnimNode
{
	ANIM_NODE(EvaluateBlendSpaceNode, "Evaluate Blend Space", "Clips", "Shows one moment of a blend space: the time is a value, it does not play by itself");

	ANIM_PIN(BlendSpaceRef, space, "Which one", Label{ "File" }, Group{ "Blend space" });
	ANIM_PIN(float, x, "Where it is on the horizontal axis", Label{ "X" }, Group{ "Blend space" }) = 0.0f;
	ANIM_PIN(float, y, "Where it is on the vertical axis", Label{ "Y" }, Group{ "Blend space" }) = 0.0f;
	ANIM_PIN(float, time, "0 is the start of the clips, 1 their end", Group{ "Blend space" }, Range{ 0.0f, 1.0f }) = 0.0f;
	ANIM_SETTING(float, change, "How long it takes when another file is chosen", Label{ "Change" }, Group{ "Blend space" }, Unit{ "s" }) = 0.3f;

	ANIM_STATE(BlendSpacePlayer, player);
	ANIM_STATE(int, playing) = -1;
	PoseSmoother smoother;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	PoseKind Gives(const AnimKinds& kinds) const override { return kinds.chosen("space"); }
	void Fit(const AnimGraphAsset& changed) override;
	void Describe(nlohmann::json& now) const override;

private:

	const AnimGraphAsset* graph = nullptr;
};

// ---------------------------------------------------------------------------------------------------------------------
// What switches

struct BlendByBoolNode : AnimNode
{
	ANIM_NODE(BlendByBoolNode, "Blend By Bool", "Blends", "One of two poses");

	ANIM_POSE_IN(whenTrue, "The pose when true", Label{ "True" });
	ANIM_POSE_IN(whenFalse, "The pose when false", Label{ "False" });
	ANIM_PIN(bool, value, "Which one shows", Group{ "Value" }) = false;
	ANIM_PIN(float, toTrue, "How long it takes to change over", Group{ "Blend" }, Label{ "To true" }, Unit{ "s" }, InPanel{}) = 0.2f;
	ANIM_PIN(float, toFalse, "How long it takes to change back", Group{ "Blend" }, Label{ "To false" }, Unit{ "s" }, InPanel{}) = 0.2f;
	ANIM_SETTING(BlendStyle, blend, "");
	ANIM_SETTING(ShownAgain, again, "What an input does when it is shown again after a while", Label{ "Shown again" }, Group{ "Value" }) = ShownAgain::StartOver;

	ANIM_STATE(int, shown) = -1;
	PoseSwitch change;

	PoseLink& Input(int index) { return index == 1 ? whenTrue : whenFalse; }

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return (shown == 1 ? whenTrue : whenFalse).TimeLeft(); }
	void Describe(nlohmann::json& now) const override;
};

struct EnumEntry
{
	ANIM_STRUCT(EnumEntry);

	ANIM_SETTING(std::string, value, "The value it shows for", Label{ "Shows for" });
	ANIM_POSE_IN(pose, "The pose for this value");
	ANIM_PIN(float, time, "How long it takes to come in", Label{ "Blend in" }, Unit{ "s" }, InPanel{}) = 0.2f;

	int entry = -1;   // in the enum
};

struct BlendByEnumNode : AnimNode
{
	ANIM_NODE(BlendByEnumNode, "Blend By Enum", "Blends", "One pose for each value of an enum");

	ANIM_PIN(AnyEnum, value, "Which one shows", Group{ "Value" });
	ANIM_SETTING(std::vector<EnumEntry>, entries, "", Group{ "Value" });
	ANIM_SETTING(std::string, others, "What shows for a value without a pose. Empty: what was shown last", Group{ "Value" });
	ANIM_SETTING(ShownAgain, again, "What an input does when it is shown again after a while", Label{ "Shown again" }, Group{ "Value" }) = ShownAgain::StartOver;
	ANIM_SETTING(BlendStyle, blend, "");

	ANIM_STATE(int, shown) = -1;
	PoseSwitch change;
	int other = -1;

	void Bind(AnimLoader& load) override;
	void Fit(const AnimGraphAsset&) override { if (shown >= static_cast<int>(entries.size())) shown = -1; }
	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return shown >= 0 ? entries[shown].pose.TimeLeft() : -1.0f; }
	void Describe(nlohmann::json& now) const override;
};

struct IntEntry
{
	ANIM_STRUCT(IntEntry);

	ANIM_POSE_IN(pose, "The pose for this number. The first one is 0");
	ANIM_PIN(float, time, "How long it takes to come in", Label{ "Blend in" }, Unit{ "s" }, InPanel{}) = 0.2f;
};

struct BlendByIntNode : AnimNode
{
	ANIM_NODE(BlendByIntNode, "Blend By Int", "Blends", "One of several poses, by its number from 0 on");

	ANIM_PIN(int, value, "Which one shows. Too large: the last one", Group{ "Value" }) = 0;
	ANIM_SETTING(std::vector<IntEntry>, entries, "", Label{ "Pose" }, Group{ "Value" });
	ANIM_SETTING(ShownAgain, again, "What an input does when it is shown again after a while", Label{ "Shown again" }, Group{ "Value" }) = ShownAgain::StartOver;
	ANIM_SETTING(BlendStyle, blend, "");

	ANIM_STATE(int, shown) = -1;
	PoseSwitch change;

	void Fit(const AnimGraphAsset&) override { if (shown >= static_cast<int>(entries.size())) shown = -1; }
	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return shown >= 0 ? entries[shown].pose.TimeLeft() : -1.0f; }
	void Describe(nlohmann::json& now) const override;
};

// ---------------------------------------------------------------------------------------------------------------------
// What mixes

struct BlendNode : AnimNode
{
	ANIM_NODE(BlendNode, "Blend", "Blends", "Two poses, mixed by a weight");

	ANIM_POSE_IN(a, "All of it at a weight of 0", Label{ "A" });
	ANIM_POSE_IN(b, "All of it at a weight of 1", Label{ "B" });
	ANIM_PIN(float, weight, "0 is A, 1 is B", Group{ "Blend" }, Range{ 0.0f, 1.0f }) = 0.5f;
	ANIM_SETTING(float, fade, "How long the weight takes from 0 to 1", Group{ "Blend" }, Unit{ "s" }) = 0.0f;

	float shown = -1.0f;

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return (shown > 0.5f ? b : a).TimeLeft(); }
	void Describe(nlohmann::json& now) const override;
};

struct WeightedPose
{
	ANIM_STRUCT(WeightedPose);

	ANIM_POSE_IN(pose, "One of the poses");
	ANIM_PIN(float, weight, "Its share, compared with the others") = 1.0f;
};

struct BlendMultiNode : AnimNode
{
	ANIM_NODE(BlendMultiNode, "Blend Multi", "Blends", "Any number of poses, each with a weight of its own");

	ANIM_SETTING(std::vector<WeightedPose>, poses, "", Label{ "Pose" });

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	void Describe(nlohmann::json& now) const override;

private:

	std::vector<float> shares;   // together 1; the first one has it all when no pose has a weight
};

ANIM_ENUM(LayerRotation, Parent, Character);

// A bone and all that hangs on it.
struct BoneBranch
{
	ANIM_STRUCT(BoneBranch);

	ANIM_SETTING(BoneRef, bone, "The bone it begins at");
	ANIM_SETTING(int, depth, "Over how many bones it comes in. 0: all of it from the first bone on. Below 0: this branch is taken out again") = 0;
};

// Which bones something is put on, and how much of it each takes. A change of the mask is followed at an even pace.
class BoneCover
{
public:

	// Of the skeleton of `pose`. With neither branches nor a mask it is every bone.
	const std::vector<float>& Get(const Pose& pose, const std::vector<BoneBranch>& branches, int mask, float weight, float fade, const AnimFrame& frame);
	void Forget() { covers.clear(); }
	const std::vector<float>& Covers() const { return covers; }     // without the weight

private:

	std::vector<float> covers, shares;
	std::vector<float> chosen;      // what the shares go to: of this skeleton and this mask
	const AnimSkeleton* chosenIn = nullptr;
	int chosenMask = -2;
};

struct PoseLayer
{
	ANIM_STRUCT(PoseLayer);

	ANIM_POSE_IN(pose, "Goes over what is below, on the bones that are chosen", Whole{});
	ANIM_SETTING(std::vector<BoneBranch>, branches, "Bones it covers, each with all that hangs on it", Label{ "Branches" });
	ANIM_PIN(MaskRef, mask, "A mask of the skeleton's file, before the branches. With neither it covers all bones");
	ANIM_PIN(float, weight, "How much of it shows. A yes or no fits too", Range{ 0.0f, 1.0f }) = 1.0f;
	ANIM_SETTING(float, fade, "How long weight and mask take to change", Unit{ "s" }) = 0.2f;
	ANIM_SETTING(LayerRotation, rotation, "Character: what it holds stays level while the hips sway") = LayerRotation::Parent;

	float shown = -1.0f;            // the weight now; -1 = it has not run yet
	BoneCover cover;
};

struct LayeredBlendNode : AnimNode
{
	ANIM_NODE(LayeredBlendNode, "Layered Blend", "Blends", "Puts parts of poses over a base");

	ANIM_POSE_IN(base, "The whole body", Whole{});
	ANIM_SETTING(std::vector<PoseLayer>, layers, "", Label{ "Layer" });

	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return base.TimeLeft(); }
	void Describe(nlohmann::json& now) const override;
};

// ---------------------------------------------------------------------------------------------------------------------
// Clips from the game

ANIM_ENUM(SlotInput, RunsOn, Pauses);

struct SlotNode : AnimNode
{
	ANIM_NODE(SlotNode, "Slot", "Clips", "Shows the montages and clips the game plays in it, and its input otherwise. An additive one is added to the input");

	ANIM_POSE_IN(pose, "Shown while nothing plays", Whole{});
	ANIM_SETTING(std::string, name, "What montages and the game call it", Group{ "Slot" });
	ANIM_SETTING(SlotInput, input, "What the input does while a clip covers it", Group{ "Slot" }) = SlotInput::RunsOn;
	ANIM_SETTING(float, blendIn, "Unless the game says otherwise", Label{ "Blend in" }, Group{ "Slot" }, Unit{ "s" }) = 0.2f;
	ANIM_SETTING(float, blendOut, "Unless the game says otherwise", Label{ "Blend out" }, Group{ "Slot" }, Unit{ "s" }) = 0.2f;
	ANIM_SETTING(BlendStyle, blend, "");

	int slot = -1;
	unsigned shown = 0;    // what covers the input: the number of its Play, 0 = nothing
	PoseSwitch change;

	void Bind(AnimLoader& load) override;
	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	float TimeLeft() const override { return pose.TimeLeft(); }
	float Weight() const;
	void Describe(nlohmann::json& now) const override;

private:

	// What it shows of a montage: one moment of one clip.
	struct Played
	{
		int clip = -1;
		float time = 0.0f, pace = 1.0f;
		bool loops = false, mirrored = false;
		float from = 0.0f, to = 0.0f;        // what the montage takes of the clip
		bool moves = false;                  // the character, by its root
		RootMotion motion;                   // in this frame, not mirrored
	};
	Played now, old;
	float oldAt = 0.0f;                   // the clip time up to which the root of `old` has been taken
	bool oldMontage = false;              // what is on its way out was a montage, not the input
	bool lastStretch = false;             // of a montage that ended in this frame
	unsigned updated = 0;                 // the frame of the last Update
	unsigned cuts = 0;                    // of the montage that is shown: the motion eases over each
	PoseSmoother cutSmoother;
	const AnimSkeleton* skeleton = nullptr;
	const AnimSkeleton* sidesOf = nullptr;
	std::vector<int> others;

	bool IsAdditive(const Played& played) const;
	void MoveOld(float deltaTime);        // its root goes on while it fades
	static RootMotion MotionOf(const Played& played) { return played.mirrored ? played.motion.Mirrored() : played.motion; }
};

// ---------------------------------------------------------------------------------------------------------------------
// Bones

ANIM_ENUM(TurnAround, Character, Bone);

struct TurnBone
{
	ANIM_STRUCT(TurnBone);

	ANIM_SETTING(BoneRef, bone, "Which bone");
	ANIM_SETTING(float, yaw, "Its share of the yaw") = 1.0f;
	ANIM_SETTING(float, pitch, "Its share of the pitch") = 1.0f;
	ANIM_SETTING(float, roll, "Its share of the roll") = 1.0f;
};

// yaw, pitch, roll in degrees
void TurnBones(Pose& changed, const std::vector<TurnBone>& bones, const glm::vec3& turned, TurnAround around);

struct TurnChainNode : BoneControlNode
{
	ANIM_NODE(TurnChainNode, "Turn Chain", "Bones", "Turns a few bones, each by its share: aiming, looking");

	ANIM_PIN(float, yaw, "As the character's own rotation counts it", Group{ "Turn" }, Unit{ "deg" }) = 0.0f;
	ANIM_PIN(float, pitch, "Down", Group{ "Turn" }, Unit{ "deg" }) = 0.0f;
	ANIM_PIN(float, roll, "To the side", Group{ "Turn" }, Unit{ "deg" }, InPanel{}) = 0.0f;
	ANIM_SETTING(TurnAround, around, "Whose axes it turns about", Group{ "Turn" }) = TurnAround::Character;
	ANIM_SETTING(std::vector<TurnBone>, bones, "", Group{ "Bones" });
	ANIM_SETTING(float, yawLimit, "The most it turns to a side", Label{ "Yaw" }, Group{ "Limits" }, Unit{ "deg" }) = 180.0f;
	ANIM_SETTING(float, pitchLimit, "The most it turns up or down", Label{ "Pitch" }, Group{ "Limits" }, Unit{ "deg" }) = 180.0f;
	ANIM_PIN(float, speed, "How fast it may turn. 0: at once", Group{ "Limits" }, Unit{ "deg/s" }, InPanel{}) = 0.0f;

	void Update(const AnimUpdate& u) override;
	void Solve(Pose& changed, const AnimFrame& frame) override;
	void Describe(nlohmann::json& now) const override;

private:

	glm::vec3 turned = glm::vec3(0.0f);   // yaw, pitch, roll as shown
	bool started = false;
};
