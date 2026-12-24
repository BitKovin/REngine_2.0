#include "AnimGraphAsset.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include "../FileSystem/FileSystem.h"
#include "../Logger.hpp"
#include "AnimInstance.h"
#include "ChildGraph.h"
#include "Nodes.h"
#include "StateMachine.h"
#include "ValueNodes.h"

using nlohmann::json;

namespace
{
	// "PlayClip" in a file is the class PlayClipNode.
	std::string ClassName(const std::string& type) { return type + "Node"; }

	std::string TypeInFile(const std::string& className)
	{
		return className.size() > 4 && className.compare(className.size() - 4, 4, "Node") == 0 ? className.substr(0, className.size() - 4) : className;
	}

	// What a node may hold beside its fields.
	bool IsOwnKey(const std::string& key)
	{
		return key == "id" || key == "type" || key == "at" || key == "title" || key == "note" || key == "muted" || key == "function" || key == "pins" || key == "comments";
	}

	std::string TextOf(const json& value, const char* key)
	{
		const auto found = value.find(key);
		return found != value.end() && found->is_string() ? found->get<std::string>() : std::string();
	}

	// ------------------------------------------------------------------------------------------------------------------

	class Builder
	{
	public:

		Builder(AnimGraphAsset& into, const json& from) : asset(into), file(from), load(into)
		{
			load.UseInputs([this](const std::string& name) -> const ExpressionInput*
			{
				const int scope = Scope();
				if (scope < 0) return nullptr;
				const auto found = scopes[scope].values.find(name);
				return found != scopes[scope].values.end() ? &found->second.is : nullptr;
			},
			[this]()
			{
				std::vector<std::string> names;
				if (const int scope = Scope(); scope >= 0) for (const auto& [name, value] : scopes[scope].values) names.push_back(name);
				return names;
			});
		}

		void Build()
		{
			if (file.contains("graph") == false || file["graph"].is_object() == false)
			{
				load.Mistake("", "the file has no graph");
				return;
			}

			asset.output.target = ReadGraph(file["graph"], "");
			CutCircles(asset.output, "");
			for (int number = 0; number < static_cast<int>(asset.nodes.size()); ++number) CountUses(number);

			// Values are read once all slots are known: Playing("Action") may stand before the slot.
			// First what goes into functions, from the outside to the inside: the texts in there use it.
			for (size_t i = 0; i < scopes.size(); ++i) ReadInputs(static_cast<int>(i));
			for (const Text& text : texts) ReadValue(text);
			for (const auto& node : asset.nodes)
			{
				load.node = node.get();
				node->Bind(load);
			}
			load.node = nullptr;
			FindKinds();
			for (const auto& [id, value] : values.All()) asset.valueNodes[id] = value.type->title;
		}

	private:

		struct Text
		{
			AnimNode* node;
			const AnimField* field;
			void* address;
			std::string path;
			std::string text;
			const json* wire = nullptr;   // instead of the text: the value nodes in front of it
			std::string prefix;
		};

		AnimGraphAsset& asset;
		const json& file;
		AnimLoader load;
		std::vector<Text> texts;
		ValueWires values;

		struct Body                        // a function that is being read
		{
			std::string name;
			const json* function;
			std::map<std::string, int> inputs;    // by their names: the node whose pose goes in, -1 = none
			int scope;
		};
		std::vector<Body> open;

		// The values that go into one call of a function. A text in there finds them by their names.
		struct ValueInput
		{
			ExpressionInput is;
			const json* given = nullptr;          // what the call has for it
			json start;                           // when it has nothing
		};
		struct Call
		{
			std::string id, prefix;               // of the call, and of the graph that it stands in
			int around = -1;                      // the call that this one is inside of
			std::map<std::string, ValueInput> values;
		};
		std::vector<Call> scopes;
		std::vector<int> scopeOf;                 // of every node
		int textScope = -2;                       // while a text is read that belongs to no node

		int Scope() const { return textScope != -2 ? textScope : load.node ? scopeOf[load.node->place.number] : -1; }

		void ReadInputs(int scope)
		{
			for (auto& [name, value] : scopes[scope].values)
			{
				const Call& call = scopes[scope];
				textScope = call.around;
				if (value.given) value.is.expression = ReadWire(*value.given, call.prefix, value.is.type, call.id, "inputs." + name);
				else if (value.start.is_null() == false)
				{
					textScope = -1;
					value.is.expression = ReadWire(value.start, "", value.is.type, call.id, "inputs." + name);
				}
				textScope = -2;
				if (value.is.expression >= 0) continue;

				AnimExpression nothing;
				nothing.type = value.is.type;
				if (value.is.type.kind == ValueKind::Clip || value.is.type.kind == ValueKind::BlendSpace) nothing.constant.number = -1;
				nothing.text = value.is.type.kind == ValueKind::Bool ? "false" : "0";
				value.is.expression = asset.expressions.Add(std::move(nothing));
			}
		}

		// The type of an input that is a value. An enum is that of a variable: values of both can be compared.
		ValueType TypeOfInput(const json& input, const std::string& id)
		{
			const std::string kind = TextOf(input, "valueType"), name = TextOf(input, "enum");
			ValueType type{ VariableKind(kind) };
			if (type.kind == ValueKind::None) MistakeOnce(id, "valueType", "there is no type \"" + kind + "\"" + DidYouMean(kind, { "bool", "int", "float", "vec2", "vec3", "enum", "clip", "blend space" }));
			if (type.kind != ValueKind::Enum) return type;

			const int variable = asset.variables.Find(name);
			if (variable >= 0 && asset.variables.all[variable].type.kind == ValueKind::Enum) return asset.variables.all[variable].type;
			MistakeOnce(id, "enum", name.empty() ? "it is not chosen which enum" : "no enum variable \"" + name + "\"" + DidYouMean(name, asset.variables.Names()));
			return {};
		}

		// The nodes that cache a pose, by its name: of the graph that is read, and of those around it. A state sees what is cached
		// outside of the machine, a function what is cached in itself and in the main graph.
		std::vector<std::map<std::string, int>> cached;
		size_t ownCached = 0;                          // the first graph of the function that is read

		void Cache(const std::string& name, const AnimNode::Place& place)
		{
			if (name.empty()) return;                  // the node says so itself
			for (size_t i = ownCached; i < cached.size(); ++i)
				if (cached[i].count(name)) return MistakeAt(place.id, "name", "two poses are cached as \"" + name + "\"");
			cached.back()[name] = place.number;
		}

		static bool Caches(const json& in, const std::string& name)
		{
			if (in.is_object() && TextOf(in, "type") == "CachePose" && TextOf(in, "name") == name) return true;
			return in.is_structured() && std::any_of(in.begin(), in.end(), [&name](const json& each) { return Caches(each, name); });
		}

		int ReadCached(const std::string& name, const std::string& id)
		{
			std::vector<std::string> names;
			for (size_t i = cached.size(); i-- > 0;)
			{
				if (i < ownCached && i > 0) continue;
				if (const auto found = cached[i].find(name); found != cached[i].end()) return found->second;
				for (const auto& [each, number] : cached[i]) names.push_back(each);
			}
			const bool isElsewhere = (file.contains("graph") && Caches(file["graph"], name)) || (file.contains("functions") && Caches(file["functions"], name));
			MistakeAt(id, "name", name.empty() ? "it is not chosen which pose" : isElsewhere ? "\"" + name + "\" is cached inside of another state or function: that cannot be seen from here" : "no pose is cached as \"" + name + "\"" + DidYouMean(name, names));
			return -1;
		}

		// The number of the node that gives the pose of a graph, -1 = none.
		int ReadGraph(const json& graph, const std::string& prefix)
		{
			cached.emplace_back();
			const int result = ReadNodes(graph, prefix);
			cached.pop_back();
			return result;
		}

		int ReadNodes(const json& graph, const std::string& prefix)
		{
			std::map<std::string, int> numbers;            // by the id in this graph
			std::map<std::string, const json*> stands;     // for a pose from elsewhere: calls of functions, what goes into this one, cached poses
			std::vector<std::pair<AnimNode*, const json*>> found;

			// The nodes are pointed at until the end of this: no copy.
			static const json none = json::array();
			const json& nodes = graph.contains("nodes") && graph["nodes"].is_array() ? graph["nodes"] : none;
			for (const json& entry : nodes)
			{
				const std::string id = TextOf(entry, "id"), type = TextOf(entry, "type");
				if (id.empty() || numbers.count(id) || stands.count(id))
				{
					load.Mistake("", id.empty() ? "a node has no id" : "two nodes have the id \"" + id + "\"");
					continue;
				}
				const bool isValue = type == "Input" && open.empty() == false && scopes[open.back().scope].values.count(TextOf(entry, "name"));
				if (type == "Function" || type == "Parent" || type == "UseCachedPose" || (type == "Input" && isValue == false))
				{
					stands[id] = &entry;
					continue;
				}
				if (FindValueNode(type))
				{
					numbers[id] = -1;
					values.Add(prefix, id, entry);
					continue;
				}

				const AnimNodeType* known = AnimRegistry::Find(ClassName(type));
				if (known == nullptr)
				{
					std::vector<std::string> names = { "Function", "Input" };
					for (const auto& [name, each] : AnimRegistry::Types()) names.push_back(TypeInFile(name));
					for (const ValueNodeType& each : ValueNodeTypes()) names.push_back(each.type);
					MistakeAt(prefix + id, "type", "there is no node \"" + type + "\"" + DidYouMean(type, names));
					continue;
				}

				std::unique_ptr<AnimNode> node = known->create();
				node->place.id = prefix + id;
				node->place.number = static_cast<int>(asset.nodes.size());
				node->place.muted = entry.value("muted", false);
				numbers[id] = node->place.number;
				scopeOf.push_back(open.empty() ? -1 : open.back().scope);
				found.push_back({ node.get(), &entry });
				if (type == "Slot" && TextOf(entry, "name").empty() == false) load.Slot(TextOf(entry, "name"));
				if (type == "CachePose") Cache(TextOf(entry, "name"), node->place);
				asset.nodes.push_back(std::move(node));
			}

			// What goes into a call may be another call, so that one is read before it.
			std::vector<std::string> asked;
			const std::function<void(const std::string&)> settle = [&](const std::string& id)
			{
				const json& entry = *stands.at(id);
				asked.push_back(id);
				std::map<std::string, int> given;
				std::map<std::string, const json*> written;
				int first = -1;
				if (const auto inputs = entry.find("inputs"); inputs != entry.end() && inputs->is_object())
					for (const auto& [name, wire] : inputs->items())
					{
						if (wire.is_null()) continue;
						if (TakesValue(entry, name)) { written[name] = &wire; continue; }
						const std::string from = wire.is_string() ? wire.get<std::string>() : std::string(), place = "inputs." + name;
						given[name] = -1;
						if (std::find(asked.begin(), asked.end(), from) != asked.end()) MistakeAt(prefix + id, place, "the wire goes in a circle");
						else if (stands.count(from) == 0 && numbers.count(from) == 0) MistakeAt(prefix + id, place, wire.is_string() ? "no node \"" + from + "\"" : "a pose input holds the id of a node");
						else
						{
							if (numbers.count(from) == 0) settle(from);
							given[name] = numbers.at(from);
						}
						if (first < 0) first = given[name];
					}
				asked.pop_back();
				const int gives = ReadStand(entry, prefix, id, given, written);
				numbers[id] = entry.value("muted", false) ? first : gives;
				asset.calls[prefix + id] = numbers[id];
			};
			for (const auto& [id, entry] : stands) if (numbers.count(id) == 0) settle(id);

			for (const auto& [node, entry] : found)
			{
				load.node = node;
				const AnimNodeType* type = AnimRegistry::Find(node->TypeName());
				for (const AnimOwner* owner : type->owners)
					ReadFields(*node, *owner, owner->cast(node), *entry, "", prefix, numbers);
				CheckKeys(*type, *entry);
			}
			load.node = nullptr;

			const std::string output = TextOf(graph, "output");
			if (output.empty()) return -1;
			const auto at = numbers.find(output);
			if (at == numbers.end())
			{
				MistakeAt(prefix, "output", "no node \"" + output + "\"");
				return -1;
			}
			return at->second;
		}

		using Written = std::map<std::string, const json*>;

		// Whether what a call holds for an input is a value and not the node of a pose.
		bool TakesValue(const json& entry, const std::string& name) const
		{
			const json* function = nullptr;
			if (TextOf(entry, "type") == "Function")
			{
				const auto functions = file.find("functions");
				if (functions != file.end() && functions->is_object() && functions->contains(TextOf(entry, "function"))) function = &(*functions)[TextOf(entry, "function")];
			}
			else if (open.empty() == false) function = open.back().function;
			if (function == nullptr) return false;
			for (const json& input : ChildGraph::InputNodesOf(*function)) if (TextOf(input, "name") == name) return input.contains("valueType");
			return false;
		}

		// Whose pose it is that a call of a function, or an input inside of one, stands for.
		int ReadStand(const json& entry, const std::string& prefix, const std::string& own, const std::map<std::string, int>& given, const Written& written)
		{
			const std::string type = TextOf(entry, "type"), id = prefix + own;
			if (type == "Function") return ReadFunction(TextOf(entry, "function"), prefix, id, given, written);
			if (type == "UseCachedPose") return ReadCached(TextOf(entry, "name"), id);
			if (type == "Input")
			{
				const std::string name = TextOf(entry, "name");
				if (open.empty()) MistakeAt(id, "", "an input belongs into a function");
				else if (const auto at = open.back().inputs.find(name); at != open.back().inputs.end()) return at->second;
				else MistakeAt(id, "name", "\"" + open.back().name + "\"" + (open.back().function->contains("parent") ? " of the parent" : "") + " has no input \"" + name + "\"" + DidYouMean(name, ChildGraph::InputsOf(*open.back().function)));
				return -1;
			}
			if (open.empty() || open.back().function->contains("parent") == false)
			{
				MistakeAt(id, "", "there is nothing of a parent here: this belongs into a function that a child graph overrides");
				return -1;
			}
			return ReadBody(open.back().name, (*open.back().function)["parent"], prefix, id, given, written);
		}

		int ReadFunction(const std::string& name, const std::string& prefix, const std::string& id, const std::map<std::string, int>& given, const Written& written)
		{
			static const json none = json::object();
			const json& functions = file.contains("functions") && file["functions"].is_object() ? file["functions"] : none;
			if (functions.contains(name) == false)
			{
				std::vector<std::string> names;
				for (const auto& [each, graph] : functions.items()) names.push_back(each);
				MistakeAt(id, "function", "no function \"" + name + "\"" + DidYouMean(name, names));
				return -1;
			}
			if (std::any_of(open.begin(), open.end(), [&name](const Body& body) { return body.name == name; }))
			{
				MistakeAt(id, "function", "\"" + name + "\" is inside of itself");
				return -1;
			}
			return ReadBody(name, functions[name], prefix, id, given, written);
		}

		int ReadBody(const std::string& name, const json& function, const std::string& prefix, const std::string& id, const std::map<std::string, int>& given, const Written& written)
		{
			Body body{ name, &function, {}, static_cast<int>(scopes.size()) };
			Call call{ id, prefix, open.empty() ? -1 : open.back().scope, {} };
			for (const json& input : ChildGraph::InputNodesOf(function))
			{
				const std::string own = TextOf(input, "name"), at = id + "/" + TextOf(input, "id");
				if (input.contains("valueType") == false) { body.inputs[own] = -1; continue; }
				ValueInput value;
				value.is.type = TypeOfInput(input, at);
				if (IsPlainName(own) == false) MistakeAt(at, "name", "a value is called with letters, digits and _, and no word that expressions use");
				if (input.contains("default")) value.start = input["default"];
				if (const auto found = written.find(own); found != written.end()) value.given = found->second;
				call.values[own] = std::move(value);
			}
			scopes.push_back(std::move(call));
			for (const auto& [input, number] : given)
			{
				if (const auto at = body.inputs.find(input); at != body.inputs.end()) at->second = number;
				else MistakeAt(id, "inputs." + input, "\"" + name + "\" has no input \"" + input + "\"" + DidYouMean(input, ChildGraph::InputsOf(function)));
			}
			open.push_back(std::move(body));
			const size_t before = std::exchange(ownCached, cached.size());
			const int result = ReadGraph(function, id + "/");
			ownCached = before;
			open.pop_back();
			return result;
		}

		void ReadFields(AnimNode& node, const AnimOwner& owner, void* self, const json& from, const std::string& path, const std::string& prefix, const std::map<std::string, int>& numbers)
		{
			if (from.is_object() == false)
			{
				load.Mistake(path.empty() ? path : path.substr(0, path.size() - 1), "this is a group of fields: { ... }");
				return;
			}

			for (const AnimField& field : owner.fields)
			{
				const auto found = from.find(field.name);
				if (field.kind == FieldKind::State || found == from.end()) continue;

				void* address = field.address(self);
				const std::string place = path + field.name;
				const json& value = *found;

				if (field.kind == FieldKind::Pose)
				{
					PoseLink& link = *static_cast<PoseLink*>(address);
					if (value.is_object())
					{
						// A graph of its own. Its ids stand behind this node's.
						const AnimNode* before = load.node;
						std::string name = TextOf(from, "name");
						link.target = ReadGraph(value, node.place.id + "/" + (name.empty() ? place : name) + "/");
						load.node = before;
					}
					else if (value.is_string())
					{
						const auto at = numbers.find(value.get<std::string>());
						if (at == numbers.end()) load.Mistake(place, "no node \"" + value.get<std::string>() + "\"");
						else link.target = at->second;
					}
					else if (value.is_null() == false) load.Mistake(place, "a pose input holds the id of a node");
				}
				else if (field.structure)
				{
					if (field.isList == false) ReadFields(node, *field.structure, address, value, place + ".", prefix, numbers);
					else if (value.is_array() == false) load.Mistake(place, "this is a list");
					else
					{
						field.resize(address, value.size());
						for (size_t i = 0; i < value.size(); ++i)
							ReadFields(node, *field.structure, field.at(address, i), value[i], place + "." + std::to_string(i) + ".", prefix, numbers);
					}
				}
				else if (field.isRule)
				{
					RuleRef& rule = *static_cast<RuleRef*>(address);
					rule.text = value.is_string() ? value.get<std::string>() : value.dump();
				}
				else if (field.isTexts)
				{
					auto& list = *static_cast<std::vector<std::string>*>(address);
					list.clear();
					if (value.is_string()) list.push_back(value.get<std::string>());
					else if (value.is_array())
						for (const json& text : value)
							if (text.is_string()) list.push_back(text.get<std::string>());
				}
				else if (field.isText || field.isBone)
				{
					if (value.is_string() == false) load.Mistake(place, "this is a name");
					else if (field.isText) *static_cast<std::string*>(address) = value.get<std::string>();
					else
					{
						BoneRef& bone = *static_cast<BoneRef*>(address);
						bone.name = value.get<std::string>();
						if (load.Skeleton().FindBone(bone.name) < 0) load.Mistake(place, "no bone \"" + bone.name + "\"" + DidYouMean(bone.name, load.Skeleton().names));
					}
				}
				else if (field.set)
				{
					// A text is an expression. Everything else is written as one too: there is one way to read a value.
					if (value.is_null()) continue;
					if (value.is_object())
					{
						texts.push_back({ &node, &field, address, place, "", &value, prefix });
						continue;
					}
					std::string text = value.is_string() ? value.get<std::string>() : value.dump();
					if (value.is_array())
					{
						text = field.value.kind == ValueKind::Vec2 ? "Vec2(" : "Vec3(";
						for (size_t i = 0; i < value.size(); ++i) text += (i ? ", " : "") + value[i].dump();
						text += ")";
					}
					texts.push_back({ &node, &field, address, place, text });
				}
			}
		}

		void ReadValue(const Text& text)
		{
			load.node = text.node;
			const int expression = text.wire ? ReadWire(*text.wire, text.prefix, text.field->value, text.node->place.id, text.path) : load.Read(text.text, text.field->value, text.path, {});
			load.node = nullptr;
			if (expression < 0) return;

			const AnimExpression& e = asset.expressions.all[expression];
			if (e.op == AnimOp::Constant) text.field->set(text.address, e.constant);
			else if (text.field->kind != FieldKind::Pin)
			{
				load.node = text.node;
				load.Mistake(text.path, "this is fixed while the game runs: a plain value", 0, static_cast<int>(text.text.size()));
				load.node = nullptr;
				return;
			}
			// The type of an "any enum" is known by its expression, so that one is kept also when it never changes.
			if (e.op != AnimOp::Constant || (text.field->value.kind == ValueKind::Enum && text.field->value.of == nullptr))
				text.node->place.inputs.push_back({ expression, text.path, text.address, text.field->set });
		}

		// What the value nodes in front of a pin give, as one expression. A mistake is reported at the node that has it.
		int ReadWire(const json& wire, const std::string& prefix, const ValueType& type, const std::string& at, const std::string& path)
		{
			std::string whole;
			ValueWires::Mistake lost;
			if (values.TextOf(wire, prefix, whole, lost) == false)
			{
				MistakeOnce(lost.node.empty() ? at : lost.node, lost.node.empty() ? path : lost.field, lost.message);
				return -1;
			}

			ExpressionMistake mistake;
			const int expression = load.Try(whole, type, mistake);
			if (expression >= 0) return expression;
			if (wire.is_object() == false)
			{
				MistakeAt(at, path, mistake.message);
				asset.mistakes.back().from = mistake.from;
				asset.mistakes.back().length = mistake.length;
				return -1;
			}

			for (const std::string& id : values.Behind(wire, prefix))
			{
				std::string part;
				const json out = { { "node", id }, { "out", values.All().at(id).type->outs[0].name } };
				if (values.TextOf(out, "", part, lost) == false || load.TypeOf(part, mistake).kind != ValueKind::None) continue;
				MistakeOnce(id, values.All().at(id).type->type == "Variable" ? "name" : values.All().at(id).type->type == "Expression" ? "text" : "", mistake.message);
				return -1;
			}
			load.Try(whole, type, mistake);
			MistakeOnce(at, path, mistake.message);
			return -1;
		}

		// Several pins may lead to the same value node.
		void MistakeOnce(const std::string& id, const std::string& field, const std::string& message)
		{
			for (const AnimMistake& each : asset.mistakes)
				if (each.node == id && each.field == field && each.message == message) return;
			MistakeAt(id, field, message);
		}

		void CheckKeys(const AnimNodeType& type, const json& entry)
		{
			std::vector<std::string> names;
			for (const AnimOwner* owner : type.owners)
				for (const AnimField& field : owner->fields)
					if (field.kind != FieldKind::State) names.push_back(field.name);

			for (const auto& [key, value] : entry.items())
				if (IsOwnKey(key) == false && std::find(names.begin(), names.end(), key) == names.end())
					load.Mistake(key, type.title + " has no \"" + key + "\"" + DidYouMean(key, names));
		}

		void MistakeAt(const std::string& id, const std::string& field, const std::string& message)
		{
			AnimMistake mistake;
			mistake.node = id;
			mistake.field = field;
			mistake.message = message;
			asset.mistakes.push_back(mistake);
		}

		std::vector<int> above, done;

		void ForLinks(AnimNode& node, const std::function<void(PoseLink&, const std::string&)>& visit)
		{
			AnimRegistry::ForFields(node, [&visit](const AnimField& field, void* address, const std::string& path)
			{
				if (field.kind == FieldKind::Pose) visit(*static_cast<PoseLink*>(address), path);
			});
		}

		void CutCircles(PoseLink& link, const std::string&)
		{
			if (link.target < 0 || std::find(done.begin(), done.end(), link.target) != done.end()) return;

			const int number = link.target;
			above.push_back(number);
			AnimNode& node = *asset.nodes[number];
			ForLinks(node, [&](PoseLink& below, const std::string& path)
			{
				if (const auto begins = std::find(above.begin(), above.end(), below.target); begins != above.end())
				{
					const CachePoseNode* cache = nullptr;
					for (auto each = begins; each != above.end() && cache == nullptr; ++each) cache = dynamic_cast<const CachePoseNode*>(asset.nodes[*each].get());
					MistakeAt(node.place.id, path, cache ? "the cached pose \"" + cache->name + "\" would be made of itself" : "the wire goes in a circle");
					below.target = -1;
				}
				else CutCircles(below, path);
			});
			above.pop_back();
			done.push_back(number);
		}

		// ---- Which nodes give additive poses, and whether each goes to where it fits.

		std::vector<int> known;    // the nodes whose kind is found

		PoseKind KindOf(const PoseLink& link)
		{
			if (link.target < 0) return PoseKind::Whole;
			AnimNode& node = *asset.nodes[link.target];
			if (std::find(known.begin(), known.end(), link.target) != known.end()) return node.place.gives;
			known.push_back(link.target);

			AnimKinds kinds;
			bool first = true;
			ForLinks(node, [&](PoseLink& below, const std::string&)
			{
				const PoseKind kind = KindOf(below);
				if (first && below.target >= 0) kinds.first = kind, first = false;
			});
			kinds.chosen = [&](const std::string& field) { return KindChosen(node, field); };
			return node.place.gives = node.Gives(kinds);
		}

		// Of all clips or blend spaces that an expression can come out as; a variable counts with its default.
		void Choices(int expression, std::vector<int>& found) const
		{
			const AnimExpression& e = asset.expressions.all[expression];
			if (e.op == AnimOp::Constant) found.push_back(e.constant.number);
			else if (e.op == AnimOp::Variable) found.push_back(asset.variables.all[e.index].start.number);
			else if (e.op == AnimOp::Choose) Choices(e.b, found), Choices(e.c, found);
		}

		PoseKind KindChosen(AnimNode& node, const std::string& asked)
		{
			std::vector<std::pair<int, std::string>> found;    // with the field, for a mistake
			bool isSpace = false;
			AnimRegistry::ForFields(node, [&](const AnimField& field, void* address, const std::string& path)
			{
				if (path != asked && path.compare(0, asked.size() + 1, asked + ".") != 0) return;
				if (field.value.kind != ValueKind::Clip && field.value.kind != ValueKind::BlendSpace) return;
				isSpace = field.value.kind == ValueKind::BlendSpace;

				std::vector<int> numbers;
				for (const AnimNode::Input& input : node.place.inputs) if (input.path == path) Choices(input.expression, numbers);
				if (numbers.empty()) numbers.push_back(field.get(address).number);
				for (const int number : numbers) if (number >= 0) found.push_back({ number, path });
			});
			if (found.empty()) return PoseKind::Whole;

			const auto kindOf = [&](int number) { return isSpace ? asset.blendSpaces[number]->kind : asset.skeleton->clips[number].kind; };
			for (const auto& [number, path] : found)
				if (kindOf(number) != kindOf(found[0].first))
				{
					const ValueKind kind = isSpace ? ValueKind::BlendSpace : ValueKind::Clip;
					MistakeAt(node.place.id, path, "\"" + asset.NameOf(kind, found[0].first) + "\" and \"" + asset.NameOf(kind, number) + "\" cannot take turns here: " + Differ(kindOf(number), kindOf(found[0].first)));
					break;
				}
			return kindOf(found[0].first);
		}

		static std::string Differ(PoseKind a, PoseKind b)
		{
			return a == PoseKind::Whole || b == PoseKind::Whole ? "only one of them is additive" : "they are additive in different spaces";
		}

		void FindKinds()
		{
			for (const auto& node : asset.nodes) { PoseLink link; link.target = node->place.number; KindOf(link); }

			for (const auto& node : asset.nodes)
			{
				bool first = true;
				PoseKind same = PoseKind::Whole;
				AnimRegistry::ForFields(*node, [&](const AnimField& field, void* address, const std::string& path)
				{
					if (field.kind != FieldKind::Pose) return;
					const PoseLink& link = *static_cast<PoseLink*>(address);
					if (link.target < 0) return;

					const PoseKind kind = KindOf(link);
					if (field.wantsAdditive && kind == PoseKind::Whole) MistakeAt(node->place.id, path, "this needs an additive pose: from Make Additive, or a clip that is set to additive");
					else if (field.wantsWhole && kind != PoseKind::Whole) MistakeAt(node->place.id, path, "this pose is additive: only Apply Additive can take it");
					if (field.wantsAdditive || field.wantsWhole) return;

					if (first) same = kind, first = false;
					else if (kind != same) MistakeAt(node->place.id, path, "it does not go together with the first pose: " + Differ(kind, same));
				});
			}
			if (KindOf(asset.output) != PoseKind::Whole)
				MistakeAt(asset.nodes[asset.output.target]->place.id, "", "the result is additive: put Apply Additive behind it");
		}

		std::map<int, int> uses;

		void CountUses(int number)
		{
			ForLinks(*asset.nodes[number], [this](PoseLink& link, const std::string&)
			{
				if (link.target >= 0 && ++uses[link.target] > 1) asset.nodes[link.target]->place.shared = true;
			});
		}
	};

	// "upper": { "spine_01": 1 } covers the bone and all below it. A bone further down can have a share of its own.
	std::vector<AnimMask> ReadMasks(const json& file, const AnimSkeleton& skeleton, std::vector<std::string>& mistakes)
	{
		std::vector<AnimMask> masks;
		const json given = file.value("masks", json::object());
		for (const auto& [name, bones] : given.items())
		{
			AnimMask mask{ name, std::vector<float>(skeleton.names.size(), 0.0f) };
			for (const auto& [bone, share] : bones.items())
				if (skeleton.FindBone(bone) < 0) mistakes.push_back("mask \"" + name + "\": no bone \"" + bone + "\"" + DidYouMean(bone, skeleton.names));

			for (size_t i = 0; i < mask.weights.size(); ++i)
			{
				const auto own = bones.find(skeleton.names[i]);
				if (own != bones.end() && own->is_number()) mask.weights[i] = std::clamp(own->get<float>(), 0.0f, 1.0f);
				else if (skeleton.parents[i] >= 0) mask.weights[i] = mask.weights[skeleton.parents[i]];
			}
			masks.push_back(std::move(mask));
		}
		return masks;
	}

	// Those of all Make Virtual Bone nodes: the poses have them from the start.
	void FindVirtualBones(const json& in, std::vector<VirtualBone>& found)
	{
		if (in.is_object() && TextOf(in, "type") == "MakeVirtualBone")
		{
			const VirtualBone bone{ TextOf(in, "name"), TextOf(in, "parent"), TextOf(in, "bone") };
			if (std::find(found.begin(), found.end(), bone) == found.end()) found.push_back(bone);
		}
		else if (in.is_structured()) for (const json& each : in) FindVirtualBones(each, found);
	}

	void ReadVariables(const json& file, AnimGraphAsset& graph)
	{
		static const json none = json::array();
		const json& given = file.contains("variables") && file["variables"].is_array() ? file["variables"] : none;
		for (size_t i = 0; i < given.size(); ++i)
		{
			const json& from = given[i];
			AnimVariable variable;
			variable.name = TextOf(from, "name");
			variable.doc = TextOf(from, "doc");
			variable.unit = TextOf(from, "unit");

			const auto mistake = [&](const char* field, const std::string& message)
			{
				AnimMistake entry;
				entry.field = "variables." + std::to_string(i) + "." + field;
				entry.message = message;
				entry.where = "the variable \"" + variable.name + "\"";
				graph.mistakes.push_back(entry);
			};

			const std::string type = TextOf(from, "type");
			variable.type.kind = VariableKind(type);
			if (IsPlainName(variable.name) == false) mistake("name", "a name is letters, digits and _, and no word that expressions use");
			else if (graph.variables.Find(variable.name) >= 0) mistake("name", "there are two of this name");
			else if (variable.type.kind == ValueKind::None) mistake("type", "there is no type \"" + type + "\"" + DidYouMean(type, { "bool", "int", "float", "vec2", "vec3", "enum", "clip", "blend space" }));
			else
			{
				if (variable.type.kind == ValueKind::Enum)
				{
					auto entries = std::make_shared<AnimEnum>();
					entries->name = "enum";
					for (const json& entry : from.contains("entries") && from["entries"].is_array() ? from["entries"] : none)
					{
						const std::string name = entry.is_string() ? entry.get<std::string>() : entry.dump();
						if (IsPlainName(name) == false || entries->Find(name) >= 0) mistake("entries", "\"" + name + "\" is no name, or is there twice");
						else entries->entries.push_back(name);
					}
					if (entries->entries.empty()) mistake("entries", "it needs entries to choose from");
					variable.type.of = entries.get();
					graph.variables.enums.push_back(std::move(entries));
				}
				if (variable.type.kind == ValueKind::Clip || variable.type.kind == ValueKind::BlendSpace) variable.start.number = -1;

				const auto start = from.find("default");
				if (start != from.end() && ValueFromJson(variable.type, *start, graph, variable.start) == false) mistake("default", start->dump() + " is no " + type);

				const auto range = from.find("range");
				if (range != from.end() && range->is_array() && range->size() == 2 && (*range)[0].is_number() && (*range)[1].is_number())
				{
					variable.hasRange = true;
					variable.range = glm::vec2((*range)[0].get<float>(), (*range)[1].get<float>());
				}
				graph.variables.all.push_back(std::move(variable));
			}
		}
	}

	json ReadJson(const std::string& path)
	{
		return json::parse(FileSystemEngine::ReadFile(path), nullptr, false, true);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// AnimLoader

AnimLoader::AnimLoader(AnimGraphAsset& into) : graph(into), reader(into.expressions, into.variables)
{
	reader.find = [this](ValueKind kind, const std::string& name)
	{
		return kind == ValueKind::Clip ? graph.skeleton->FindClip(name) : kind == ValueKind::Mask ? graph.FindMask(name) : graph.FindBlendSpace(name);
	};
	reader.names = [this](ValueKind kind) { return graph.NamesOf(kind); };
	reader.slots = [this]() { return graph.slots; };
	reader.notifies = [this]() { return graph.NotifyNames(); };
}

void AnimLoader::UseInputs(std::function<const ExpressionInput*(const std::string&)> input, std::function<std::vector<std::string>()> names)
{
	reader.input = std::move(input);
	reader.inputs = std::move(names);
}

int AnimLoader::Slot(const std::string& name)
{
	const auto found = std::find(graph.slots.begin(), graph.slots.end(), name);
	if (found != graph.slots.end()) return static_cast<int>(found - graph.slots.begin());
	graph.slots.push_back(name);
	return static_cast<int>(graph.slots.size()) - 1;
}

int AnimLoader::Read(const RuleRef& rule, const std::string& field, const ExpressionScope& scope)
{
	return Read(rule.text, rule.type, field, scope);
}

int AnimLoader::Read(const std::string& text, const ValueType& type, const std::string& field, const ExpressionScope& scope)
{
	ExpressionMistake mistake;
	const int result = reader.Read(text, type, scope, mistake);
	if (result < 0) Mistake(field, mistake.message, mistake.from, mistake.length);
	return result;
}

int AnimLoader::Try(const std::string& text, const ValueType& type, ExpressionMistake& mistake)
{
	return reader.Read(text, type, {}, mistake);
}

ValueType AnimLoader::TypeOf(const std::string& text, ExpressionMistake& mistake) const
{
	AnimExpressions scratch;
	ExpressionReader other(scratch, graph.variables);
	other.find = reader.find;
	other.names = reader.names;
	other.slots = reader.slots;
	other.notifies = reader.notifies;
	other.inputs = reader.inputs;
	ExpressionInput typed;                     // the numbers of its expressions are none of this list
	if (reader.input) other.input = [&](const std::string& name) -> const ExpressionInput*
	{
		const ExpressionInput* found = reader.input(name);
		if (found) typed.type = found->type;
		return found ? &typed : nullptr;
	};
	const int result = other.Read(text, {}, {}, mistake);
	return result < 0 ? ValueType{} : scratch.all[result].type;
}

void AnimLoader::Mistake(const std::string& field, const std::string& message, int from, int length)
{
	AnimMistake mistake;
	mistake.node = node ? node->place.id : "";
	mistake.field = field;
	mistake.message = message;
	mistake.from = from;
	mistake.length = length;
	graph.mistakes.push_back(std::move(mistake));
}

// ---------------------------------------------------------------------------------------------------------------------
// AnimGraphAsset

std::shared_ptr<const AnimGraphAsset> AnimGraphAsset::Load(const std::string& path, const std::string& model)
{
	static std::mutex mutex;
	static std::map<std::pair<std::string, std::string>, std::weak_ptr<const AnimGraphAsset>> known;

	std::lock_guard lock(mutex);
	if (auto graph = known[{ path, model }].lock()) return graph;

	const json file = ReadJson(path);
	const size_t slash = path.find_last_of('/');
	const std::string folder = slash == std::string::npos ? "" : path.substr(0, slash + 1), name = slash == std::string::npos ? path : path.substr(slash + 1);

	if (file.is_object() == false)
	{
		Logger::Error("%s", "[anim] " + path + " is missing or not valid JSON");
		return nullptr;
	}

	const std::shared_ptr<const AnimGraphAsset> graph = Read(file, folder, name, model);
	if (graph)
		for (const AnimMistake& mistake : graph->mistakes)
			Logger::Error("%s", "[anim] " + name + (model.empty() ? "" : " on " + model) + (mistake.where.empty() ? "" : ", " + mistake.where) + ": " + mistake.message);

	known[{ path, model }] = graph;
	return graph;
}

json AnimGraphAsset::Whole(const json& file, const std::string& folder, std::string& problem)
{
	if (ChildGraph::IsChild(file) == false) return file;

	ChildGraph::Whole whole = ChildGraph::Load(file, folder, ReadJson);
	problem = whole.problem;
	if (problem.empty() == false) return json();

	// What Read has to know about the parents beside the graph itself.
	json lost = json::array();
	for (const ChildGraph::Lost& each : whole.lost)
	{
		const std::string node = each.node.empty() ? (each.function.empty() ? "" : "\"" + each.function + "\"") : "\"" + (each.function.empty() ? "" : each.function + ", ") + each.node + "\"" + (each.field.empty() ? "" : ", ");
		lost.push_back(node + each.field + ": " + each.message);
	}
	whole.graph["parents"] = { { "folders", whole.folders }, { "models", whole.models }, { "lost", lost } };
	for (const char* key : { "blendSpaces", "montages", "slots" })
		if (file.contains(key)) whole.graph[key] = file[key];
	return whole.graph;
}

std::shared_ptr<const AnimGraphAsset> AnimGraphAsset::Read(const json& given, const std::string& folder, const std::string& name, const std::string& runsOn)
{
	RegisterAnimNodes();

	std::string problem;
	const json file = Whole(given, folder, problem);
	if (problem.empty() == false)
	{
		Logger::Error("%s", "[anim] " + name + ": " + problem);
		return nullptr;
	}
	const json parents = file.value("parents", json::object());
	std::vector<std::string> folders = { folder };                    // where the files it names are: the own ones first
	for (const json& each : parents.value("folders", json::array())) folders.push_back(each.get<std::string>());

	auto graph = std::make_shared<AnimGraphAsset>();
	graph->name = name;
	graph->folder = folder;

	const std::string own = TextOf(file, "model"), model = runsOn.empty() ? own : runsOn;
	std::vector<std::string> clipsFrom;
	if (file.contains("clipsFrom") && file["clipsFrom"].is_array())
		for (const json& from : file["clipsFrom"])
			if (from.is_string()) clipsFrom.push_back(from.get<std::string>());
	if (model != own) clipsFrom.push_back(own);
	for (const json& each : parents.value("models", json::array()))
		if (const std::string other = each.get<std::string>(); other != model && std::find(clipsFrom.begin(), clipsFrom.end(), other) == clipsFrom.end()) clipsFrom.push_back(other);
	graph->skeleton = AnimSkeleton::Of(model, clipsFrom);
	if (graph->skeleton == nullptr)
	{
		Logger::Error("%s", "[anim] " + name + ": the model \"" + model + "\" has no bones or is missing");
		return nullptr;
	}

	const auto mistake = [&graph](const std::string& field, const std::string& message)
	{
		AnimMistake entry;
		entry.field = field;
		entry.message = message;
		graph->mistakes.push_back(entry);
	};

	for (const std::string& from : clipsFrom)
	{
		const auto other = AnimSkeleton::Of(from);
		const auto& bones = graph->skeleton->names;
		if (other == nullptr || other->clips.empty()) { if (from != own) mistake("clipsFrom", "\"" + from + "\" is missing or has no clips"); }
		else if (std::none_of(bones.begin(), bones.end(), [&other](const std::string& bone) { return other->FindBone(bone) >= 0; }))
			mistake("clipsFrom", "\"" + from + "\" has none of the bones of " + model);
	}

	std::vector<VirtualBone> virtuals;
	for (const char* part : { "graph", "functions" }) if (file.contains(part)) FindVirtualBones(file[part], virtuals);
	graph->skeleton = AnimSkeleton::With(graph->skeleton, virtuals);

	for (const std::string& message : graph->skeleton->mistakes) mistake("", message);
	for (const json& lost : parents.value("lost", json::array())) mistake("changes", lost.get<std::string>());

	if (const std::string skeleton = TextOf(file, "skeleton"); skeleton.empty() == false)
	{
		json masks;
		for (const std::string& each : folders)
			if (masks.is_object() == false) masks = ReadJson(each + skeleton + ".skeleton.json");
		std::vector<std::string> wrong;
		if (masks.is_object()) graph->masks = ReadMasks(masks, *graph->skeleton, wrong);
		else wrong.push_back("the file " + skeleton + ".skeleton.json is missing or not valid JSON");
		for (const std::string& message : wrong) mistake("skeleton", message);
	}

	// All blend spaces of the folder can be used. The editor hands over those that are not saved yet.
	// A child has those of its parent as well; one of its own with the same name counts instead.
	{
		const std::string end = ".blendspace.json";
		std::map<std::string, std::string> names;                 // with the folder
		for (const std::string& in : folders)
			for (std::string path : FileSystemEngine::GetFilesInPath(in))
			{
				const size_t slash = path.find_last_of("/\\");
				if (slash != std::string::npos) path = path.substr(slash + 1);
				if (path.size() > end.size() && path.compare(path.size() - end.size(), end.size(), end) == 0) names.insert({ path.substr(0, path.size() - end.size()), in });
			}
		const json given = file.value("blendSpaces", json::object());
		for (const auto& [each, content] : given.items()) names.insert({ each, folder });

		for (const auto& [each, in] : names)
		{
			const json content = given.contains(each) ? given[each] : ReadJson(in + each + end);
			if (content.is_object() == false)
			{
				if (given.contains(each) == false || content.is_null() == false) mistake("", each + end + " is not valid JSON");   // null: deleted in the editor
				continue;
			}
			graph->blendSpaces.push_back(BlendSpace::Read(content, each, *graph->skeleton));
			for (const std::string& message : graph->blendSpaces.back()->mistakes) mistake("blendSpaces", "blend space \"" + each + "\": " + message);
		}
	}

	// Slots and montages come with the models, the nearest first. The editor hands over all that there are.
	graph->definedSlots = graph->skeleton->slots;
	if (file.contains("slots"))
	{
		graph->definedSlots.clear();
		for (const json& slot : file["slots"]) if (slot.is_string()) graph->definedSlots.push_back(slot.get<std::string>());
	}
	const std::map<std::string, json> montages = file.contains("montages") ? file["montages"].get<std::map<std::string, json>>() : graph->skeleton->montages;
	for (const auto& [montage, content] : montages)
	{
		graph->montages.push_back(AnimMontage::Read(content, montage, *graph->skeleton));
		const AnimMontage& read = *graph->montages.back();
		for (const AnimMontage::Mistake& each : read.mistakes) mistake("montages", "montage \"" + montage + "\": " + each.message);
		if (read.slot.empty() == false && std::find(graph->definedSlots.begin(), graph->definedSlots.end(), read.slot) == graph->definedSlots.end())
			mistake("montages", "montage \"" + montage + "\": " + graph->NoSlot(read.slot));
	}

	ReadVariables(file, *graph);
	Builder(*graph, file).Build();

	// Where a mistake is, for people.
	for (AnimMistake& each : graph->mistakes)
	{
		if (each.where.empty() == false) continue;
		std::string title;
		for (const auto& node : graph->nodes)
			if (node->place.id == each.node) title = AnimRegistry::Find(node->TypeName())->title;
		if (const auto value = graph->valueNodes.find(each.node); value != graph->valueNodes.end()) title = value->second;
		each.where = title.empty() ? each.node : title + " (" + each.node + ")" + (each.field.empty() ? "" : ", " + each.field);
	}

	return graph;
}

int AnimGraphAsset::FindMask(const std::string& mask) const
{
	for (size_t i = 0; i < masks.size(); ++i)
		if (masks[i].name == mask) return static_cast<int>(i);
	return -1;
}

int AnimGraphAsset::FindBlendSpace(const std::string& space) const
{
	for (size_t i = 0; i < blendSpaces.size(); ++i)
		if (blendSpaces[i]->name == space) return static_cast<int>(i);
	return -1;
}

std::string AnimGraphAsset::NoSlot(const std::string& slot) const
{
	return "the animation metadata has no slot \"" + slot + "\"" + DidYouMean(slot, definedSlots);
}

int AnimGraphAsset::FindMontage(std::string_view montage) const
{
	for (size_t i = 0; i < montages.size(); ++i)
		if (montages[i]->name == montage) return static_cast<int>(i);
	return -1;
}

std::vector<std::string> AnimGraphAsset::MontageNames() const
{
	std::vector<std::string> names;
	for (const auto& montage : montages) names.push_back(montage->name);
	return names;
}

std::vector<std::string> AnimGraphAsset::NotifyNames() const
{
	std::set<std::string> names;
	for (const AnimClip& clip : skeleton->clips)
		if (clip.marks) for (const AnimMark& mark : *clip.marks) names.insert(mark.name);
	for (const auto& montage : montages)
		for (const AnimMark& mark : montage->marks) names.insert(mark.name);
	for (const auto& node : nodes)
		if (const auto* machine = dynamic_cast<const StateMachineNode*>(node.get()))
		{
			for (const MachineState& state : machine->states) names.insert({ state.onEnter, state.onShown, state.onLeave });
			for (const MachineArrow& arrow : machine->arrows) names.insert(arrow.onTaken);
		}
	names.erase("");
	return { names.begin(), names.end() };
}

std::vector<std::string> AnimGraphAsset::NamesOf(ValueKind kind) const
{
	std::vector<std::string> names;
	if (kind == ValueKind::Mask) for (const AnimMask& mask : masks) names.push_back(mask.name);
	if (kind == ValueKind::BlendSpace) for (const auto& space : blendSpaces) names.push_back(space->name);
	if (kind == ValueKind::Clip) for (const AnimClip& clip : skeleton->clips) names.push_back(clip.name);
	return names;
}

const std::string& AnimGraphAsset::NameOf(ValueKind kind, int index) const
{
	static const std::string none;
	if (index < 0) return none;
	if (kind == ValueKind::Mask) return masks[index].name;
	if (kind == ValueKind::BlendSpace) return blendSpaces[index]->name;
	return skeleton->clips[index].name;
}

// ---------------------------------------------------------------------------------------------------------------------
// For the editor

namespace
{
	std::string LabelOf(const AnimField& field)
	{
		if (field.label.empty() == false) return field.label;

		// "whenTrue" reads as "When true".
		std::string label;
		for (char c : field.name)
		{
			if (std::isupper(static_cast<unsigned char>(c))) label += ' ', label += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			else label += c;
		}
		if (label.empty() == false) label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
		return label;
	}

	json DescribeType(const ValueType& type)
	{
		return NameOf(type);
	}

	json DescribeFields(const AnimOwner& owner, void* self)
	{
		json fields = json::array();
		for (const AnimField& field : owner.fields)
		{
			if (field.kind == FieldKind::State) continue;

			void* address = field.address(self);
			json out = { { "name", field.name }, { "label", LabelOf(field) }, { "doc", field.doc } };
			if (field.group.empty() == false) out["group"] = field.group;
			if (field.unit.empty() == false) out["unit"] = field.unit;
			if (field.hasRange) out["range"] = { field.range.from, field.range.to };
			if (field.inPanel) out["inPanel"] = true;
			if (field.showIfField.empty() == false) out["showIf"] = { field.showIfField, field.showIfEntry };

			switch (field.kind)
			{
			case FieldKind::Pose:
				out["kind"] = "pose";
				if (field.wantsAdditive) out["additive"] = true;
				break;
			case FieldKind::Pin: out["kind"] = "pin"; break;
			case FieldKind::Rule: out["kind"] = "rule"; break;
			default: out["kind"] = "setting"; break;
			}

			if (field.structure)
			{
				out["type"] = field.isList ? "list" : "struct";
				if (field.isList) field.resize(address, 1);
				out["fields"] = DescribeFields(*field.structure, field.isList ? field.at(address, 0) : address);
				if (field.isList) field.resize(address, 0);
			}
			else if (field.isRule)
			{
				out["type"] = NameOf(static_cast<RuleRef*>(address)->type);
				out["default"] = static_cast<RuleRef*>(address)->text;
			}
			else if (field.isTexts) out["type"] = "names";
			else if (field.isText)
			{
				out["type"] = "name";
				out["default"] = *static_cast<std::string*>(address);
			}
			else if (field.isBone) out["type"] = "bone";
			else if (field.set)
			{
				out["type"] = DescribeType(field.value);
				if (field.value.kind == ValueKind::Enum && field.value.of) out["entries"] = field.value.of->entries;
				const json start = ValueToJson(field.value, field.get(address), nullptr);
				if (start.is_null() == false && !(field.value.kind == ValueKind::Enum && field.value.of == nullptr)) out["default"] = start;
			}
			fields.push_back(out);
		}
		return fields;
	}
}

json DescribeAnimApi()
{
	RegisterAnimNodes();

	json nodes = json::array();
	for (const auto& [name, known] : AnimRegistry::Types())
	{
		const AnimNodeType& type = *AnimRegistry::Find(name);
		const std::unique_ptr<AnimNode> node = type.create();
		json fields = json::array();
		for (const AnimOwner* owner : type.owners)
			for (json& field : DescribeFields(*owner, owner->cast(node.get()))) fields.push_back(std::move(field));
		nodes.push_back({ { "type", TypeInFile(name) }, { "title", type.title }, { "category", type.category }, { "doc", type.doc }, { "fields", fields } });
	}

	for (const ValueNodeType& type : ValueNodeTypes())
	{
		json fields = json::array(), outs = json::array();
		for (const ValueNodePin& pin : type.pins)
		{
			json field = { { "name", pin.name }, { "label", pin.label }, { "doc", pin.doc }, { "type", pin.type }, { "kind", pin.setting ? "setting" : "pin" }, { "group", type.title } };
			if (pin.start.is_null() == false) field["default"] = pin.start;
			fields.push_back(field);
		}
		for (const ValueNodeOut& out : type.outs) outs.push_back({ { "name", out.name }, { "label", out.label }, { "type", out.type }, { "text", out.text } });
		nodes.push_back({ { "type", type.type }, { "title", type.title }, { "category", type.category }, { "doc", type.doc }, { "fields", fields }, { "outs", outs }, { "value", true } });
	}

	json functions = json::array();
	for (const ExpressionFunction& function : ExpressionFunctions())
		functions.push_back({ { "name", function.name }, { "use", function.use }, { "doc", function.doc }, { "inRules", function.inRules } });

	return { { "nodes", nodes }, { "functions", functions } };
}
