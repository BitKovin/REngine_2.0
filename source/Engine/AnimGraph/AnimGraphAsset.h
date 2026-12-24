#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../json.hpp"
#include "AnimExpression.h"
#include "AnimNode.h"
#include "BlendSpace.h"
#include "Montage.h"

// A loaded graph: its nodes as the file has them, with everything that is found by name turned into a number. All
// characters share one; it never changes.
//
// The file (GameData/animations/npc/guard.animgraph.json):
//
//   {
//       "variables": [ { "name": "speed", ... } ],       what code tells it (AnimVariable.h)
//       "model": "GameData/models/npc/base.glb",         runs on this one when code names no other
//       "clipsFrom": [ "GameData/models/npc/mobster.glb" ],  clips of other models, beside those of the model it runs on
//       "skeleton": "npc",                               npc.skeleton.json beside it: masks
//       "graph": { "output": "n_gaze", "nodes": [ ... ] },
//       "functions": { "Arms": { "output": "n_shot", "nodes": [ ... ] } }
//   }
//
// A node is { "id", "type", "at": [x, y] } and its fields by name. A pose input holds the id of a node, or a graph of its
// own (the states of a machine). A value holds a number or true/false; a text is always an expression; { "node": "n_add" }
// is a wire from a value node (ValueNodes.h).
// A file with a "parent" instead of a "graph" is that one with a few things changed: ChildGraph.h.
// { "type": "Function", "function": "Arms" } stands for the pose of that function. "comments" beside "nodes" are for people.

class AnimSkeleton;

struct AnimMistake
{
	std::string node;        // its id, empty = the graph itself
	std::string field;       // "layers.0.mask"
	std::string message;
	int from = 0, length = 0;   // in the text of the field

	std::string where;       // for people: "Aim" (Turn Chain)
};

// A share for every bone.
struct AnimMask
{
	std::string name;
	std::vector<float> weights;
};

class AnimGraphAsset
{
public:

	// Characters with the same file and model share it. A graph is tied to no model: names of bones and clips are looked up in
	// the one it is loaded for, and clips which that one lacks are taken from the graph's. Empty = the one in the file. Null
	// when there is no graph to run.
	static std::shared_ptr<const AnimGraphAsset> Load(const std::string& path, const std::string& model = "");

	// `folder`: where the files it names are.
	static std::shared_ptr<const AnimGraphAsset> Read(const nlohmann::json& file, const std::string& folder, const std::string& name, const std::string& model = "");

	// A child graph with its parents put together, as Read takes it. Every other graph stays as it is. Nothing when a parent is
	// missing; `problem` says so.
	static nlohmann::json Whole(const nlohmann::json& file, const std::string& folder, std::string& problem);

	std::string name, folder;
	std::shared_ptr<const AnimSkeleton> skeleton;
	AnimVariables variables;

	std::vector<std::unique_ptr<AnimNode>> nodes;
	PoseLink output;
	std::vector<std::string> slots;                              // those it has a node for
	std::vector<std::string> definedSlots;                       // all in the metadata of its models
	std::vector<AnimMask> masks;
	std::vector<std::shared_ptr<const BlendSpace>> blendSpaces;
	std::vector<std::shared_ptr<const AnimMontage>> montages;    // of its models: what the game can play in the slots
	AnimExpressions expressions;

	std::map<std::string, int> calls;   // by the id of a Function node: the node that gives its pose
	std::map<std::string, std::string> valueNodes;   // their titles by id; what they give is in the expressions
	std::vector<AnimMistake> mistakes;

	int FindMask(const std::string& name) const;
	int FindBlendSpace(const std::string& name) const;
	int FindMontage(std::string_view name) const;
	std::vector<std::string> MontageNames() const;
	std::string NoSlot(const std::string& slot) const;        // what is said about a name that is not defined
	std::vector<std::string> NotifyNames() const;             // that its clips, montages and states can send
	std::vector<std::string> NamesOf(ValueKind kind) const;   // of masks, blend spaces, clips
	const std::string& NameOf(ValueKind kind, int index) const;
};

// What a node uses in Bind().
class AnimLoader
{
public:

	AnimLoader(AnimGraphAsset& into);

	const AnimSkeleton& Skeleton() const { return *graph.skeleton; }
	int Slot(const std::string& name);                               // a new one when the name is new
	int Read(const RuleRef& rule, const std::string& field, const ExpressionScope& scope);
	int Read(const std::string& text, const ValueType& type, const std::string& field, const ExpressionScope& scope);
	void Mistake(const std::string& field, const std::string& message, int from = 0, int length = 0);
	int Try(const std::string& text, const ValueType& type, ExpressionMistake& mistake);   // reports nothing
	ValueType TypeOf(const std::string& text, ExpressionMistake& mistake) const;            // None when it cannot be read

	const AnimNode* node = nullptr;   // the one being loaded
	void UseInputs(std::function<const ExpressionInput*(const std::string&)> input, std::function<std::vector<std::string>()> names);   // of the function that the text is in
	AnimGraphAsset& graph;

private:

	ExpressionReader reader;
};

// Every node type with its fields, the functions of expressions: what the editor knows.
nlohmann::json DescribeAnimApi();

void RegisterAnimNodes();   // keeps the built-in nodes in the program
