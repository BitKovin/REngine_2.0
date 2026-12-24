#pragma once

#include <functional>
#include <string>
#include <vector>

#include "../json.hpp"

// A child graph is another graph with a few things changed: other clips, other blend times, other defaults, or a whole function made
// another way. What changes in the parent reaches it, except in those functions. The file (guard_tired.animgraph.json) names the parent and holds what differs:
//
//   {
//       "parent": "guard.animgraph.json",                      beside it, or a path from GameData/
//       "model": "GameData/models/npc/mobster.glb",            and "clipsFrom", "skeleton", "ground": instead of the parent's
//       "variables": { "speed": 1.2 },                         defaults
//       "nodes": {
//           "n_gaze": { "yawLimit": 40 },
//           "n_aim": { "inputs.yaw": "look * 0.5" },           a value that goes into a function
//           "n_move": { "arrows.Stand>Crouch.time": 0.6 },     a list goes by what an entry is called, else by its number
//           "n_move/Stand/n_idle": { "clip": "idle_tired" }    in a state
//       },
//       "functions": {
//           "Arms": { "n_hold": { "clip": "pistol_low" } },    values in the parent's function
//           "Legs": { "nodes": [ ... ], "output": "n_a" }      or one of its own instead: an override. It has the inputs of the parent's
//                                                              and calls that one with a node { "type": "Parent" }
//       }
//   }
//
// Outside of an override the wires are those of the parent as well. null = as the node has it by itself. A list that got longer or shorter is there as a whole. Only JSON goes in and out: the engine
// and Anim Studio both use this.
namespace ChildGraph
{
	// Something that is changed and is no longer in the parent.
	struct Lost
	{
		std::string function, node, field;    // as in the file; a variable: only the field, an override: only the function
		nlohmann::json value;
		std::string message;
	};

	struct Whole
	{
		nlohmann::json graph;                 // the parent with the changes in it, like any other graph
		std::vector<std::string> files;       // of all parents, the nearest first
		std::vector<std::string> folders;     // the same, without what comes twice; not the own one
		std::vector<std::string> models;      // of the parents: their clips can be used as well
		std::vector<Lost> lost;               // of the child itself
		std::string problem;                  // not empty: there is no graph
	};

	bool IsChild(const nlohmann::json& file);
	std::string ParentOf(const nlohmann::json& file, const std::string& folder);    // the path of its file

	// `read` gives what is in a file, and something that is no object when there is none.
	Whole Load(const nlohmann::json& file, const std::string& folder, const std::function<nlohmann::json(const std::string&)>& read);

	std::vector<Lost> Apply(nlohmann::json& graph, const nlohmann::json& child);        // the functions that the child overrides are marked

	// The functions of a graph that Apply gave back: is it the child's own, and not the parent's? The mark is not for files, and
	// neither is the parent's version, which stays in the function under "parent" for the nodes that call it.
	bool IsOverride(const nlohmann::json& graph, const std::string& function);
	void Override(nlohmann::json& graph, const std::string& function, const nlohmann::json& parents);    // it starts with a call to the parent's: the same pose as before
	void Unmark(nlohmann::json& graph);
	void Detach(nlohmann::json& graph);                                                 // no child any more: what is called of the parent becomes a function of its own

	// What goes into a function: its nodes { "type": "Input", "name": "Pose" }, each name once. An override has those of the parent's.
	// A value has its type with it: { "type": "Input", "name": "yaw", "valueType": "float", "default": 0 }. An enum is that of a
	// variable: "valueType": "enum", "enum": "weapon".
	std::vector<nlohmann::json> InputNodesOf(const nlohmann::json& function);
	std::vector<std::string> InputsOf(const nlohmann::json& function);                  // only the names

	void Put(nlohmann::json& child, const Lost& lost);                                  // back into the file: it may fit again one day
	std::string IndexPath(const nlohmann::json& node, const std::string& field);        // "arrows.Stand>Crouch.time" is "arrows.2.time"; empty: there is none
	nlohmann::json Changes(const nlohmann::json& parent, const nlohmann::json& now);     // what a child has to say to come from one to the other
}
