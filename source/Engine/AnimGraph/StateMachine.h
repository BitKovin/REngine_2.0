#pragma once

#include "AnimNode.h"

// States with a pose each, and arrows between them with a rule: "scared and speed < 1".

struct MachineState
{
	ANIM_STRUCT(MachineState);

	ANIM_SETTING(std::string, name, "Also what TimeSince and StateWeight ask for", Group{ "State" });
	ANIM_POSE_IN(pose, "What it shows");
	ANIM_SETTING(ShownAgain, again, "What its clips do when it is entered again", Label{ "Entered" }, Group{ "State" }) = ShownAgain::StartOver;
	ANIM_SETTING(std::string, onEnter, "A notify it sends when it is entered", Label{ "When entered" }, Group{ "Events" });
	ANIM_SETTING(std::string, onShown, "A notify it sends when it is blended in all the way", Label{ "When blended in" }, Group{ "Events" });
	ANIM_SETTING(std::string, onLeave, "A notify it sends when it is left", Label{ "When left" }, Group{ "Events" });
};

ANIM_ENUM(Interrupt, AnyTime, WhenDone);

struct MachineArrow
{
	ANIM_STRUCT(MachineArrow);

	ANIM_SETTING(std::vector<std::string>, from, "The states it leaves; \"*\" = every state", Group{ "Rule" });
	ANIM_SETTING(std::string, to, "The state it goes to", Group{ "Rule" });
	ANIM_RULE(when, "Takes it when this is true", Group{ "Rule" }) = RuleRef(ValueType{ ValueKind::Bool });
	ANIM_SETTING(int, priority, "The lower one is tried first", Group{ "Rule" }) = 1;
	ANIM_SETTING(float, wait, "Not again until this long after it was taken", Label{ "Not again for" }, Group{ "Rule" }, Unit{ "s" }) = 0.0f;
	ANIM_SETTING(bool, off, "For trying things out", Group{ "Rule" }) = false;
	ANIM_RULE(time, "How long the change takes", Group{ "Blend" }, Unit{ "s" }) = RuleRef(ValueType{ ValueKind::Float }, "0.2");
	ANIM_SETTING(BlendStyle, blend, "");
	ANIM_SETTING(Interrupt, interrupt, "Whether another arrow may be taken before this change is over", Group{ "More" }) = Interrupt::AnyTime;
	ANIM_SETTING(std::string, onTaken, "A notify it sends when it is taken", Label{ "Notify" }, Group{ "More" });
	ANIM_SETTING(std::string, name, "Shown on the arrow instead of its rule", Group{ "More" });

	int target = -1;
	float since = 1e6f;   // seconds since it was taken
};

ANIM_ENUM(FirstFrame, AtOnce, Blends);

struct StateMachineNode : AnimNode, AnimStates
{
	ANIM_NODE(StateMachineNode, "State Machine", "Blends", "One pose for each state, and rules for going from one to another");

	ANIM_SETTING(std::string, start, "The first state", Group{ "Machine" });
	ANIM_SETTING(ShownAgain, again, "When its branch is shown again after a while", Label{ "Shown again" }, Group{ "Machine" }) = ShownAgain::GoOn;
	ANIM_SETTING(int, perFrame, "The most arrows it follows in one frame", Label{ "Per frame" }, Group{ "Machine" }) = 3;
	ANIM_SETTING(FirstFrame, firstFrame, "At once: a character that appears crouched is crouched. Blends: it goes down first", Label{ "First frame" }, Group{ "Machine" }) = FirstFrame::AtOnce;
	ANIM_SETTING(std::vector<MachineState>, states, "");
	ANIM_SETTING(std::vector<MachineArrow>, arrows, "");

	ANIM_STATE(int, current) = -1;
	ANIM_STATE(float, inState) = 0.0f;
	ANIM_STATE(std::vector<float>, left);   // how long ago each state was left

	void Bind(AnimLoader& load) override;
	void Fit(const AnimGraphAsset&) override { if (current >= static_cast<int>(states.size()) || left.size() != states.size()) current = -1; }
	void Update(const AnimUpdate& u) override;
	Pose Evaluate(const AnimFrame& frame) override;
	bool GoesOn() const override { return again == ShownAgain::GoOn; }
	float TimeLeft() const override { return current >= 0 ? states[current].pose.TimeLeft() : -1.0f; }
	void Describe(nlohmann::json& now) const override;

	// The state goes by its name. One that the graph no longer has: the machine begins at its first state.
	nlohmann::json Save() const override;
	void Restore(const nlohmann::json& saved) override;

	const AnimStates* States() const override { return this; }
	float TimeInState(int state) const override { return state == current ? inState : 0.0f; }
	float StateTimeLeft(int state) const override { return state >= 0 ? states[state].pose.TimeLeft() : -1.0f; }
	float TimeSince(int state) const override;
	float StateWeight(int state) const override;

	// The arrow that was taken last, for the editor; -1 = none.
	int LastArrow() const { return lastArrow; }
	int From() const { return change.From(); }
	float Share() const { return change.Share(); }

	// A way out of a state: an arrow with its rule as that state asks it.
	struct Way { int state = -1, arrow = -1, when = -1, time = -1; };
	const std::vector<Way>& Ways() const { return ways; }

private:

	std::vector<Way> ways;     // of all states, the first to be tried first
	PoseSwitch change;
	int before = -1;           // the state that is on its way out, also when only its motion runs out
	int lastArrow = -1;
	bool isIn = false;         // the state is blended in all the way, and has said so

	const Way* FindWay(const AnimUpdate& u) const;
};
