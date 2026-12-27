#include "PreviewGraph.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

#include "../AnimGraph/Nodes.h"
#include "../AnimGraph/StateMachine.h"
#include "../FileSystem/FileSystem.h"
#include "../MathHelper.hpp"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		double Round(float value)
		{
			return std::isfinite(value) ? std::round(value * 1000.0) / 1000.0 : 0.0;
		}

		json DescribeSpace(const BlendSpace& space)
		{
			json points = json::array();
			for (const BlendSpace::Point& point : space.points)
				points.push_back({ { "clip", point.clipName }, { "found", point.clip >= 0 }, { "at", { Round(point.at.x), Round(point.at.y) } }, { "length", Round(point.length) }, { "steps", point.steps.rounds },
					{ "walks", { Round(point.steps.velocity.x), Round(point.steps.velocity.y) } } });
			std::set<std::pair<int, int>> between;
			for (const auto& triangle : space.triangles) for (int k = 0; k < 3; ++k) between.insert(std::minmax(triangle[k], triangle[(k + 1) % 3]));
			for (const auto& line : space.lines) between.insert(std::minmax(line[0], line[1]));
			json lines = json::array();
			for (const auto& [a, b] : between) lines.push_back({ a, b });
			return { { "name", space.name }, { "points", points }, { "lines", lines }, { "mistakes", space.mistakes } };
		}
	}

	namespace
	{
		json DescribeMontage(const AnimMontage& montage)
		{
			json clips = json::array(), sections = json::array(), marks = json::array(), mistakes = json::array();
			for (const AnimMontage::Piece& piece : montage.pieces) clips.push_back({ { "clip", piece.clipName }, { "found", piece.clip >= 0 }, { "start", Round(piece.start) }, { "end", Round(piece.end) } });
			for (const AnimMontage::Section& section : montage.sections) sections.push_back({ { "name", section.name }, { "start", Round(section.start) }, { "end", Round(section.end) }, { "next", section.next } });
			for (const AnimMark& mark : montage.marks)
				if (mark.from != montage.name) marks.push_back({ { "name", mark.name }, { "from", mark.from }, { "start", Round(mark.start) }, { "end", Round(mark.end) }, { "lasts", mark.lasts } });
			for (const AnimMontage::Mistake& mistake : montage.mistakes) mistakes.push_back({ { "where", mistake.where }, { "message", mistake.message } });
			return { { "name", montage.name }, { "slot", montage.slot }, { "length", Round(montage.length) }, { "clips", clips }, { "sections", sections }, { "events", marks }, { "mistakes", mistakes } };
		}
	}

	void PreviewGraph::Read(const json& in, json& out)
	{
		std::string folder = in.value("folder", std::string()), name = in.value("name", std::string("graph"));

		json content;
		if (in.contains("content")) content = in.at("content");
		else
		{
			const std::string path = in.at("file").get<std::string>();
			const size_t slash = path.find_last_of('/');
			folder = slash == std::string::npos ? "" : path.substr(0, slash + 1);
			name = path.substr(folder.size());
			content = json::parse(FileSystemEngine::ReadFile(path), nullptr, false);
		}
		if (content.is_object() == false) throw std::runtime_error(name + " is missing or not valid JSON");
		for (const char* key : { "blendSpaces", "montages", "slots" })
			if (in.contains(key)) content[key] = in.at(key);
		std::string problem;
		content = AnimGraphAsset::Whole(content, folder, problem);
		if (problem.empty() == false) throw std::runtime_error(problem);

		const std::shared_ptr<const AnimGraphAsset> next = AnimGraphAsset::Read(content, folder, name, in.value("model", std::string()));
		if (next == nullptr) throw std::runtime_error("the model of the graph is missing: " + content.value("model", std::string()));

		json mistakes = json::array();
		for (const AnimMistake& mistake : next->mistakes)
			mistakes.push_back({ { "node", mistake.node }, { "field", mistake.field }, { "message", mistake.message }, { "where", mistake.where }, { "from", mistake.from }, { "length", mistake.length } });
		out["mistakes"] = mistakes;

		json spaces = json::array();
		for (const auto& space : next->blendSpaces) spaces.push_back(DescribeSpace(*space));
		out["blendSpaces"] = spaces;
		json montages = json::array();
		for (const auto& montage : next->montages) montages.push_back(DescribeMontage(*montage));
		out["montages"] = montages;
		out["notifies"] = next->NotifyNames();
		out["masks"] = next->NamesOf(ValueKind::Mask);
		out["slots"] = next->slots;
		out["bones"] = next->skeleton->names;
		out["parents"] = next->skeleton->parents;
		out["virtualBones"] = json::array();
		for (const VirtualBone& bone : next->skeleton->virtuals) out["virtualBones"].push_back(bone.name);
		out["model"] = next->skeleton->model;
		out["rival"] = RivalOf(*next) != nullptr;

		json clips = json::array();
		for (const AnimClip& clip : next->skeleton->clips) clips.push_back({ { "name", clip.name }, { "length", Round(clip.length) }, { "from", clip.from }, { "additive", clip.kind == PoseKind::Whole ? "" : clip.kind == PoseKind::Mesh ? "Mesh" : "Local" } });
		out["clips"] = clips;

		// The nodes with an additive pose, with its space.
		json additive = json::object();
		const auto space = [](PoseKind kind) { return kind == PoseKind::Mesh ? "Mesh" : "Local"; };
		for (const auto& node : next->nodes) if (node->place.gives != PoseKind::Whole) additive[node->place.id] = space(node->place.gives);
		for (const auto& [id, number] : next->calls) if (number >= 0 && next->nodes[number]->place.gives != PoseKind::Whole) additive[id] = space(next->nodes[number]->place.gives);
		out["additive"] = additive;

		if (anim == nullptr || graph->folder != next->folder || graph->name != next->name)
		{
			rival.reset();
			anim = std::make_unique<AnimInstance>();
			came.clear();
			watched = Watched();
			walked = velocity = glm::vec3(0.0f);
		}
		graph = next;
		anim->Use(graph);
		this->content = content;
		MakeAlone();

		const json ground = content.value("ground", json::object());
		const auto chosen = [&](const char* way)
		{
			const std::string variable = ground.is_object() ? ground.value(way, std::string()) : std::string();
			const int found = graph->variables.Find(variable);
			return found >= 0 && (graph->variables.all[found].type.kind == ValueKind::Float || graph->variables.all[found].type.kind == ValueKind::Int) ? variable : std::string();
		};
		forward = chosen("forward");
		right = chosen("right");
		anim->Update(0.0f);
		if (watched.held && graph->FindMontage(watched.montage) >= 0) Watch({ { "montage", watched.montage }, { "time", watched.time }, { "held", true } });
		else if (alone) alone->Update(0.0f);

		json variables = json::object();
		for (const AnimVariable& variable : graph->variables.all) variables[variable.name] = anim->GetJson(variable.name);
		out["variables"] = variables;
	}

	void PreviewGraph::Drop()
	{
		watched = Watched();
		alone.reset();
		rival.reset();
		anim.reset();
		graph.reset();
	}

	void PreviewGraph::Set(const json& values)
	{
		for (const auto& [name, value] : values.items())
			if (anim->SetJson(name, value) == false)
				throw std::runtime_error(anim->Has(name) ? "\"" + value.dump() + "\" is no value for " + name : "no variable \"" + name + "\"");
	}

	void PreviewGraph::Play(const json& in)
	{
		const std::string montage = in.value("montage", std::string()), clip = in.value("clip", std::string());

		PlaySettings settings;
		settings.slot = in.value("slot", std::string());
		settings.section = in.value("section", std::string());
		settings.start = in.value("start", 0.0f);
		settings.loop = in.value("loop", false);
		settings.hold = in.value("hold", false);
		settings.speed = in.value("speed", 1.0f);
		settings.mirrored = in.value("mirrored", false);
		const MontageHandle played = montage.empty() ? anim->PlayClip(clip, settings) : anim->Play(montage, settings);
		if (!played) throw std::runtime_error("\"" + (montage.empty() ? clip : montage) + "\" cannot be played in the slot \"" + settings.slot + "\"");

		// The old animator knows clips, no montages.
		for (int i = 0; rival && montage.empty() && i < anim->SlotCount(); ++i)
			if (anim->Slot(i).id == played.Id()) rival->Play(graph->slots[i], clip, settings.loop, anim->Slot(i).settings.blendIn, anim->Slot(i).settings.blendOut);
	}

	void PreviewGraph::Stop(const std::string& slot)
	{
		anim->StopSlot(slot);
		if (rival) rival->Stop(slot);
	}

	int PreviewGraph::SlotOf(const AnimMontage& montage) const
	{
		const auto found = std::find(graph->slots.begin(), graph->slots.end(), montage.slot);
		return found != graph->slots.end() ? static_cast<int>(found - graph->slots.begin()) : montage.slot.empty() && graph->slots.empty() == false ? 0 : -1;
	}

	// Another character, with nothing but a slot over the rest pose.
	void PreviewGraph::MakeAlone()
	{
		if (watched.montage.empty() || watched.alone == false) { alone.reset(); return; }

		json own = content;
		for (const char* key : { "variables", "functions", "ground" }) own.erase(key);
		own["blendSpaces"] = json::object();
		own["slots"] = json::array({ "Alone" });
		own["graph"] = json::parse(R"({ "output": "slot", "nodes": [ { "id": "rest", "type": "RestPose" }, { "id": "slot", "type": "Slot", "name": "Alone", "pose": "rest" } ] })");
		const std::shared_ptr<const AnimGraphAsset> next = AnimGraphAsset::Read(own, graph->folder, graph->name, graph->skeleton->model);
		if (alone == nullptr) alone = std::make_unique<AnimInstance>();
		alone->Use(next);
	}

	void PreviewGraph::PlayWatched(float from)
	{
		const int number = graph->FindMontage(watched.montage);
		if (number < 0) return;
		const AnimMontage& montage = *graph->montages[number];
		const int slot = SlotOf(montage);
		if (montage.length <= 0.0f || (slot < 0 && watched.alone == false)) return;       // the app says why

		PlaySettings settings;
		settings.start = from;
		settings.hold = watched.held;
		if (watched.alone)
		{
			settings.slot = "Alone";
			for (const auto& node : graph->nodes)
				if (const auto* own = dynamic_cast<const SlotNode*>(node.get()); own && own->slot == slot && slot >= 0)
				{
					if (montage.blendIn < 0.0f) settings.blendIn = own->blendIn;
					if (montage.blendOut < 0.0f) settings.blendOut = own->blendOut;
				}
		}
		if (watched.held || from > 0.0f) settings.blendIn = 0.0f;      // into the middle of it: at once
		watched.handle = Shown().Play(watched.montage, settings);
		watched.over = 0.0f;
		watched.ended = false;
	}

	void PreviewGraph::Watch(const json& in)
	{
		const std::string montage = in.value("montage", std::string());
		const bool isAlone = in.value("alone", watched.alone), other = montage != watched.montage || isAlone != watched.alone;
		if (other)
		{
			watched.handle.Stop();
			const bool loops = watched.loops;
			watched = Watched();
			watched.loops = loops;
			watched.montage = montage;
			watched.alone = isAlone;
			MakeAlone();
		}
		watched.loops = in.value("loop", watched.loops);
		if (montage.empty()) return;
		if (graph->FindMontage(montage) < 0)
		{
			watched = Watched();
			alone.reset();
			throw std::runtime_error("no montage \"" + montage + "\"");
		}

		const std::string jump = in.value("jump", std::string()), goOn = in.value("goOn", std::string());
		if (goOn.empty() == false) watched.handle.GoOnWith(goOn);
		else if (jump.empty() == false)
		{
			watched.held = false;
			if (watched.handle.JumpTo(jump) == false)
			{
				PlayWatched(0.0f);
				watched.handle.JumpTo(jump);
			}
		}
		else if (in.contains("time") || other)
		{
			const bool wasHeld = watched.held;
			watched.held = in.value("held", false);
			watched.time = in.value("time", 0.0f);
			if (watched.held == false || wasHeld == false || watched.handle.IsPlaying() == false) PlayWatched(watched.time);
			if (watched.held)
			{
				watched.handle.FollowClock(watched.time);
				Shown().Teleported();
			}
			Shown().Update(0.0f);
		}
	}

	bool PreviewGraph::SetRival(bool on, Entity* owner)
	{
		rival.reset();
		if (on == false) return true;

		const MakeRival* make = RivalOf(*graph);
		if (make == nullptr) return false;
		rival = (*make)(owner);
		rivalPose = rival->Update(*anim, 0.0f);
		return true;
	}

	void PreviewGraph::Advance(float deltaTime)
	{
		if (watched.montage.empty() == false && watched.held == false && watched.handle.IsPlaying() == false)
		{
			// A moment without it, so that its end can be seen.
			watched.ended = watched.loops == false;
			if (watched.loops && (watched.over += deltaTime) > 0.6f) PlayWatched(0.0f);
		}

		Shown().Update(deltaTime);
		walked += Shown().PullRootMotion().Position;   // the ground goes by under a montage that moves the character
		for (const AnimNotify& notify : Shown().Came())
		{
			const char* kind = notify.kind == AnimNotify::Kind::Moment ? "moment" : notify.kind == AnimNotify::Kind::Begin ? "begin" : "end";
			came.push_back({ { "number", ++cameCount }, { "name", notify.name }, { "from", notify.from }, { "time", Round(notify.time) }, { "kind", kind } });
			if (came.size() > 40) came.pop_front();
		}
		if (rival) rivalPose = rival->Update(*anim, deltaTime);

		// The ground goes by as fast as two variables say. Which ones is chosen in the editor; the game has no use for it.
		const auto speed = [this](const std::string& variable) { return variable.empty() ? 0.0f : anim->GetJson(variable).get<float>(); };
		velocity = MathHelper::GetForwardVector(glm::vec3(0.0f)) * speed(forward) + MathHelper::GetRightVector(glm::vec3(0.0f)) * speed(right);
		if (alone == nullptr) walked += velocity * deltaTime;
	}

	AnimationPose PreviewGraph::Pose()
	{
		return Shown().GetPose().ToAnimationPose();
	}

	void PreviewGraph::Now(const json& in, json& out) const
	{
		out["ground"] = { Round(glm::dot(velocity, MathHelper::GetRightVector(glm::vec3(0.0f)))), Round(glm::dot(velocity, MathHelper::GetForwardVector(glm::vec3(0.0f)))) };

		json nodes = json::object();
		for (int i = 0; i < anim->NodeCount(); ++i)
		{
			const AnimNode& node = *anim->Node(i);
			json entry = json::object();
			if (anim->WasUpdated(node))
			{
				entry["weight"] = Round(node.place.weight);
				if (node.place.inputs.empty() == false)
				{
					json values = json::object();
					for (const AnimNode::Input& input : node.place.inputs)
						values[input.path] = ValueToJson(graph->expressions.all[input.expression].type, anim->Value(input.expression), graph.get());
					entry["values"] = values;
				}
				json now = json::object();
				node.Describe(now);
				if (now.empty() == false) entry["now"] = now;
			}
			if (const auto* machine = dynamic_cast<const StateMachineNode*>(&node); machine && machine->current >= 0)
			{
				json states = json::object();
				for (int state = 0; state < static_cast<int>(machine->states.size()); ++state)
					if (const float weight = machine->StateWeight(state); weight > 0.0f) states[machine->states[state].name] = Round(weight);
				entry["states"] = states;
				if (machine->LastArrow() >= 0 && machine->Share() < 1.0f) entry["arrow"] = machine->LastArrow();
			}
			if (entry.empty() == false) nodes[node.place.id] = entry;
		}
		for (const auto& [id, number] : graph->calls)
			if (number >= 0 && anim->WasUpdated(*anim->Node(number))) nodes[id] = { { "weight", Round(anim->Node(number)->place.weight) } };
		out["nodes"] = nodes;

		json slots = json::object();
		for (int i = 0; i < anim->SlotCount(); ++i)
		{
			const AnimInstance::SlotPlay& play = anim->Slot(i);
			if (play.over) continue;
			const AnimMontage& montage = *play.montage;
			slots[graph->slots[i]] = { { montage.isClip ? "clip" : "montage", montage.name }, { "time", Round(play.time) }, { "length", Round(montage.length) }, { "section", montage.sections[play.section].name } };
		}
		out["slots"] = slots;
		if (const int number = watched.montage.empty() ? -1 : graph->FindMontage(watched.montage); number >= 0)
		{
			// Whether it can be seen: a slot in a state that is not shown plays as well.
			const int slot = SlotOf(*graph->montages[number]);
			bool seen = alone != nullptr;
			for (int i = 0; i < anim->NodeCount(); ++i)
				if (const auto* node = dynamic_cast<const SlotNode*>(anim->Node(i)); node && node->slot == slot && slot >= 0) seen = seen || (anim->WasUpdated(*node) && node->place.weight > 0.01f);

			const bool playing = watched.handle.IsPlaying();
			out["montage"] = { { "name", watched.montage }, { "time", Round(watched.handle.Time()) }, { "section", watched.handle.Section() }, { "playing", playing }, { "ended", watched.ended }, { "seen", seen } };
		}
		out["came"] = came;            // the last notifies, each with its number: who asks has seen some of them

		// "Why does it not switch?": the parts of one expression with their values.
		const std::string select = in.value("select", std::string()), field = in.value("field", std::string());
		if (select.empty() || field.empty()) return;

		int expression = -1;
		for (int i = 0; i < anim->NodeCount(); ++i)
		{
			const AnimNode& node = *anim->Node(i);
			if (node.place.id != select) continue;

			for (const AnimNode::Input& input : node.place.inputs)
				if (input.path == field) expression = input.expression;

			if (const auto* machine = dynamic_cast<const StateMachineNode*>(&node))
				for (const StateMachineNode::Way& way : machine->Ways())
				{
					// Of an arrow from several states, the rule as the state that shows now asks it.
					const std::string path = "arrows." + std::to_string(way.arrow) + ".";
					if (field == path + "when" && (expression < 0 || way.state == machine->current)) expression = way.when;
					if (field == path + "time" && (expression < 0 || way.state == machine->current)) expression = way.time;
				}
		}
		if (expression < 0) return;

		std::vector<int> parts;
		graph->expressions.PartsOf(expression, parts);
		const auto describe = [this](int number)
		{
			const AnimExpression& e = graph->expressions.all[number];
			return json{ { "text", e.text }, { "type", NameOf(e.type) }, { "value", ValueToJson(e.type, anim->Value(number), graph.get()) } };
		};

		json list = json::array();
		for (int part : parts) list.push_back(describe(part));
		out["parts"] = list;
		out["result"] = describe(expression);
	}
}
