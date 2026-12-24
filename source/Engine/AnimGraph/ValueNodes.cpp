#include "ValueNodes.h"

#include <algorithm>
#include <cctype>

using nlohmann::json;

namespace
{
	ValueNodePin Number(const char* name, const char* label, json start = 0.0) { return { name, label, "float", false, std::move(start), "" }; }
	ValueNodePin Any(const char* name, const char* label) { return { name, label, "any", false, nullptr, "" }; }
	ValueNodePin YesNo(const char* name, const char* label) { return { name, label, "bool", false, false, "" }; }

	ValueNodeType Sign(const char* type, const char* title, const char* category, const char* sign, const char* result, const char* doc)
	{
		const std::string text = std::string("{a} ") + sign + " {b}";
		if (std::string(result) == "bool" && std::string(category) == "Compare" && (std::string(sign) == "==" || std::string(sign) == "!="))
			return { type, title, category, doc, { Any("a", "A"), Any("b", "B") }, { { "", "", result, text } } };
		return { type, title, category, doc, { Number("a", "A"), Number("b", "B") }, { { "", "", result, text } } };
	}

	ValueNodeType Function(const char* name, const char* doc, std::vector<ValueNodePin> pins, const char* result = "float", const char* title = nullptr)
	{
		std::string text = std::string(name) + "(";
		for (size_t i = 0; i < pins.size(); ++i) text += (i ? ", {" : "{") + pins[i].name + "}";
		return { name, title ? title : name, "Math", doc, std::move(pins), { { "", "", result, text + ")" } } };
	}

	std::vector<ValueNodeType> MakeTypes()
	{
		std::vector<ValueNodeType> all;

		all.push_back({ "Variable", "Variable", "Values", "A variable of the graph", { { "name", "Name", "variable", true, nullptr, "Which one" } }, { { "", "", "any", "{name}" } } });
		all.push_back({ "Expression", "Expression", "Values", "A line of text: speed > 1 and not crouched", { { "text", "Text", "text", true, nullptr, "What is worked out" } }, { { "", "", "any", "{text}" } } });
		all.push_back({ "Playing", "Playing", "Values", "Something plays in that slot", { { "slot", "Slot", "slot", true, nullptr, "Which one" } }, { { "", "", "bool", "Playing(\"{slot}\")" } } });
		all.push_back({ "SlotWeight", "Slot Weight", "Values", "How far that slot covers what is below it, 0 to 1", { { "slot", "Slot", "slot", true, nullptr, "Which one" } }, { { "", "", "float", "SlotWeight(\"{slot}\")" } } });

		all.push_back(Sign("Add", "Add", "Math", "+", "any", "A + B"));
		all.push_back(Sign("Subtract", "Subtract", "Math", "-", "any", "A - B"));
		all.push_back(Sign("Multiply", "Multiply", "Math", "*", "any", "A * B"));
		all.push_back(Sign("Divide", "Divide", "Math", "/", "any", "A / B"));
		all.push_back(Sign("Remainder", "Remainder", "Math", "%", "float", "What is left of A / B"));
		all.push_back({ "Negate", "Negate", "Math", "With the other sign", { Number("a", "A") }, { { "", "", "any", "-{a}" } } });
		all.push_back(Function("Min", "The smaller one", { Number("a", "A"), Number("b", "B") }));
		all.push_back(Function("Max", "The larger one", { Number("a", "A"), Number("b", "B") }));
		all.push_back(Function("Clamp", "Kept between two values", { Number("value", "Value"), Number("min", "Min"), Number("max", "Max", 1.0) }));
		all.push_back(Function("Lerp", "Between A and B", { Number("a", "A"), Number("b", "B", 1.0), Number("share", "Share", 0.5) }));
		all.push_back({ "MapRange", "Map Range", "Math", "From one range to another, kept inside of it",
			{ Number("value", "Value"), Number("inMin", "In from"), Number("inMax", "In to", 1.0), Number("outMin", "Out from"), Number("outMax", "Out to", 1.0) },
			{ { "", "", "float", "Lerp({outMin}, {outMax}, Clamp(({value} - {inMin}) / ({inMax} - {inMin}), 0, 1))" } } });
		all.push_back(Function("Abs", "Without its sign", { Number("a", "A") }));
		all.push_back(Function("Sign", "-1, 0 or 1", { Number("a", "A") }));
		all.push_back(Function("Floor", "Rounded down", { Number("a", "A") }));
		all.push_back(Function("Ceil", "Rounded up", { Number("a", "A") }));
		all.push_back(Function("Round", "To the nearest whole number", { Number("a", "A") }));
		all.push_back(Function("Sqrt", "Square root", { Number("a", "A") }));
		all.push_back(Function("Sin", "Of an angle in radians", { Number("a", "A") }));
		all.push_back(Function("Cos", "Of an angle in radians", { Number("a", "A") }));
		all.push_back(Function("Length", "Of a vector", { Any("v", "Vector") }));
		all.push_back(Function("Vec2", "Two numbers as one value", { Number("x", "X"), Number("y", "Y") }, "vec2", "Make Vec2"));
		all.push_back(Function("Vec3", "Three numbers as one value", { Number("x", "X"), Number("y", "Y"), Number("z", "Z") }, "vec3", "Make Vec3"));
		all.push_back({ "BreakVec3", "Break Vec3", "Math", "The parts of a vector", { Any("v", "Vector") }, { { "x", "X", "float", "{v}.x" }, { "y", "Y", "float", "{v}.y" }, { "z", "Z", "float", "{v}.z" } } });

		all.push_back(Sign("Less", "Less", "Compare", "<", "bool", "A < B"));
		all.push_back(Sign("LessEqual", "Less or Equal", "Compare", "<=", "bool", "A <= B"));
		all.push_back(Sign("Greater", "Greater", "Compare", ">", "bool", "A > B"));
		all.push_back(Sign("GreaterEqual", "Greater or Equal", "Compare", ">=", "bool", "A >= B"));
		all.push_back(Sign("Equal", "Equal", "Compare", "==", "bool", "A is the same as B"));
		all.push_back(Sign("NotEqual", "Not Equal", "Compare", "!=", "bool", "A is something else than B"));

		all.push_back({ "And", "And", "Logic", "Both are true", { YesNo("a", "A"), YesNo("b", "B") }, { { "", "", "bool", "{a} and {b}" } } });
		all.push_back({ "Or", "Or", "Logic", "One of them is true", { YesNo("a", "A"), YesNo("b", "B") }, { { "", "", "bool", "{a} or {b}" } } });
		all.push_back({ "Not", "Not", "Logic", "The opposite", { YesNo("a", "A") }, { { "", "", "bool", "not {a}" } } });
		all.push_back({ "Select", "Select", "Logic", "One of two values", { YesNo("condition", "When"), Any("a", "True"), Any("b", "False") }, { { "", "", "any", "{condition} ? {a} : {b}" } } });
		return all;
	}

	// Brackets, unless it is one word, one number, one text or one call.
	std::string Inside(const std::string& text)
	{
		size_t i = 0;
		while (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_' || text[i] == '.')) ++i;
		if (i == text.size() && i > 0) return text;
		if (i > 0 && text[i] == '(')
		{
			int depth = 0;
			for (size_t at = i; at < text.size(); ++at)
			{
				if (text[at] == '(') ++depth;
				if (text[at] == ')' && --depth == 0) return at + 1 == text.size() ? text : "(" + text + ")";
			}
		}
		return "(" + text + ")";
	}
}

const std::vector<ValueNodeType>& ValueNodeTypes()
{
	static const std::vector<ValueNodeType> types = MakeTypes();
	return types;
}

const ValueNodeType* FindValueNode(const std::string& type)
{
	for (const ValueNodeType& each : ValueNodeTypes())
		if (each.type == type) return &each;

	// A value that goes into a function. Its text is its name, as if it was typed. It is not in the list: only a function can have it.
	static const ValueNodeType input = { "Input", "Input", "Functions", "", { { "name", "Name", "name", true, nullptr, "" } }, { { "", "", "any", "{name}" } } };
	return type == input.type ? &input : nullptr;
}

void ValueWires::Add(const std::string& prefix, const std::string& id, const json& entry)
{
	nodes[prefix + id] = { FindValueNode(entry.at("type").get<std::string>()), &entry, prefix };
}

bool ValueWires::TextOf(const json& value, const std::string& prefix, std::string& text, Mistake& mistake) const
{
	std::vector<std::string> open;
	return Compose(value, prefix, open, text, mistake);
}

bool ValueWires::Compose(const json& value, const std::string& prefix, std::vector<std::string>& open, std::string& text, Mistake& mistake) const
{
	if (value.is_string()) { text = value.get<std::string>(); return true; }
	if (value.is_number() || value.is_boolean()) { text = value.dump(); return true; }
	if (value.is_array())
	{
		text = value.size() == 2 ? "Vec2(" : "Vec3(";
		for (size_t i = 0; i < value.size(); ++i) text += (i ? ", " : "") + value[i].dump();
		text += ")";
		return true;
	}

	const std::string name = value.is_object() && value.contains("node") && value["node"].is_string() ? value["node"].get<std::string>() : std::string();
	const auto found = nodes.find(prefix + name);
	if (name.empty() || found == nodes.end()) { mistake.message = "the wire leads nowhere"; return false; }
	const Node& node = found->second;

	if (std::find(open.begin(), open.end(), found->first) != open.end()) { mistake = { found->first, "", "the wire goes in a circle" }; return false; }

	const std::string wanted = value.contains("out") && value["out"].is_string() ? value["out"].get<std::string>() : std::string();
	const ValueNodeOut* out = nullptr;
	for (const ValueNodeOut& each : node.type->outs)
		if (each.name == wanted) out = &each;
	if (out == nullptr) { mistake.message = node.type->title + " has no output \"" + wanted + "\""; return false; }

	open.push_back(found->first);
	std::map<std::string, std::string> pieces;
	for (const ValueNodePin& pin : node.type->pins)
	{
		const auto given = node.entry->find(pin.name);
		const json& holds = given != node.entry->end() && !given->is_null() ? *given : pin.start;
		if (holds.is_null() || holds == "") { mistake = { found->first, pin.name, (pin.label.empty() ? pin.name : pin.label) + (pin.setting ? " is not chosen" : " is not connected") }; return false; }

		std::string piece;
		if (Compose(holds, node.prefix, open, piece, mistake) == false)
		{
			if (mistake.node.empty()) mistake = { found->first, pin.name, mistake.message };
			return false;
		}
		pieces[pin.name] = pin.setting && pin.type != "text" ? piece : Inside(piece);
	}
	open.pop_back();

	text.clear();
	for (size_t i = 0; i < out->text.size(); ++i)
	{
		const size_t end = out->text[i] == '{' ? out->text.find('}', i) : std::string::npos;
		if (end == std::string::npos) { text += out->text[i]; continue; }
		text += pieces[out->text.substr(i + 1, end - i - 1)];
		i = end;
	}
	return true;
}

std::vector<std::string> ValueWires::Behind(const json& wire, const std::string& prefix) const
{
	std::vector<std::string> all;
	const auto found = nodes.find(prefix + (wire.is_object() && wire.contains("node") && wire["node"].is_string() ? wire["node"].get<std::string>() : std::string()));
	if (found == nodes.end()) return all;

	for (const ValueNodePin& pin : found->second.type->pins)
	{
		const auto given = found->second.entry->find(pin.name);
		if (given == found->second.entry->end() || given->is_object() == false) continue;
		for (const std::string& id : Behind(*given, found->second.prefix))
			if (std::find(all.begin(), all.end(), id) == all.end()) all.push_back(id);
	}
	all.push_back(found->first);
	return all;
}
