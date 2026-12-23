#pragma once

#include <map>
#include <string>
#include <vector>

#include "../json.hpp"

// Values as nodes: Variable, Add, Less, Select, Clamp... A node is a piece of an expression: "{a} + {b}". A wire puts the
// pieces together, and what a pose node gets is one expression, read like a typed one. So a value that is wired and the same
// value typed as text cannot differ.
//
// In a file a pin that is wired holds { "node": "n_add" }, and "out" for a node with more than one output.

struct ValueNodePin
{
	std::string name, label;
	std::string type;           // "float", "bool", "any"; of a setting "variable", "slot" or "text"
	bool setting = false;       // chosen in the panel, without a pin
	nlohmann::json start;       // when nothing is given; null = something has to be
	std::string doc;
};

struct ValueNodeOut { std::string name, label, type, text; };

struct ValueNodeType
{
	std::string type, title, category, doc;
	std::vector<ValueNodePin> pins;
	std::vector<ValueNodeOut> outs;
};

const std::vector<ValueNodeType>& ValueNodeTypes();
const ValueNodeType* FindValueNode(const std::string& type);

// The value nodes of one file.
class ValueWires
{
public:

	struct Mistake { std::string node, field, message; };

	// `prefix`: of the graph it stands in; its wires name nodes of the same graph. The entry has to stay.
	void Add(const std::string& prefix, const std::string& id, const nlohmann::json& entry);

	// The text of what a pin holds: a number, an expression or a wire. False with a mistake when a wire leads nowhere.
	bool TextOf(const nlohmann::json& value, const std::string& prefix, std::string& text, Mistake& mistake) const;

	// The value nodes behind a wire, the farthest first.
	std::vector<std::string> Behind(const nlohmann::json& wire, const std::string& prefix) const;

	struct Node { const ValueNodeType* type; const nlohmann::json* entry; std::string prefix; };
	const std::map<std::string, Node>& All() const { return nodes; }

private:

	bool Compose(const nlohmann::json& value, const std::string& prefix, std::vector<std::string>& open, std::string& text, Mistake& mistake) const;

	std::map<std::string, Node> nodes;   // by the whole id
};
