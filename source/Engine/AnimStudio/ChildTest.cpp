#include "GraphTest.h"

#include <map>
#include <random>

#include "../AnimGraph/AnimInstance.h"
#include "../AnimGraph/ChildGraph.h"
#include "../FileSystem/FileSystem.h"
#include "GraphTestTools.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		constexpr float Step = 1.0f / 60.0f;

		class ChildTest
		{
		public:

			ChildTest(const std::string& path, const CheckFunction& to) : check(to)
			{
				const size_t slash = path.find_last_of('/');
				folder = path.substr(0, slash + 1);
				name = path.substr(slash + 1);
				guard = json::parse(FileSystemEngine::ReadFile(path), nullptr, false);
			}

			void Run()
			{
				Same();
				ParentChanges();
				Chain();
				Overrides();
				Inputs();
				ValueInputs();
				CallsParent();
				OtherFolder();
				Lost();
				BackAndForth();
			}

		private:

			const CheckFunction& check;
			std::string folder, name;
			json guard;

			static json* Find(json& list, const char* key, const std::string& value)
			{
				for (json& each : list) if (each.value(key, std::string()) == value) return &each;
				return nullptr;
			}

			json Child() const
			{
				return { { "parent", name }, { "variables", { { "weapon", "Held" }, { "speed", 1.4 } } },
					{ "nodes", { { "n_gaze", { { "yawLimit", 20 } } }, { "n_move", { { "arrows.Stand+Scared>Crouch.time", 0.9 }, { "states.Crouch.onEnter", "ducks" } } } } },
					{ "functions", { { "Arms", { { "n_hold", { { "clip", "pistol_idle" } } }, { "n_turn", { { "bones.spine_02.share", 0.5 } } }, { "n_pick", { { "entries.Aimed.time", 0.05 } } } } } } } };
			}

			// The same by hand in a copy of the parent.
			json ByHand() const
			{
				json graph = guard;
				(*Find(graph["variables"], "name", "weapon"))["default"] = "Held";
				(*Find(graph["variables"], "name", "speed"))["default"] = 1.4;
				(*Find(graph["graph"]["nodes"], "id", "n_gaze"))["yawLimit"] = 20;
				json& move = *Find(graph["graph"]["nodes"], "id", "n_move");
				for (json& arrow : move["arrows"]) if (arrow["from"].size() == 2 && arrow["to"] == "Crouch") arrow["time"] = 0.9;
				(*Find(move["states"], "name", "Crouch"))["onEnter"] = "ducks";
				json& arms = graph["functions"]["Arms"]["nodes"];
				(*Find(arms, "id", "n_hold"))["clip"] = "pistol_idle";
				(*Find((*Find(arms, "id", "n_turn"))["bones"], "bone", "spine_02"))["share"] = 0.5;
				(*Find((*Find(arms, "id", "n_pick"))["entries"], "value", "Aimed"))["time"] = 0.05;
				return graph;
			}

			// How far apart two graphs are while they do the same things, and what they tell.
			Difference Apart(const json& a, const json& b, std::string& wrong, bool sets = true) const
			{
				Difference most;
				AnimInstance one, two;
				const auto first = AnimGraphAsset::Read(a, folder, "a"), second = AnimGraphAsset::Read(b, folder, "b");
				if (first == nullptr || second == nullptr) { wrong += "; it does not load"; return most; }
				for (const auto& graph : { first, second }) for (const AnimMistake& mistake : graph->mistakes) wrong += "; " + mistake.where + ": " + mistake.message;
				one.Use(first);
				two.Use(second);
				size_t ducks = 0;
				for (int i = 0; i < 300; ++i)
				{
					for (AnimInstance* each : { &one, &two })
					{
						if (sets && i == 60) each->Set("weapon", "Aimed"), each->Set("aimYaw", 25.0f);
						if (sets && i == 120) each->Set("crouched", true);
						if (sets && i == 200) each->Set("crouched", false), each->Set("gazeYaw", 60.0f);
						each->Update(Step);
						for (const AnimNotify& notify : each->Came()) ducks += notify.name == "ducks";
					}
					const Difference now = Compare(ModelBones(one.GetPose()), ModelBones(two.GetPose()));
					if (now.degrees > most.degrees) most.degrees = now.degrees;
					if (now.metres > most.metres) most.metres = now.metres;
				}
				told = ducks;
				return most;
			}
			mutable size_t told = 0;

			void Same()
			{
				std::string wrong;
				const Difference same = Apart(Child(), ByHand(), wrong);
				const size_t ducks = told / 2;
				const Difference other = Apart(Child(), guard, wrong), empty = Apart({ { "parent", name } }, guard, wrong);
				check(wrong.empty() && same.degrees < 0.1f && same.metres < 1e-5f && ducks == 1 && other.degrees > 5.0f && empty.metres < 1e-5f, "child_same",
					Text("like the same changes by hand in a copy: %.2f degrees and %.6f m apart; from its parent %.1f degrees; without any change %.2f degrees, %d notifies%s", same.degrees, same.metres, other.degrees, empty.degrees, static_cast<int>(ducks), wrong.c_str()));
			}

			// Nodes, arrows and entries are put in front of those that the child changes, and one of its values changes as well.
			void ParentChanges()
			{
				json parent = guard;
				json& move = *Find(parent["graph"]["nodes"], "id", "n_move");
				move["arrows"].insert(move["arrows"].begin(), json{ { "from", json::array({ "Crouch" }) }, { "to", "Scared" }, { "when", "false" }, { "time", 0.7 } });
				move["states"].insert(move["states"].begin(), json{ { "name", "New" }, { "pose", { { "nodes", json::array() }, { "output", "" } } } });
				json& entries = (*Find(parent["functions"]["Arms"]["nodes"], "id", "n_pick"))["entries"];
				entries.insert(entries.begin(), json{ { "value", "Holstered" }, { "time", 0.6 } });
				(*Find(parent["graph"]["nodes"], "id", "n_gaze"))["pitchLimit"] = 11;

				const ChildGraph::Whole whole = ChildGraph::Load(Child(), folder, [&](const std::string&) { return parent; });
				json graph = whole.graph;
				json& now = *Find(graph["graph"]["nodes"], "id", "n_move");
				const json& picks = (*Find(graph["functions"]["Arms"]["nodes"], "id", "n_pick"))["entries"];
				const json& gaze = *Find(graph["graph"]["nodes"], "id", "n_gaze");
				bool arrows = now["arrows"][0]["time"] == 0.7;
				for (const json& arrow : now["arrows"]) if (arrow["from"].size() == 2) arrows = arrows && arrow["time"] == 0.9;
				check(whole.problem.empty() && whole.lost.empty() && arrows && now["states"][0].contains("onEnter") == false && (*Find(now["states"], "name", "Crouch"))["onEnter"] == "ducks" &&
					picks[0]["time"] == 0.6 && picks[3]["time"] == 0.05 && gaze["pitchLimit"] == 11 && gaze["yawLimit"] == 20, "child_parent_changes",
					"what is new in the parent is there, and what the child changes still sits on the same arrow, state and entry");
			}

			void Chain()
			{
				const std::map<std::string, json> files = {
					{ folder + "a.animgraph.json", guard },
					{ "GameData/other/b.animgraph.json", { { "parent", folder + "a.animgraph.json" }, { "model", "GameData/b.glb" }, { "nodes", { { "n_gaze", { { "yawLimit", 1 }, { "pitchLimit", 2 } } } } } } },
					{ "GameData/other/circle.animgraph.json", { { "parent", "circle.animgraph.json" } } } };
				const auto read = [&files](const std::string& path) { const auto found = files.find(path); return found != files.end() ? found->second : json(); };
				const auto load = [&](const std::string& parent) { return ChildGraph::Load({ { "parent", parent }, { "nodes", { { "n_gaze", { { "yawLimit", 3 }, { "yaw", nullptr } } } } } }, "GameData/other/", read); };

				ChildGraph::Whole whole = load("b.animgraph.json");
				const json gaze = whole.problem.empty() ? *Find(whole.graph["graph"]["nodes"], "id", "n_gaze") : json::object();
				const std::string circle = load("circle.animgraph.json").problem, missing = load("nobody.animgraph.json").problem;
				check(gaze.value("yawLimit", 0) == 3 && gaze.value("pitchLimit", 0) == 2 && gaze.contains("yaw") == false && whole.files.size() == 2 && whole.folders == std::vector<std::string>{ folder } &&
					whole.models.size() == 2 && whole.models[0] == "GameData/b.glb" && circle.find("circle") != std::string::npos && missing.find("nobody") != std::string::npos,
					"child_of_child", "the nearest one counts; \"" + circle + "\"; \"" + missing + "\"");
			}

			// A function of its own instead of the parent's: with other nodes, wires and all.
			void Overrides()
			{
				const json arms = { { "output", "n_low" }, { "nodes", json::array({ { { "id", "n_low" }, { "type", "BlendByBool" }, { "value", "speed > 1" }, { "whenTrue", "n_a" }, { "whenFalse", "n_b" } },
					{ { "id", "n_a" }, { "type", "PlayClip" }, { "clip", "pistol_hold" } }, { { "id", "n_b" }, { "type", "PlayClip" }, { "clip", "sword_idle" } } }) } };
				const json child = { { "parent", name }, { "variables", { { "weapon", "Held" } } }, { "functions", { { "Arms", arms } } } };
				json hand = guard;
				(*Find(hand["variables"], "name", "weapon"))["default"] = "Held";
				hand["functions"]["Arms"] = arms;
				std::string wrong;
				const Difference same = Apart(child, hand, wrong), other = Apart(child, { { "parent", name }, { "variables", { { "weapon", "Held" } } } }, wrong);

				// What changes in the parent stays out of it and reaches the rest. A child of the child has it, and can change values in it.
				json parent = guard;
				(*Find(parent["functions"]["Arms"]["nodes"], "id", "n_hold"))["clip"] = "idle";
				(*Find(parent["graph"]["nodes"], "id", "n_gaze"))["yawLimit"] = 33;
				const auto read = [&](const std::string& path) { return path == folder + "child" ? child : parent; };
				const json grand = { { "parent", "child" }, { "functions", { { "Arms", { { "n_a", { { "clip", "pistol_aim" } } }, { "n_hold", { { "clip", "idle" } } } } } } } };
				const ChildGraph::Whole one = ChildGraph::Load(child, folder, read), two = ChildGraph::Load(grand, folder, read);
				json changed = arms;
				changed["nodes"][1]["clip"] = "pistol_aim";
				const auto nodesOf = [](const json& graph) { return graph["functions"]["Arms"]["nodes"]; };
				const bool apart = nodesOf(one.graph) == arms["nodes"] && (*Find(json(one.graph)["graph"]["nodes"], "id", "n_gaze"))["yawLimit"] == 33;
				const bool below = nodesOf(two.graph) == changed["nodes"] && two.lost.size() == 1 && two.lost[0].node == "n_hold";

				// It starts with a call to the parent's, and what is written of it has nothing of the parent in it.
				json now = guard;
				ChildGraph::Override(now, "Arms", guard["functions"]["Arms"]);
				const json said = ChildGraph::Changes(guard, now), &written = said.at("functions").at("Arms");
				json again = guard;
				const bool kept = said.size() == 1 && written.size() == 3 && written["nodes"].size() == 1 && written["nodes"][0]["type"] == "Parent" && written["outputAt"] == guard["functions"]["Arms"]["outputAt"] &&
					ChildGraph::Apply(again, said).empty() && again == now && ChildGraph::IsOverride(again, "Arms");

				// The parent has no such function any more: it is told and stays in the file.
				json none = guard, file = json::object();
				none["functions"].erase("Arms");
				const std::vector<ChildGraph::Lost> lost = ChildGraph::Apply(none, child);
				for (const ChildGraph::Lost& each : lost) ChildGraph::Put(file, each);
				const bool stays = lost.size() == 1 && file == json({ { "functions", { { "Arms", arms } } } });

				check(wrong.empty() && same.degrees < 0.1f && same.metres < 1e-5f && other.degrees > 5.0f && apart && below && kept && stays, "child_override",
					Text("like the same function in a copy: %.2f degrees apart, from its parent's %.1f; apart from the parent %d, a child of it %d, kept %d, told %d%s", same.degrees, other.degrees, apart, below, kept, stays, wrong.c_str()));
			}

			// guard with its Gaze in a function: the pose goes in and comes out turned.
			json WithGaze() const
			{
				json graph = guard;
				json& gaze = *Find(graph["graph"]["nodes"], "id", "n_gaze");
				json inside = gaze;
				inside["pose"] = "n_in";
				graph["functions"]["Gaze"] = { { "nodes", json::array({ { { "id", "n_in" }, { "type", "Input" }, { "name", "Pose" } }, inside }) }, { "output", "n_gaze" }, { "outputAt", { 300, 40 } } };
				gaze = { { "id", "n_gaze" }, { "type", "Function" }, { "function", "Gaze" }, { "inputs", { { "Pose", "n_action" } } } };
				return graph;
			}

			std::vector<std::string> MistakesOf(const json& graph) const
			{
				std::vector<std::string> all;
				const auto read = AnimGraphAsset::Read(graph, folder, "wrong");
				for (const AnimMistake& mistake : read ? read->mistakes : std::vector<AnimMistake>()) all.push_back(mistake.node + ", " + mistake.field + ": " + mistake.message);
				return all;
			}

			// A pose that goes into a function is the same as wires in its place: once, twice in a row, and from inside of a state.
			void Inputs()
			{
				std::string wrong;
				const json once = WithGaze();
				const Difference same = Apart(once, guard, wrong);

				json twice = once, hand = guard, state = once;
				twice["graph"]["nodes"].insert(twice["graph"]["nodes"].begin(), json{ { "id", "n_a" }, { "type", "Function" }, { "function", "Gaze" }, { "inputs", { { "Pose", "n_gaze" } } } });
				twice["graph"]["output"] = "n_a";
				json more = *Find(guard["graph"]["nodes"], "id", "n_gaze");
				more["id"] = "n_a", more["pose"] = "n_gaze";
				hand["graph"]["nodes"].push_back(more);
				hand["graph"]["output"] = "n_a";
				const Difference both = Apart(twice, hand, wrong), other = Apart(twice, guard, wrong);

				json& gaze = state["functions"]["Gaze"];
				const json turned = gaze["nodes"][1];
				gaze["nodes"][1] = { { "id", "n_gaze" }, { "type", "StateMachine" }, { "start", "On" }, { "arrows", json::array() }, { "states", json::array({ { { "name", "On" },
					{ "pose", { { "nodes", json::array({ { { "id", "n_in" }, { "type", "Input" }, { "name", "Pose" } }, turned }) }, { "output", "n_gaze" } } } } }) } };
				const Difference within = Apart(state, guard, wrong);

				json bad = once;
				json& nodes = bad["graph"]["nodes"];
				(*Find(nodes, "id", "n_gaze"))["inputs"] = { { "Pose", "n_gaze" }, { "Pos", "n_task" }, { "Rest", "n_nobody" } };
				nodes.push_back({ { "id", "n_x" }, { "type", "Input" }, { "name", "Pose" } });
				nodes.push_back({ { "id", "n_y" }, { "type", "Parent" } });
				bad["functions"]["Gaze"]["nodes"].push_back({ { "id", "n_z" }, { "type", "Parent" } });
				const std::vector<std::string> told = MistakesOf(bad);
				int found = 0;
				for (const char* part : { "n_gaze, inputs.Pose: the wire goes in a circle", "\"Gaze\" has no input \"Pos\". Did you mean \"Pose\"", "no node \"n_nobody\"", "n_x, : an input belongs into a function", "n_y, : there is nothing of a parent", "n_gaze/n_z, : there is nothing of a parent" })
					found += std::any_of(told.begin(), told.end(), [part](const std::string& each) { return each.find(part) != std::string::npos; });
				std::string all;
				if (found != 6) for (const std::string& each : told) all += "; " + each;
				check(wrong.empty() && same.degrees < 0.1f && same.metres < 1e-5f && both.degrees < 0.1f && both.metres < 1e-5f && other.degrees > 5.0f && within.degrees < 0.1f && within.metres < 1e-5f && found == 6, "function_inputs",
					Text("like wires in its place: %.2f degrees apart, twice in a row %.2f (one more turns it by %.1f), in a state %.2f; %d of 6 mistakes told%s%s", same.degrees, both.degrees, other.degrees, within.degrees, found, wrong.c_str(), all.c_str()));
			}

			// Gaze with values that go in, by wire and by name: twice as far as `look`, only where `held` is Aimed.
			json WithLook() const
			{
				json graph = WithGaze();
				json turned = graph["functions"]["Gaze"]["nodes"][1];
				turned["yaw"] = { { "node", "n_twice" } };
				turned["weight"] = "on";
				const auto input = [](const char* id, const char* name, const char* type) { return json{ { "id", id }, { "type", "Input" }, { "name", name }, { "valueType", type } }; };
				json on = input("n_on", "on", "bool"), held = input("n_held", "held", "enum");
				on["default"] = true;
				held["enum"] = "weapon";
				graph["functions"]["Gaze"] = { { "output", "n_pick" }, { "outputAt", { 300, 40 } }, { "nodes", json::array({ { { "id", "n_in" }, { "type", "Input" }, { "name", "Pose" } }, input("n_look", "look", "float"), on, held, turned,
					{ { "id", "n_twice" }, { "type", "Multiply" }, { "a", { { "node", "n_look" } } }, { "b", 2 } },
					{ { "id", "n_pick" }, { "type", "BlendByBool" }, { "value", "held == Aimed" }, { "whenTrue", "n_gaze" }, { "whenFalse", "n_in" } } }) } };
				json& nodes = graph["graph"]["nodes"];
				nodes.push_back({ { "id", "n_plus" }, { "type", "Add" }, { "a", "gazeYaw" }, { "b", 1 } });
				(*Find(nodes, "id", "n_gaze"))["inputs"] = { { "Pose", "n_action" }, { "look", { { "node", "n_plus" } } }, { "on", "not Playing(\"Action\")" }, { "held", "weapon" } };
				return graph;
			}

			// The same without a function.
			json LookByHand(const char* yaw) const
			{
				json hand = guard;
				json& nodes = hand["graph"]["nodes"];
				(*Find(nodes, "id", "n_gaze"))["yaw"] = yaw;
				nodes.push_back({ { "id", "n_pick" }, { "type", "BlendByBool" }, { "value", "weapon == Aimed" }, { "whenTrue", "n_gaze" }, { "whenFalse", "n_action" } });
				hand["graph"]["output"] = "n_pick";
				return hand;
			}

			void ValueInputs()
			{
				std::string wrong;
				const json parent = WithLook(), hand = LookByHand("(gazeYaw + 1) * 2");
				const Difference same = Apart(parent, hand, wrong), other = Apart(parent, LookByHand("gazeYaw + 1"), wrong);

				// A function that hands its own value on to another one, with the same name for it.
				json nested = parent;
				json call = *Find(nested["graph"]["nodes"], "id", "n_gaze");
				call["inputs"]["Pose"] = "n_in";
				call["inputs"]["look"] = "look + 1";
				nested["functions"]["Around"] = { { "output", "n_gaze" }, { "nodes", json::array({ { { "id", "n_in" }, { "type", "Input" }, { "name", "Pose" } }, { { "id", "n_look" }, { "type", "Input" }, { "name", "look" }, { "valueType", "float" } }, call }) } };
				*Find(nested["graph"]["nodes"], "id", "n_gaze") = { { "id", "n_gaze" }, { "type", "Function" }, { "function", "Around" }, { "inputs", { { "Pose", "n_action" }, { "look", "gazeYaw" } } } };
				const Difference through = Apart(nested, hand, wrong);

				// In the rule of an arrow and in a state, with a clip that is handed over and one that is the default.
				const auto machine = [](const char* when, const char* first, const char* second) { return json{ { "id", "n_two" }, { "type", "StateMachine" }, { "start", "A" },
					{ "arrows", json::array({ { { "from", json::array({ "A" }) }, { "to", "B" }, { "when", when }, { "time", 0.3 } } }) },
					{ "states", json::array({ { { "name", "A" }, { "pose", { { "nodes", json::array({ { { "id", "n_a" }, { "type", "PlayClip" }, { "clip", first } } }) }, { "output", "n_a" } } } },
						{ { "name", "B" }, { "pose", { { "nodes", json::array({ { { "id", "n_b" }, { "type", "PlayClip" }, { "clip", second } } }) }, { "output", "n_b" } } } } }) } }; };
				json rules = guard, plain = guard;
				rules["functions"]["Two"] = { { "output", "n_two" }, { "nodes", json::array({ { { "id", "n_1" }, { "type", "Input" }, { "name", "look" }, { "valueType", "float" } }, { { "id", "n_2" }, { "type", "Input" }, { "name", "shown" }, { "valueType", "clip" } },
					{ { "id", "n_3" }, { "type", "Input" }, { "name", "first" }, { "valueType", "clip" }, { "default", "walk" } }, machine("look > 30", "first", "shown") }) } };
				rules["graph"]["nodes"].push_back({ { "id", "n_call" }, { "type", "Function" }, { "function", "Two" }, { "inputs", { { "look", "gazeYaw" }, { "shown", "sword_idle" } } } });
				rules["graph"]["output"] = "n_call";
				plain["graph"]["nodes"].push_back(machine("gazeYaw > 30", "walk", "sword_idle"));
				plain["graph"]["output"] = "n_two";
				const Difference inRules = Apart(rules, plain, wrong);

				// An override has them and hands them on; what is changed on the way counts.
				json start = parent;
				ChildGraph::Override(start, "Gaze", parent["functions"]["Gaze"]);
				const json fresh = ChildGraph::Changes(parent, start)["functions"]["Gaze"];
				json more = fresh;
				(*Find(more["nodes"], "id", "n_parent"))["inputs"]["look"] = "look + 10";
				json grown = parent;
				(*Find(grown["functions"]["Gaze"]["nodes"], "id", "n_on"))["default"] = false;
				const auto below = [&](const json& from, const json& gaze) { return ChildGraph::Load({ { "parent", "parent" }, { "functions", { { "Gaze", gaze } } } }, folder, [&from](const std::string&) { return from; }).graph; };
				const Difference asBefore = Apart(below(parent, fresh), hand, wrong), farther = Apart(below(parent, more), LookByHand("(gazeYaw + 11) * 2"), wrong);

				// Without an override a child can give other values to a call, but no other pose.
				const json giving = { { "parent", "parent" }, { "nodes", { { "n_gaze", { { "inputs.look", "gazeYaw + 11" }, { "inputs.Pose", "n_nothing" }, { "inputs.lok", 3 } } } } } };
				const ChildGraph::Whole given = ChildGraph::Load(giving, folder, [&parent](const std::string&) { return parent; });
				const Difference own = Apart(given.graph, LookByHand("(gazeYaw + 11) * 2"), wrong);
				const json written = ChildGraph::Changes(parent, given.graph), asked = { { "n_gaze", { { "inputs.look", "gazeYaw + 11" } } } };
				const bool says = given.lost.size() == 2 && written.value("nodes", json()) == asked;
				json late = below(grown, fresh);
				bool follows = false;
				for (const json& node : late["functions"]["Gaze"]["nodes"]) follows = follows || (node.value("name", std::string()) == "on" && node["default"] == false);

				json bad = parent;
				(*Find(bad["graph"]["nodes"], "id", "n_gaze"))["inputs"] = { { "Pose", "n_action" }, { "look", "gazeYaw + weapon" }, { "on", { { "node", "n_nobody" } } } };
				json& inside = bad["functions"]["Gaze"]["nodes"];
				(*Find(inside, "id", "n_pick"))["value"] = "lok > 1";
				inside.push_back({ { "id", "n_x" }, { "type", "Input" }, { "name", "my look" }, { "valueType", "float" } });
				inside.push_back({ { "id", "n_y" }, { "type", "Input" }, { "name", "which" }, { "valueType", "enum" }, { "enum", "wepon" } });
				const std::vector<std::string> told = MistakesOf(bad);
				int found = 0;
				for (const char* part : { "n_gaze, inputs.look: ", "n_gaze, inputs.on: the wire leads nowhere", "n_gaze/n_pick, value: no \"lok\". Did you mean \"look\"", "n_gaze/n_x, name: a value is called", "n_gaze/n_y, enum: no enum variable \"wepon\". Did you mean \"weapon\"" })
					found += std::any_of(told.begin(), told.end(), [part](const std::string& each) { return each.find(part) != std::string::npos; });
				std::string all;
				if (found != 5) for (const std::string& each : told) all += "; " + each;

				bool alike = true;
				for (const Difference& each : { same, through, inRules, asBefore, farther, own }) alike = alike && each.degrees < 0.1f && each.metres < 1e-5f;
				check(wrong.empty() && alike && other.degrees > 5.0f && follows && says && found == 5, "function_values",
					Text("like the values in its place: %.2f degrees apart (%.1f when it is another one), through two functions %.2f, in rules and states %.2f, an override %.2f and with more added %.2f; a new default reaches it %d; a child gives another one %.2f and says so %d; %d of 5 mistakes told%s%s",
						same.degrees, other.degrees, through.degrees, inRules.degrees, asBefore.degrees, farther.degrees, follows, own.degrees, says, found, wrong.c_str(), all.c_str()));
			}

			// An override calls the function that it takes the place of; so does one of a child below it.
			void CallsParent()
			{
				const json parent = WithGaze(), turned = parent["functions"]["Gaze"]["nodes"][1];
				const auto below = [](const std::string& file, const json& functions) { return json{ { "parent", file }, { "functions", functions } }; };
				const auto twist = [&turned](const char* bone, const char* from) { json node = turned; node["id"] = "n_more"; node["pose"] = from; node["bones"] = json::array({ { { "bone", bone } } }); return node; };

				// As it starts nothing is other than before. Then something is put behind the call, and in front of it.
				json start = parent;
				ChildGraph::Override(start, "Gaze", parent["functions"]["Gaze"]);
				const json fresh = ChildGraph::Changes(parent, start)["functions"]["Gaze"];
				json behind = fresh, front = fresh;
				behind["nodes"].push_back(twist("spine_01", "n_parent"));
				behind["output"] = "n_more";
				front["nodes"].push_back(twist("spine_02", "n_input"));
				(*Find(front["nodes"], "id", "n_parent"))["inputs"]["Pose"] = "n_more";

				const std::map<std::string, json> files = { { folder + "parent", parent }, { folder + "one", below("parent", { { "Gaze", behind } }) }, { folder + "two", below("one", { { "Gaze", front } }) } };
				const auto load = [&](const json& file) { return ChildGraph::Load(file, folder, [&files](const std::string& path) { const auto found = files.find(path); return found != files.end() ? found->second : json(); }); };
				const ChildGraph::Whole same = load(below("parent", { { "Gaze", fresh } })), one = load(files.at(folder + "one")), two = load(files.at(folder + "two"));

				json handOne = guard, handTwo = guard;
				const auto put = [&](json& graph, json node, const char* id, const char* from) { node["id"] = id; node["pose"] = from; graph["graph"]["nodes"].push_back(node); return id; };
				handOne["graph"]["output"] = put(handOne, twist("spine_01", ""), "n_behind", "n_gaze");
				handTwo["graph"]["output"] = put(handTwo, twist("spine_01", ""), "n_behind", "n_gaze");
				(*Find(handTwo["graph"]["nodes"], "id", "n_gaze"))["pose"] = put(handTwo, twist("spine_02", ""), "n_front", "n_action");

				std::string wrong;
				const Difference asBefore = Apart(same.graph, guard, wrong), first = Apart(one.graph, handOne, wrong), second = Apart(two.graph, handTwo, wrong), other = Apart(two.graph, guard, wrong);

				// A graph of its own moves the same, with nothing left of a parent in it.
				json alone = two.graph;
				ChildGraph::Detach(alone);
				const Difference apart = Apart(alone, handTwo, wrong);
				const bool clean = alone.dump().find("\"Parent\"") == std::string::npos && alone.dump().find("\"parent\"") == std::string::npos && alone["functions"].size() == parent["functions"].size() + 2;

				// The parent gets one more input: the override has it as well, and the call in the graph can give it something.
				json grown = parent;
				grown["functions"]["Gaze"]["nodes"].push_back({ { "id", "n_input" }, { "type", "Input" }, { "name", "Other" } });
				(*Find(grown["graph"]["nodes"], "id", "n_gaze"))["inputs"]["Other"] = "n_task";
				const json joined = ChildGraph::Load(files.at(folder + "one"), folder, [&grown](const std::string&) { return grown; }).graph;
				int inputs = 0;
				for (const json& node : joined["functions"]["Gaze"]["nodes"]) inputs += node["type"] == "Input";
				const bool more = inputs == 2 && ChildGraph::InputsOf(joined["functions"]["Gaze"]) == std::vector<std::string>{ "Pose", "Other" } && MistakesOf(joined).empty();

				const bool alike = asBefore.degrees < 0.1f && asBefore.metres < 1e-5f && first.degrees < 0.1f && first.metres < 1e-5f && second.degrees < 0.1f && second.metres < 1e-5f && apart.degrees < 0.1f && apart.metres < 1e-5f;
				check(wrong.empty() && alike && other.degrees > 5.0f && clean && more, "child_calls_parent",
					Text("a new override moves like its parent: %.2f degrees apart; more behind the call %.2f, a child of it with more in front %.2f, as a graph of its own %.2f (clean %d); an input that the parent got is there %d%s", asBefore.degrees, first.degrees, second.degrees, apart.degrees, clean, more, wrong.c_str()));
			}

			// Blend spaces and masks come from the folder of the parent, slots and montages with its model. What the editor
			// hands over counts instead.
			void OtherFolder()
			{
				const json child = { { "parent", folder + name } };
				const auto graph = AnimGraphAsset::Read(child, "GameData/animations/", "far");
				json own = child;
				own["montages"] = { { "sword_combo", { { "clips", json::array({ { { "clip", "walk" } } }) } } } };
				const auto other = AnimGraphAsset::Read(own, "GameData/animations/", "far");
				const bool loads = graph && other && graph->mistakes.empty();
				const float length = loads ? graph->montages[graph->FindMontage("sword_combo")]->length : 0.0f, shorter = loads ? other->montages[other->FindMontage("sword_combo")]->length : 0.0f;
				check(loads && graph->FindMask("upper") >= 0 && graph->FindBlendSpace("walk_run") >= 0 && graph->definedSlots.size() == 3 && length > 1.0f && shorter > 0.0f && std::abs(shorter - length) > 0.1f, "child_folder",
					Text("from another folder it finds the masks and blend spaces of its parent, and the slots and montages of the model; sword_combo %.2f s, handed over %.2f s", length, shorter));
			}

			void Lost()
			{
				json child = Child();
				child["nodes"]["n_gone"] = { { "clip", "walk" } };
				child["nodes"]["n_move"]["arrows.Stand>Nowhere.time"] = 1;
				child["nodes"]["n_gaze"]["id"] = "n_new";
				child["functions"]["Arms"]["n_sword"]["whenTrue"] = "n_aim";
				child["variables"]["mood"] = 1;
				child["functions"]["Legs"] = { { "n_a", { { "rate", 2 } } } };
				child["functions"]["Wings"] = { { "nodes", json::array() } };
				child["functions"]["Arms"]["n_hold"]["clip"] = "pistol_idel";
				const auto graph = AnimGraphAsset::Read(child, folder, "lost");
				std::string all;
				int lost = 0;
				bool clip = false;
				for (const AnimMistake& mistake : graph ? graph->mistakes : std::vector<AnimMistake>())
				{
					all += mistake.message + "; ";
					lost += mistake.field == "changes";
					clip = clip || (mistake.node == "n_arms/n_hold" && mistake.message.find("Did you mean \"pistol_idle\"") != std::string::npos);
				}
				bool named = true;
				for (const char* part : { "\"n_gone\", clip", "Stand>Nowhere", "\"n_gaze\", id", "mood", "\"Legs, n_a\"", "\"Wings\": the parent has no such function" }) named = named && all.find(part) != std::string::npos;
				AnimInstance anim;
				if (graph) anim.Use(graph), anim.Update(Step);
				check(graph && lost == 7 && clip && named && graph->mistakes.size() == 8, "child_lost", Text("%d changes that fit nothing are told, a wrong clip at its node, and it still runs", lost));
			}

			// What the app does all the time: any values changed, then only the differences written.
			void BackAndForth()
			{
				std::mt19937 random(5);
				int runs = 0, changed = 0;
				std::string wrong;
				const auto wire = [](const json& value) { return value.is_string() && value.get<std::string>().compare(0, 2, "n_") == 0; };
				const std::function<void(json&)> touch = [&](json& graph)
				{
					for (json& node : graph["nodes"])
					{
						for (json& state : node.contains("states") ? node["states"] : node["nothing"]) if (state.contains("pose")) touch(state["pose"]);
						node.erase("nothing");
						std::vector<std::string> keys;
						for (const auto& [key, value] : node.items()) if (value.is_number() || (value.is_string() && wire(value) == false && key != "id" && key != "type" && key != "title" && key != "function")) keys.push_back(key);
						if (keys.empty() == false && random() % 2) { ++changed; json& value = node[keys[random() % keys.size()]]; if (random() % 3) value = static_cast<int>(random() % 100); else value = "speed + 1"; }
						if (keys.empty() == false && random() % 4 == 0) { ++changed; node.erase(keys[random() % keys.size()]); }
						for (const char* list : { "arrows", "entries", "bones", "layers" })
							if (node.contains(list)) for (json& each : node[list]) if (random() % 2) each["time"] = random() % 9, ++changed;
						if (node.contains("bones") && random() % 2) node["bones"].push_back({ { "bone", "head" } }), ++changed;
					}
				};
				for (; runs < 200; ++runs)
				{
					json now = guard;
					touch(now["graph"]);
					for (auto& [each, graph] : now["functions"].items()) touch(graph);
					if (random() % 2) now["variables"][0]["default"] = 7;
					if (random() % 2) now["clipsFrom"] = json::array({ "x.glb" });
					if (random() % 4 == 0) now.erase("skeleton");
					json again = guard;
					const json child = ChildGraph::Changes(guard, now);
					if (ChildGraph::Apply(again, json::parse(child.dump())).empty() == false || again != now) { wrong = "; not the same: " + json::diff(again, now).dump().substr(0, 300); break; }
				}

				// The nodes themselves are the parent's: those changes do not come through, and the app does not let them happen.
				json moved = guard, fewer = guard, state = guard, wired = guard, back;
				(*Find(wired["graph"]["nodes"], "id", "n_gaze"))["pose"] = "n_task";
				(*Find(wired["functions"]["Arms"]["nodes"], "id", "n_sword"))["whenTrue"] = "n_aim";
				moved["graph"]["nodes"][0]["at"] = { 1, 2 };
				fewer["graph"]["nodes"].erase(0);
				(*Find(state["graph"]["nodes"], "id", "n_move"))["states"][0]["name"] = "Other";
				for (const json& each : { moved, fewer, state, wired })
				{
					back = guard;
					ChildGraph::Apply(back, ChildGraph::Changes(guard, each));
					if (back != guard) wrong += "; the wires of the parent changed";
				}
				check(wrong.empty() && changed > 1000, "child_changes", Text("%d graphs with %d changed values come back from their differences%s", runs, changed, wrong.c_str()));
			}
		};
	}

	void RunChildTest(const std::string& graphPath, const CheckFunction& check)
	{
		ChildTest(graphPath, check).Run();
	}
}
