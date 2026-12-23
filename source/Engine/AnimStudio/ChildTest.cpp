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
				const bool apart = one.graph["functions"]["Arms"] == arms && (*Find(json(one.graph)["graph"]["nodes"], "id", "n_gaze"))["yawLimit"] == 33;
				const bool below = two.graph["functions"]["Arms"] == changed && two.lost.size() == 1 && two.lost[0].node == "n_hold";

				// It says so also where it is still as the parent has it, and is the parent's again without it.
				json now = guard;
				ChildGraph::Override(now, "Arms");
				const json said = ChildGraph::Changes(guard, now);
				json again = guard;
				const bool kept = said == json({ { "functions", { { "Arms", guard["functions"]["Arms"] } } } }) && ChildGraph::Apply(again, said).empty() && again == now && ChildGraph::IsOverride(again, "Arms");
				ChildGraph::Override(now, "Arms", false);
				const bool back = now == guard && ChildGraph::Changes(guard, now).empty();

				// The parent has no such function any more: it is told and stays in the file.
				json none = guard, file = json::object();
				none["functions"].erase("Arms");
				const std::vector<ChildGraph::Lost> lost = ChildGraph::Apply(none, child);
				for (const ChildGraph::Lost& each : lost) ChildGraph::Put(file, each);
				const bool stays = lost.size() == 1 && file == json({ { "functions", { { "Arms", arms } } } });

				check(wrong.empty() && same.degrees < 0.1f && same.metres < 1e-5f && other.degrees > 5.0f && apart && below && kept && back && stays, "child_override",
					Text("like the same function in a copy: %.2f degrees apart, from its parent's %.1f; apart from the parent %d, a child of it %d, kept %d, taken back %d, told %d%s", same.degrees, other.degrees, apart, below, kept, back, stays, wrong.c_str()));
			}

			// Blend spaces, montages and masks come from the folder of the parent. Its own ones count instead.
			void OtherFolder()
			{
				const json child = { { "parent", folder + name } };
				const auto graph = AnimGraphAsset::Read(child, "GameData/animations/", "far");
				json own = child;
				own["montages"] = { { "sword_combo", { { "clips", json::array({ { { "clip", "walk" } } }) } } } };
				const auto other = AnimGraphAsset::Read(own, "GameData/animations/", "far");
				const bool loads = graph && other && graph->mistakes.empty();
				const float length = loads ? graph->montages[graph->FindMontage("sword_combo")]->length : 0.0f, shorter = loads ? other->montages[other->FindMontage("sword_combo")]->length : 0.0f;
				check(loads && graph->FindMask("upper") >= 0 && graph->FindBlendSpace("walk_run") >= 0 && length > 1.0f && shorter > 0.0f && std::abs(shorter - length) > 0.1f, "child_folder",
					Text("from another folder it finds the masks, blend spaces and montages of its parent; sword_combo %.2f s, with one of its own %.2f s", length, shorter));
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
