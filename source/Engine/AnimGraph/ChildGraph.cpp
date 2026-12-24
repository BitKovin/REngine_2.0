#include "ChildGraph.h"

#include <algorithm>
#include <set>

using nlohmann::json;

namespace
{
	const char* const RootKeys[] = { "model", "clipsFrom", "skeleton", "ground" };
	const char* const Mark = "overrides";
	const char* const Parents = "parent";       // the parent's version, in an override

	std::string TextOf(const json& value, const char* key)
	{
		const auto found = value.is_object() ? value.find(key) : value.end();
		return value.is_object() && found != value.end() && found->is_string() ? found->get<std::string>() : std::string();
	}

	bool IsFilledList(const json& value)
	{
		return value.is_array() && value.empty() == false && std::all_of(value.begin(), value.end(), [](const json& each) { return each.is_object(); });
	}

	// In a child: a function as a whole, and not only values in it. There a node is a group of fields, so none can be taken for this.
	bool IsWhole(const json& function) { return function.is_object() && function.contains("nodes") && function["nodes"].is_array(); }

	bool IsArrow(const json& entry) { return entry.contains("from") && entry.contains("to"); }

	bool HoldsPoses(const json& list)
	{
		return list.is_array() && std::any_of(list.begin(), list.end(), [](const json& each) { return each.is_object() && (each.contains("pose") || IsArrow(each)); });
	}

	// Names stay when something is put in front of an entry, numbers do not.
	std::string PlainNameOf(const json& entry)
	{
		if (entry.is_object() == false) return "";
		if (IsArrow(entry))
		{
			std::string name;
			const json& from = entry["from"];
			if (from.is_string()) name = from.get<std::string>();
			else for (const json& each : from) if (each.is_string()) name += (name.empty() ? "" : "+") + each.get<std::string>();
			return name + ">" + TextOf(entry, "to");
		}
		for (const char* key : { "name", "value", "bone", "clip" })
			if (const std::string name = TextOf(entry, key); name.empty() == false) return name;
		return "";
	}

	std::vector<std::string> NamesOf(const json& list)
	{
		std::vector<std::string> names;
		for (const json& entry : list)
		{
			const std::string plain = PlainNameOf(entry);
			std::string name = plain.empty() ? std::to_string(names.size()) : plain;
			for (int i = 2; std::find(names.begin(), names.end(), name) != names.end(); ++i) name = plain + "#" + std::to_string(i);
			names.push_back(name);
		}
		return names;
	}

	// "Stand>Crouch.time" in a list: the entry, and what is left behind its name. -1 = there is none.
	int EntryOf(const json& list, const std::string& path, std::string& rest)
	{
		int found = -1;
		size_t length = 0;
		const std::vector<std::string> names = NamesOf(list);
		for (size_t i = 0; i < names.size(); ++i)
		{
			const bool fits = path.compare(0, names[i].size(), names[i]) == 0 && (path.size() == names[i].size() || path[names[i].size()] == '.');
			if (fits && names[i].size() >= length) found = static_cast<int>(i), length = names[i].size();
		}
		if (found < 0)
		{
			const size_t end = std::min(path.find('.'), path.size());
			if (end == 0 || end > 4 || std::all_of(path.begin(), path.begin() + end, [](char c) { return c >= '0' && c <= '9'; }) == false) return -1;
			const int number = std::stoi(path.substr(0, end));
			// By its number only where nothing has a name: else it may be something else by now.
			if (number >= static_cast<int>(list.size()) || PlainNameOf(list[number]).empty() == false) return -1;
			found = number;
			length = end;
		}
		rest = length < path.size() ? path.substr(length + 1) : "";
		return found;
	}

	bool SetIn(json& at, const std::string& path, const json& value)
	{
		if (at.is_array())
		{
			std::string rest;
			const int entry = EntryOf(at, path, rest);
			return entry >= 0 && rest.empty() == false && SetIn(at[entry], rest, value);
		}
		if (at.is_object() == false) return false;

		const size_t point = path.find('.');
		const std::string step = path.substr(0, point);
		if (point == std::string::npos)
		{
			if (value.is_null()) at.erase(step);
			else at[step] = value;
			return true;
		}
		if (at.contains(step) == false)
		{
			if (value.is_null()) return true;
			at[step] = json::object();
		}
		return SetIn(at[step], path.substr(point + 1), value);
	}

	json* FindIn(json& list, const char* key, const std::string& name)
	{
		if (list.is_array())
			for (json& each : list) if (TextOf(each, key) == name) return &each;
		return nullptr;
	}

	// From another node: a pose by its id, a value as { "node": ... }.
	bool IsWire(const json& value, const json& graph)
	{
		if (value.is_object()) return value.contains("node");
		return value.is_string() && FindIn(const_cast<json&>(graph["nodes"]), "id", value.get<std::string>()) != nullptr;
	}

	const json* GetIn(const json& at, const std::string& path)
	{
		if (at.is_array())
		{
			std::string rest;
			const int entry = EntryOf(at, path, rest);
			return entry < 0 ? nullptr : rest.empty() ? &at[entry] : GetIn(at[entry], rest);
		}
		const size_t point = path.find('.');
		const auto found = at.is_object() ? at.find(path.substr(0, point)) : at.end();
		if (at.is_object() == false || found == at.end()) return nullptr;
		return point == std::string::npos ? &*found : GetIn(*found, path.substr(point + 1));
	}

	// "n_move/Stand/n_idle". A state may have any name, also one with a / in it.
	json* NodeAt(json& graph, const std::string& path, json*& in)
	{
		if (graph.is_object() == false || graph.contains("nodes") == false) return nullptr;
		in = &graph;
		if (json* node = FindIn(graph["nodes"], "id", path)) return node;
		for (json& node : graph["nodes"])
		{
			const std::string front = TextOf(node, "id") + "/";
			if (node.contains("states") == false || node["states"].is_array() == false || path.compare(0, front.size(), front) != 0) continue;
			for (json& state : node["states"])
			{
				const std::string both = front + TextOf(state, "name") + "/";
				if (state.contains("pose") == false || path.compare(0, both.size(), both) != 0) continue;
				if (json* found = NodeAt(state["pose"], path.substr(both.size()), in)) return found;
			}
		}
		return nullptr;
	}

	// What makes the graph what it is. A child has it from its parent.
	bool IsFixed(const std::string& key)
	{
		static const std::set<std::string> fixed = { "id", "type", "at", "title", "note", "comments", "function", "inputs", "pins", "states", "arrows", "pose" };
		return fixed.count(key) > 0;
	}

	// "inputs.yaw" of a call: a value can be another one in a child, a pose is a wire. Empty: it can.
	std::string WhyNoInput(const json& root, const json& call, const std::string& name, const std::string& function)
	{
		const std::string called = TextOf(call, "type") == "Parent" ? function : TextOf(call, "function");
		if (root.contains("functions") && root["functions"].contains(called))
			for (const json& input : ChildGraph::InputNodesOf(root["functions"][called]))
				if (TextOf(input, "name") == name) return input.contains("valueType") ? "" : "a child graph cannot change this";
		return "\"" + called + "\" has no input \"" + name + "\"";
	}

	void ApplyNodes(const json& root, json& graph, const json& nodes, const std::string& function, std::vector<ChildGraph::Lost>& lost)
	{
		if (nodes.is_object() == false) return;
		for (const auto& [id, fields] : nodes.items())
		{
			json* in = nullptr;
			json* node = NodeAt(graph, id, in);
			if (fields.is_object() == false) { lost.push_back({ function, id, "", fields, "what is changed in a node is a group of fields: { ... }" }); continue; }
			for (const auto& [field, value] : fields.items())
			{
				const std::string first = field.substr(0, field.find('.')), last = field.substr(field.rfind('.') + 1);
				const bool inside = field.find('.') != std::string::npos && (first == "states" || first == "arrows");
				const json* was = node ? GetIn(*node, field) : nullptr;
				if (node == nullptr) lost.push_back({ function, id, field, value, "the parent has no such node" });
				else if (first == "inputs" && field.size() > 7 && IsWire(value, *in) == false)
				{
					if (const std::string why = WhyNoInput(root, *node, field.substr(7), function); why.empty()) SetIn(*node, field, value);
					else lost.push_back({ function, id, field, value, why });
				}
				else if (IsWire(value, *in) || (was && was->is_string() && IsWire(*was, *in)) || (IsFixed(first) && inside == false) || IsFixed(last) || (inside && (last == "name" && first == "states")) || (inside && first == "arrows" && (last == "from" || last == "to")))
					lost.push_back({ function, id, field, value, "a child graph cannot change this" });
				else if (SetIn(*node, field, value) == false) lost.push_back({ function, id, field, value, "the parent has no \"" + field.substr(0, field.rfind('.')) + "\" there" });
			}
		}
	}

	// ---------------------------------------------------------------------------------------------------------------------

	std::set<std::string> KeysOf(const json& a, const json& b)
	{
		std::set<std::string> keys;
		for (const auto& [key, value] : a.items()) keys.insert(key);
		for (const auto& [key, value] : b.items()) keys.insert(key);
		return keys;
	}

	void Compare(const json& was, const json& now, const std::string& path, json& out, const json& graph);

	void CompareFields(const json& graph, const json& was, const json& now, const std::string& path, json& out, const std::function<bool(const std::string&)>& skips)
	{
		static const json none;
		for (const std::string& key : KeysOf(was, now))
			if (skips(key) == false) Compare(was.contains(key) ? was[key] : none, now.contains(key) ? now[key] : none, path + key, out, graph);
	}

	void CompareEntries(const json& graph, const json& was, const json& now, const std::string& path, json& out, const std::function<bool(const std::string&)>& skips)
	{
		if (was.is_array() == false || now.is_array() == false || was.size() != now.size()) return;
		const std::vector<std::string> names = NamesOf(was);
		for (size_t i = 0; i < was.size(); ++i)
			if (was[i].is_object() && now[i].is_object()) CompareFields(graph, was[i], now[i], path + names[i] + ".", out, skips);
	}

	void Compare(const json& was, const json& now, const std::string& path, json& out, const json& graph)
	{
		if (was == now || IsWire(now, graph) || (was.is_string() && IsWire(was, graph))) return;
		if (was.is_object() && now.is_object() && was.contains("node") == false) CompareFields(graph, was, now, path + ".", out, [](const std::string&) { return false; });
		else if (HoldsPoses(was) || HoldsPoses(now) || (IsFilledList(was) && IsFilledList(now) && was.size() == now.size()))
			CompareEntries(graph, was, now, path + ".", out, [](const std::string& key) { return key == "pose"; });
		else out[path] = now;
	}

	void CompareNodes(const json& was, const json& now, const std::string& prefix, json& out)
	{
		if (was == now || was.is_object() == false || now.is_object() == false || was.contains("nodes") == false || now.contains("nodes") == false) return;
		for (const json& before : was["nodes"])
		{
			const std::string id = TextOf(before, "id");
			const auto node = std::find_if(now["nodes"].begin(), now["nodes"].end(), [&id](const json& each) { return TextOf(each, "id") == id; });
			if (node == now["nodes"].end() || *node == before) continue;

			json fields = json::object();
			CompareFields(was, before, *node, "", fields, IsFixed);
			if (const json none = json::object(); before.contains("inputs") || node->contains("inputs"))
				CompareFields(was, before.value("inputs", none), node->value("inputs", none), "inputs.", fields, [](const std::string&) { return false; });
			if (before.contains("states") && node->contains("states"))
			{
				CompareEntries(was, before["states"], (*node)["states"], "states.", fields, [](const std::string& key) { return key == "name" || key == "at" || key == "pose"; });
				for (const json& state : before["states"])
					for (const json& other : (*node)["states"])
						if (TextOf(state, "name") == TextOf(other, "name") && state.contains("pose") && other.contains("pose"))
							CompareNodes(state["pose"], other["pose"], prefix + id + "/" + TextOf(state, "name") + "/", out);
			}
			if (before.contains("arrows") && node->contains("arrows"))
				CompareEntries(was, before["arrows"], (*node)["arrows"], "arrows.", fields, [](const std::string& key) { return key == "from" || key == "to"; });
			if (fields.empty() == false) out[prefix + id] = fields;
		}
	}
}

namespace
{
	void ForNodes(json& graph, const std::function<void(json&)>& visit)
	{
		if (graph.is_object() == false || graph.contains("nodes") == false || graph["nodes"].is_array() == false) return;
		for (json& node : graph["nodes"])
		{
			visit(node);
			if (node.is_object() && node.contains("states") && node["states"].is_array())
				for (json& state : node["states"]) if (state.is_object() && state.contains("pose")) ForNodes(state["pose"], visit);
		}
	}

	const char* const InputKeys[] = { "valueType", "enum", "default", "doc" };

	// An override with the parent's version in it, and with each of its inputs as they are there: the parent may have changed them since.
	void Join(json& function, const json& parents)
	{
		function[Mark] = true;
		function[Parents] = parents;
		if (parents.is_object() == false || parents.contains("nodes") == false || parents["nodes"].is_array() == false) return;
		for (const json& theirs : ChildGraph::InputNodesOf(parents))
		{
			bool there = false;
			for (json& node : function["nodes"])
			{
				if (TextOf(node, "type") != "Input" || TextOf(node, "name") != TextOf(theirs, "name")) continue;
				there = true;
				for (const char* key : InputKeys)
				{
					if (theirs.contains(key)) node[key] = theirs[key];
					else node.erase(key);
				}
			}
			if (there) continue;
			json input = theirs;
			std::string id = TextOf(theirs, "id");
			while (FindIn(function["nodes"], "id", id)) id += "_";
			input["id"] = id;
			function["nodes"].push_back(std::move(input));
		}
	}
}

namespace ChildGraph
{
	bool IsChild(const json& file) { return TextOf(file, "parent").empty() == false; }

	std::string ParentOf(const json& file, const std::string& folder)
	{
		const std::string parent = TextOf(file, "parent");
		return parent.empty() || parent.compare(0, 9, "GameData/") == 0 ? parent : folder + parent;
	}

	Whole Load(const json& file, const std::string& folder, const std::function<json(const std::string&)>& read)
	{
		Whole whole;
		std::vector<json> chain = { file };
		std::string at = folder;
		while (IsChild(chain.back()))
		{
			const std::string path = ParentOf(chain.back(), at);
			if (std::find(whole.files.begin(), whole.files.end(), path) != whole.files.end() || whole.files.size() > 30)
			{
				whole.problem = "the parents go in a circle: " + path;
				return whole;
			}
			chain.push_back(read(path));
			if (chain.back().is_object() == false)
			{
				whole.problem = "the parent " + path + " is missing or not valid JSON";
				return whole;
			}
			const size_t slash = path.find_last_of('/');
			at = slash == std::string::npos ? "" : path.substr(0, slash + 1);
			whole.files.push_back(path);
			if (at != folder && std::find(whole.folders.begin(), whole.folders.end(), at) == whole.folders.end()) whole.folders.push_back(at);
		}

		whole.graph = chain.back();
		for (size_t i = chain.size() - 1; i-- > 0;)
		{
			if (const std::string model = TextOf(whole.graph, "model"); model.empty() == false) whole.models.insert(whole.models.begin(), model);
			whole.lost = Apply(whole.graph, chain[i]);
		}
		Unmark(whole.graph);
		return whole;
	}

	bool IsOverride(const json& graph, const std::string& function)
	{
		return graph.contains("functions") && graph["functions"].contains(function) && graph["functions"][function].contains(Mark);
	}

	void Override(json& graph, const std::string& function, const json& parents)
	{
		if (graph.contains("functions") == false || graph["functions"].contains(function) == false) return;
		const json at = parents.is_object() ? parents.value("outputAt", json::array({ 0, 0 })) : json::array({ 0, 0 });
		const auto place = [&at](int left, int down) { return json::array({ static_cast<int>(at[0].get<double>()) - left, static_cast<int>(at[1].get<double>()) + down }); };

		json own = { { "nodes", json::array() }, { "output", "n_parent" }, { "outputAt", at } }, inputs = json::object();
		for (const json& theirs : InputNodesOf(parents))
		{
			const std::string name = TextOf(theirs, "name"), id = "n_input" + (inputs.empty() ? "" : std::to_string(inputs.size() + 1));
			own["nodes"].push_back({ { "id", id }, { "type", "Input" }, { "name", name }, { "at", place(440, 80 * static_cast<int>(inputs.size())) } });
			inputs[name] = theirs.contains("valueType") ? json{ { "node", id } } : json(id);
		}
		json call = { { "id", "n_parent" }, { "type", "Parent" }, { "at", place(220, 0) } };
		if (inputs.empty() == false) call["inputs"] = inputs;
		own["nodes"].push_back(std::move(call));
		json theirs = parents;
		if (theirs.is_object()) theirs.erase(Mark);
		Join(own, theirs);
		graph["functions"][function] = std::move(own);
	}

	std::vector<json> InputNodesOf(const json& function)
	{
		std::vector<json> inputs;
		if (function.is_object() == false) return inputs;
		if (function.contains(Parents)) return InputNodesOf(function[Parents]);
		if (function.contains("nodes") && function["nodes"].is_array())
			for (const json& node : function["nodes"])
				if (TextOf(node, "type") == "Input" && std::none_of(inputs.begin(), inputs.end(), [&node](const json& each) { return TextOf(each, "name") == TextOf(node, "name"); })) inputs.push_back(node);
		return inputs;
	}

	std::vector<std::string> InputsOf(const json& function)
	{
		std::vector<std::string> names;
		for (const json& input : InputNodesOf(function)) names.push_back(TextOf(input, "name"));
		return names;
	}

	void Detach(json& graph)
	{
		Unmark(graph);
		if (graph.contains("functions") == false || graph["functions"].is_object() == false) return;
		std::vector<std::string> left;
		for (const auto& [name, function] : graph["functions"].items()) if (function.is_object() && function.contains(Parents)) left.push_back(name);
		while (left.empty() == false)
		{
			const std::string name = left.back();
			left.pop_back();
			json& functions = graph["functions"];
			json parents = functions[name][Parents];
			functions[name].erase(Parents);

			std::string fresh = name + " base";
			for (int i = 2; functions.contains(fresh); ++i) fresh = name + " base " + std::to_string(i);
			bool called = false;
			ForNodes(functions[name], [&](json& node)
			{
				if (TextOf(node, "type") != "Parent") return;
				node["type"] = "Function";
				node["function"] = fresh;
				called = true;
			});
			if (called == false) continue;
			if (parents.contains(Parents)) left.push_back(fresh);
			functions[fresh] = std::move(parents);
		}
	}

	void Unmark(json& graph)
	{
		if (graph.contains("functions") && graph["functions"].is_object())
			for (auto& [name, function] : graph["functions"].items()) if (function.is_object()) function.erase(Mark);
	}

	std::vector<Lost> Apply(json& graph, const json& child)
	{
		std::vector<Lost> lost;
		Unmark(graph);
		if (child.contains("graph")) lost.push_back({ "", "", "graph", child["graph"], "a child graph has no nodes of its own" });
		for (const char* key : RootKeys)
			if (const auto own = child.find(key); own != child.end())
			{
				if (own->is_null()) graph.erase(key);
				else graph[key] = *own;
			}

		if (child.contains("variables") && child["variables"].is_object())
			for (const auto& [name, value] : child["variables"].items())
			{
				json* variable = graph.contains("variables") ? FindIn(graph["variables"], "name", name) : nullptr;
				if (variable == nullptr) lost.push_back({ "", "", name, value, "the parent has no such variable" });
				else if (value.is_null()) variable->erase("default");
				else (*variable)["default"] = value;
			}

		if (child.contains("nodes") && graph.contains("graph")) ApplyNodes(graph, graph["graph"], child["nodes"], "", lost);
		if (child.contains("functions") && child["functions"].is_object())
			for (const auto& [name, nodes] : child["functions"].items())
			{
				static json none;
				const bool there = graph.contains("functions") && graph["functions"].contains(name);
				if (IsWhole(nodes))
				{
					if (there)
					{
						const json parents = graph["functions"][name];
						graph["functions"][name] = nodes;
						Join(graph["functions"][name], parents);
					}
					else lost.push_back({ name, "", "", nodes, "the parent has no such function" });
					continue;
				}
				ApplyNodes(graph, there ? graph["functions"][name] : none, nodes, name, lost);
			}
		return lost;
	}

	void Put(json& child, const Lost& lost)
	{
		if (lost.node.empty() && lost.function.empty() == false) child["functions"][lost.function] = lost.value;
		else if (lost.node.empty() && lost.field == "graph") child["graph"] = lost.value;
		else if (lost.node.empty()) child["variables"][lost.field] = lost.value;
		else
		{
			json& nodes = lost.function.empty() ? child["nodes"] : child["functions"][lost.function];
			if (lost.field.empty()) nodes[lost.node] = lost.value;
			else nodes[lost.node][lost.field] = lost.value;
		}
	}

	std::string IndexPath(const json& node, const std::string& field)
	{
		std::string path, rest = field;
		const json* at = &node;
		while (rest.empty() == false)
		{
			std::string step;
			if (at && at->is_array())
			{
				std::string behind;
				const int entry = EntryOf(*at, rest, behind);
				if (entry < 0) return "";
				step = std::to_string(entry);
				rest = behind;
				at = &(*at)[entry];
			}
			else
			{
				const size_t point = rest.find('.');
				step = rest.substr(0, point);
				rest = point == std::string::npos ? "" : rest.substr(point + 1);
				const bool there = at && at->is_object() && at->contains(step);
				at = there ? &(*at)[step] : nullptr;
			}
			path += (path.empty() ? "" : ".") + step;
		}
		return path;
	}

	json Changes(const json& parent, const json& now)
	{
		json child = json::object();
		for (const char* key : RootKeys)
		{
			const json was = parent.value(key, json()), is = now.value(key, json());
			if (was != is) child[key] = is;
		}

		json variables = json::object(), nodes = json::object(), functions = json::object();
		if (parent.contains("variables") && now.contains("variables"))
			for (const json& before : parent["variables"])
				for (const json& each : now["variables"])
					if (TextOf(each, "name") == TextOf(before, "name") && each.value("default", json()) != before.value("default", json()))
						variables[TextOf(each, "name")] = each.value("default", json());

		if (parent.contains("graph") && now.contains("graph")) CompareNodes(parent["graph"], now["graph"], "", nodes);
		if (parent.contains("functions") && now.contains("functions"))
			for (const auto& [name, graph] : parent["functions"].items())
			{
				json inside = json::object();
				if (IsOverride(now, name))
				{
					functions[name] = now["functions"][name];
					functions[name].erase(Mark);
					functions[name].erase(Parents);
				}
				else if (now["functions"].contains(name)) CompareNodes(graph, now["functions"][name], "", inside);
				if (inside.empty() == false) functions[name] = inside;
			}
		if (variables.empty() == false) child["variables"] = variables;
		if (nodes.empty() == false) child["nodes"] = nodes;
		if (functions.empty() == false) child["functions"] = functions;
		return child;
	}
}
