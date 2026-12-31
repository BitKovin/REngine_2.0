#include "StateMachine.h"

#include <algorithm>
#include <cmath>

#include "AnimInstance.h"

void StateMachineNode::Bind(AnimLoader& load)
{
	std::vector<std::string> names;
	for (const MachineState& state : states) names.push_back(state.name);

	const auto number = [&names](const std::string& name)
	{
		const auto found = std::find(names.begin(), names.end(), name);
		return found == names.end() ? -1 : static_cast<int>(found - names.begin());
	};

	for (size_t i = 0; i < names.size(); ++i)
		if (number(names[i]) != static_cast<int>(i)) load.Mistake("states." + std::to_string(i) + ".name", "two states are called \"" + names[i] + "\"");

	if (states.empty()) load.Mistake("states", "the machine has no states");
	else if (number(start) < 0) load.Mistake("start", start.empty() ? "no state is the first one" : "no state \"" + start + "\"" + DidYouMean(start, names));

	for (size_t i = 0; i < arrows.size(); ++i)
	{
		MachineArrow& arrow = arrows[i];
		const std::string path = "arrows." + std::to_string(i) + ".";

		arrow.target = number(arrow.to);
		if (arrow.target < 0)
		{
			load.Mistake(path + "to", "no state \"" + arrow.to + "\"" + DidYouMean(arrow.to, names));
			continue;
		}
		if (arrow.from.empty()) load.Mistake(path + "from", "it leaves no state");

		// An arrow from several states is one for each of them: a rule may ask about the state it leaves.
		std::vector<int> leaves;
		for (const std::string& name : arrow.from)
		{
			if (name == "*")
			{
				for (int state = 0; state < static_cast<int>(states.size()); ++state)
					if (state != arrow.target) leaves.push_back(state);
			}
			else if (number(name) < 0) load.Mistake(path + "from", "no state \"" + name + "\"" + DidYouMean(name, names));
			else leaves.push_back(number(name));
		}

		for (size_t k = 0; k < leaves.size(); ++k)
		{
			ExpressionScope scope;
			scope.machine = place.number;
			scope.state = leaves[k];
			scope.states = &names;

			Way way{ leaves[k], static_cast<int>(i) };
			way.time = load.Read(arrow.time, path + "time", scope);
			if (way.time >= 0)
			{
				const AnimExpression& time = load.graph.expressions.all[way.time];
				scope.blend = time.op == AnimOp::Constant ? time.constant.AsFloat() : 0.2f;
			}
			way.when = load.Read(arrow.when, path + "when", scope);
			if (way.when < 0) break;   // the same mistake once
			ways.push_back(way);
		}
	}

	std::stable_sort(ways.begin(), ways.end(), [this](const Way& a, const Way& b) { return arrows[a.arrow].priority < arrows[b.arrow].priority; });
}

nlohmann::json StateMachineNode::Save() const
{
	nlohmann::json saved = AnimNode::Save();
	saved["current"] = current >= 0 ? states[current].name : "";
	saved["isIn"] = isIn;
	return saved;
}

void StateMachineNode::Restore(const nlohmann::json& saved)
{
	const auto name = saved.find("current"), in = saved.find("isIn");
	if (name == saved.end() || name->is_string() == false) return;
	const auto state = std::find_if(states.begin(), states.end(), [&](const MachineState& each) { return each.name == name->get<std::string>(); });
	if (state == states.end()) return;

	AnimNode::Restore(saved);
	current = static_cast<int>(state - states.begin());
	left.resize(states.size(), 1e6f);
	isIn = in != saved.end() && in->is_boolean() && in->get<bool>();   // else it says "blended in" a second time
}

const StateMachineNode::Way* StateMachineNode::FindWay(const AnimUpdate& u) const
{
	if (lastArrow >= 0 && arrows[lastArrow].interrupt == Interrupt::WhenDone && change.Share() < 1.0f) return nullptr;

	for (const Way& way : ways)
	{
		const MachineArrow& arrow = arrows[way.arrow];
		if (way.state != current || arrow.off || arrow.since < arrow.wait) continue;
		if (u.character->IsTrue(way.when)) return &way;
	}
	return nullptr;
}

void StateMachineNode::Update(const AnimUpdate& u)
{
	if (states.empty()) return;

	const bool first = current < 0;
	if (first)
	{
		current = 0;
		for (size_t i = 0; i < states.size(); ++i)
			if (states[i].name == start) current = static_cast<int>(i);
		inState = 0.0f;
		left.assign(states.size(), 1e6f);
		before = lastArrow = -1;
	}
	else
	{
		inState += u.deltaTime;
		for (float& time : left) time += u.deltaTime;
	}

	for (MachineArrow& arrow : arrows) arrow.since += u.deltaTime;
	change.Update(u.deltaTime);
	if (change.Share() >= 1.0f) before = -1;

	const auto send = [&](const std::string& notify, const std::string& from) { if (notify.empty() == false) u.character->Notifies().Send(notify, from, u.weight * u.heard); };
	const bool appears = first && firstFrame == FirstFrame::AtOnce;     // then only the state it ends up in counts
	if (first && appears == false) send(states[current].onEnter, states[current].name);
	if (first) isIn = false;

	const int shown = current;
	const Way* last = nullptr;
	for (int i = 0; i < std::max(1, perFrame); ++i)
	{
		const Way* way = FindWay(u);
		if (way == nullptr) break;

		if (appears == false) send(states[current].onLeave, states[current].name), send(arrows[way->arrow].onTaken, arrows[way->arrow].name);
		left[current] = 0.0f;
		arrows[way->arrow].since = 0.0f;
		lastArrow = way->arrow;
		current = arrows[way->arrow].target;
		inState = 0.0f;
		isIn = false;
		last = way;
		if (appears == false) send(states[current].onEnter, states[current].name);
		if (current == shown) break;   // round in a circle: once a frame
	}

	if (last && current != shown && (first == false || firstFrame == FirstFrame::Blends))
	{
		const float time = last->time >= 0 ? u.character->Value(last->time).AsFloat() : 0.2f;
		change.Start(shown, time, arrows[last->arrow].blend, *u.character);
		before = shown;
	}

	if (appears) send(states[current].onEnter, states[current].name);
	if (isIn == false && change.Share() >= 1.0f)
	{
		isIn = true;
		send(states[current].onShown, states[current].name);
	}

	states[current].pose.Update(u.GoingOn(states[current].again == ShownAgain::GoOn));
	if (change.From() >= 0 && change.From() != current)
		states[change.From()].pose.Update(u.Weighted(1.0f - change.Share()));
}

Pose StateMachineNode::Evaluate(const AnimFrame& frame)
{
	if (current < 0) return frame.skeleton->RestPose();
	const Pose fading = change.From() >= 0 && change.From() != current ? states[change.From()].pose.Evaluate(frame) : Pose();
	return change.Apply(states[current].pose.Evaluate(frame), fading, frame);
}

float StateMachineNode::TimeSince(int state) const
{
	if (state < 0 || state >= static_cast<int>(left.size())) return 1e6f;
	return state == current ? 0.0f : left[state];
}

float StateMachineNode::StateWeight(int state) const
{
	const float share = change.Share();
	return state == current ? share : state == before ? 1.0f - share : 0.0f;
}

void StateMachineNode::Describe(nlohmann::json& now) const
{
	if (current < 0) return;
	now["State"] = states[current].name;
	now["For"] = std::round(inState * 100.0f) / 100.0f;
	now["Blended in"] = std::round(change.Share() * 1000.0f) / 1000.0f;
}
