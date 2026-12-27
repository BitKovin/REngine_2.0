#include "AnimExpression.h"
#include "Notifies.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#define RSCRIPT_INTERNAL
#include <rscript.h>

namespace rs = rscript::detail;

namespace
{
	// ------------------------------------------------------------------------------------------------------------------
	// Names

	std::string Lower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	int EditDistance(const std::string& a, const std::string& b)
	{
		std::vector<int> row(b.size() + 1);
		for (size_t j = 0; j <= b.size(); ++j) row[j] = static_cast<int>(j);

		for (size_t i = 1; i <= a.size(); ++i)
		{
			int corner = row[0];
			row[0] = static_cast<int>(i);
			for (size_t j = 1; j <= b.size(); ++j)
			{
				const int next = std::min({ row[j] + 1, row[j - 1] + 1, corner + (a[i - 1] == b[j - 1] ? 0 : 1) });
				corner = row[j];
				row[j] = next;
			}
		}
		return row[b.size()];
	}

	// The words of an expression as the parser knows them. Every one keeps its length, so that places in the text stay.
	std::string WithSigns(const std::string& text)
	{
		std::string result = text;
		char quote = 0;

		for (size_t i = 0; i < text.size();)
		{
			if (quote)
			{
				if (text[i] == quote) quote = 0;
				++i;
				continue;
			}
			if (text[i] == '"' || text[i] == '\'')
			{
				quote = text[i++];
				continue;
			}

			size_t end = i;
			while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_')) ++end;
			if (end == i)
			{
				++i;
				continue;
			}

			const std::string word = text.substr(i, end - i);
			if (word == "and") result.replace(i, 3, "&& ");
			else if (word == "or") result.replace(i, 2, "||");
			else if (word == "not") result.replace(i, 3, "!  ");
			i = end;
		}
		return result;
	}

	std::string NumberText(float value)
	{
		char text[32];
		std::snprintf(text, sizeof(text), "%g", value);
		return text;
	}

	struct Function
	{
		const char* name;
		AnimOp op;
		int arguments;
		ValueKind argument;   // Vec3 = any vector
		ValueKind result;
	};

	const Function MathFunctions[] = {
		{ "Min", AnimOp::Min, 2, ValueKind::Float, ValueKind::Float },
		{ "Max", AnimOp::Max, 2, ValueKind::Float, ValueKind::Float },
		{ "Abs", AnimOp::Abs, 1, ValueKind::Float, ValueKind::Float },
		{ "Clamp", AnimOp::Clamp, 3, ValueKind::Float, ValueKind::Float },
		{ "Lerp", AnimOp::Lerp, 3, ValueKind::Float, ValueKind::Float },
		{ "Floor", AnimOp::Floor, 1, ValueKind::Float, ValueKind::Float },
		{ "Ceil", AnimOp::Ceil, 1, ValueKind::Float, ValueKind::Float },
		{ "Round", AnimOp::Round, 1, ValueKind::Float, ValueKind::Float },
		{ "Sqrt", AnimOp::Sqrt, 1, ValueKind::Float, ValueKind::Float },
		{ "Sin", AnimOp::Sin, 1, ValueKind::Float, ValueKind::Float },
		{ "Cos", AnimOp::Cos, 1, ValueKind::Float, ValueKind::Float },
		{ "Sign", AnimOp::Sign, 1, ValueKind::Float, ValueKind::Float },
		{ "Length", AnimOp::Length, 1, ValueKind::Vec3, ValueKind::Float },
		{ "Vec2", AnimOp::MakeVec2, 2, ValueKind::Float, ValueKind::Vec2 },
		{ "Vec3", AnimOp::MakeVec3, 3, ValueKind::Float, ValueKind::Vec3 },
	};

	enum class About { Nothing, Slot, State, Notify };

	struct Question
	{
		const char* name;
		AnimOp op;
		About about;                  // it takes the name of one
		ValueKind result;
	};

	const Question Questions[] = {
		{ "Playing", AnimOp::Playing, About::Slot, ValueKind::Bool },
		{ "SlotWeight", AnimOp::SlotWeight, About::Slot, ValueKind::Float },
		{ "TimeInState", AnimOp::TimeInState, About::Nothing, ValueKind::Float },
		{ "TimeLeft", AnimOp::TimeLeft, About::Nothing, ValueKind::Float },
		{ "ClipEnds", AnimOp::ClipEnds, About::Nothing, ValueKind::Bool },
		{ "TimeSince", AnimOp::TimeSince, About::State, ValueKind::Float },
		{ "StateWeight", AnimOp::StateWeight, About::State, ValueKind::Float },
		{ "Fired", AnimOp::Fired, About::Notify, ValueKind::Bool },
		{ "InRange", AnimOp::InRange, About::Notify, ValueKind::Bool },
	};

	// ------------------------------------------------------------------------------------------------------------------

	struct Wrong
	{
		std::string message;
		int from, length;
	};

	// "7 / 2.0" is not "7 / 2".
	std::string RealText(float value)
	{
		const std::string text = NumberText(value);
		return text.find_first_of(".en") == std::string::npos ? text + ".0" : text;
	}

	struct Writer
	{
		AnimExpressions& out;
		const AnimVariables& variables;
		const ExpressionScope& scope;
		const ExpressionReader& reader;

		[[noreturn]] static void Fail(const rs::Expr& at, const std::string& message, size_t length = 1)
		{
			throw Wrong{ message, static_cast<int>(at.loc.offset), static_cast<int>(std::max<size_t>(1, length)) };
		}

		const AnimExpression& Get(int index) const { return out.all[index]; }

		int Constant(const ValueType& type, const AnimValue& value, const std::string& text)
		{
			AnimExpression result;
			result.type = type;
			result.constant = value;
			result.text = text;
			return out.Add(std::move(result));
		}

		int Make(AnimOp op, ValueKind kind, const std::string& text, int a = -1, int b = -1, int c = -1, int index = 0)
		{
			AnimExpression result;
			result.op = op;
			result.type.kind = kind;
			result.text = text;
			result.a = a;
			result.b = b;
			result.c = c;
			result.index = index;
			return out.Add(std::move(result));
		}

		// What a part does. A whole number that is taken as a real one is still what it was in the text.
		AnimOp OpOf(int part) const { return Get(part).op == AnimOp::ToFloat ? OpOf(Get(part).a) : Get(part).op; }

		// Brackets where the text would mean something else without them.
		std::string Inside(int part) const
		{
			switch (OpOf(part))
			{
			case AnimOp::And: case AnimOp::Or: case AnimOp::Choose:
			case AnimOp::Equal: case AnimOp::NotEqual: case AnimOp::Less: case AnimOp::LessEqual: case AnimOp::Greater: case AnimOp::GreaterEqual:
			case AnimOp::Add: case AnimOp::Subtract: case AnimOp::Multiply: case AnimOp::Divide: case AnimOp::Remainder:
				return "(" + Get(part).text + ")";
			default:
				return Get(part).text;
			}
		}

		// The enum, clip or other choice a side of a comparison is about, before the other side is read.
		ValueType Guess(const rs::Expr& e) const
		{
			if (e.kind == rs::EK::Ident)
			{
				if (const ExpressionInput* input = reader.input ? reader.input(e.name) : nullptr) return input->type;
				const int variable = variables.Find(e.name);
				return variable >= 0 ? variables.all[variable].type : ValueType{};
			}
			if (e.kind == rs::EK::Ternary)
			{
				const ValueType first = Guess(*e.b);
				return first.kind != ValueKind::None ? first : Guess(*e.c);
			}
			return {};
		}

		// The value as another type, or a mistake.
		int As(int value, const ValueType& type, const rs::Expr& at)
		{
			const ValueType have = Get(value).type;
			if (type.kind == ValueKind::None || have == type) return value;
			if (type.kind == ValueKind::Enum && type.of == nullptr && have.kind == ValueKind::Enum) return value;

			// A yes or no is 0 or 1 where a number is asked for.
			if (type.kind == ValueKind::Float && (have.kind == ValueKind::Int || have.kind == ValueKind::Bool))
			{
				if (Get(value).op == AnimOp::Constant)
				{
					const std::string text = Get(value).text;
					return Constant(type, AnimValue::Of(static_cast<float>(Get(value).constant.number)), text);
				}
				const std::string text = Get(value).text;
				return Make(AnimOp::ToFloat, ValueKind::Float, text, value);
			}

			const std::string text = Get(value).text;
			Fail(at, "\"" + text + "\" is " + NameOf(have) + ", this needs " + NameOf(type), text.size());
		}

		std::vector<std::string> KnownNames(const ValueType& wanted) const
		{
			std::vector<std::string> names = variables.Names();
			if (reader.inputs) for (const std::string& name : reader.inputs()) names.push_back(name);
			if (wanted.kind == ValueKind::Enum && wanted.of) names.insert(names.end(), wanted.of->entries.begin(), wanted.of->entries.end());
			if (wanted.kind == ValueKind::Clip || wanted.kind == ValueKind::BlendSpace || wanted.kind == ValueKind::Mask)
				names = reader.names(wanted.kind);
			return names;
		}

		int Name(const rs::Expr& e, const ValueType& wanted)
		{
			// A choice by name goes first: "scared" is a clip where a clip is asked for and the variable elsewhere.
			if (wanted.kind == ValueKind::Enum && wanted.of)
				if (const int entry = wanted.of->Find(e.name); entry >= 0) return Constant(wanted, AnimValue::Of(entry), e.name);
			if (wanted.kind == ValueKind::Clip || wanted.kind == ValueKind::BlendSpace || wanted.kind == ValueKind::Mask)
				if (const int found = reader.find(wanted.kind, e.name); found >= 0) return Constant(wanted, AnimValue::Of(found), e.name);

			if (const ExpressionInput* input = reader.input ? reader.input(e.name) : nullptr)
			{
				if (input->expression >= 0) return input->expression;
				AnimExpression typed;
				typed.op = AnimOp::Variable;
				typed.type = input->type;
				typed.index = -1;
				typed.text = e.name;
				return out.Add(std::move(typed));
			}

			const int variable = variables.Find(e.name);
			if (variable < 0)
			{
				const std::string what = wanted.kind == ValueKind::Clip || wanted.kind == ValueKind::BlendSpace || wanted.kind == ValueKind::Mask ? "no " + NameOf(wanted) + " \"" : "no \"";
				Fail(e, what + e.name + "\"" + DidYouMean(e.name, KnownNames(wanted)), e.name.size());
			}

			AnimExpression result;
			result.op = AnimOp::Variable;
			result.type = variables.all[variable].type;
			result.index = variable;
			result.text = e.name;
			return out.Add(std::move(result));
		}

		int Compare(const rs::Expr& e, AnimOp op, const char* sign)
		{
			ValueType guess = Guess(*e.a);
			if (guess.kind == ValueKind::None) guess = Guess(*e.b);
			if (guess.IsNumber() || guess.kind == ValueKind::Bool) guess = {};

			int a = Read(*e.a, guess);
			int b = Read(*e.b, guess);
			const ValueType left = Get(a).type, right = Get(b).type;
			const bool order = op != AnimOp::Equal && op != AnimOp::NotEqual;

			if (left.IsNumber() && right.IsNumber())
			{
				if (left.kind != right.kind)
				{
					a = As(a, { ValueKind::Float }, *e.a);
					b = As(b, { ValueKind::Float }, *e.b);
				}
			}
			else if (!(left == right))
				Fail(e, "cannot compare " + NameOf(left) + " with " + NameOf(right), 2);
			else if (order)
				Fail(e, std::string("\"") + sign + "\" is for numbers, not for " + NameOf(left), 2);

			return Make(op, ValueKind::Bool, Inside(a) + " " + sign + " " + Inside(b), a, b);
		}

		int Math(const rs::Expr& e, AnimOp op, const char* sign)
		{
			int a = Read(*e.a, {});
			int b = Read(*e.b, {});
			ValueType left = Get(a).type, right = Get(b).type;
			const auto isVector = [](const ValueType& type) { return type.kind == ValueKind::Vec2 || type.kind == ValueKind::Vec3; };

			if (left.IsNumber() == false && isVector(left) == false) Fail(*e.a, std::string("\"") + sign + "\" is for numbers, not for " + NameOf(left), Get(a).text.size());
			if (right.IsNumber() == false && isVector(right) == false) Fail(*e.b, std::string("\"") + sign + "\" is for numbers, not for " + NameOf(right), Get(b).text.size());

			ValueKind result = ValueKind::Float;
			if (left.kind == ValueKind::Int && right.kind == ValueKind::Int) result = ValueKind::Int;
			else if (isVector(left) || isVector(right))
			{
				const bool scaled = op == AnimOp::Multiply || op == AnimOp::Divide;
				if (op == AnimOp::Remainder || (!(left == right) && (scaled == false || (isVector(left) && isVector(right)) || (op == AnimOp::Divide && isVector(right)))))
					Fail(e, std::string("\"") + sign + "\" does not fit " + NameOf(left) + " and " + NameOf(right));
				result = isVector(left) ? left.kind : right.kind;
				if (left.kind == ValueKind::Int) a = As(a, { ValueKind::Float }, *e.a);
				if (right.kind == ValueKind::Int) b = As(b, { ValueKind::Float }, *e.b);
			}
			else
			{
				a = As(a, { ValueKind::Float }, *e.a);
				b = As(b, { ValueKind::Float }, *e.b);
			}

			const auto written = [&](int part, bool second)
			{
				const AnimOp inner = OpOf(part);
				const bool sum = inner == AnimOp::Add || inner == AnimOp::Subtract;
				const bool product = inner == AnimOp::Multiply || inner == AnimOp::Divide || inner == AnimOp::Remainder;
				if ((sum || product) && second == false && (op == AnimOp::Add || op == AnimOp::Subtract || product)) return Get(part).text;
				if (product && (op == AnimOp::Add || op == AnimOp::Subtract)) return Get(part).text;
				return Inside(part);
			};
			return Make(op, result, written(a, false) + " " + sign + " " + written(b, true), a, b);
		}

		int Call(const rs::Expr& e)
		{
			const std::string name = e.a && e.name.empty() ? e.a->name : e.name;

			for (const Function& function : MathFunctions)
			{
				if (name != function.name) continue;
				if (static_cast<int>(e.args.size()) != function.arguments)
					Fail(e, name + " takes " + std::to_string(function.arguments) + (function.arguments == 1 ? " value" : " values"), name.size());

				int parts[3] = { -1, -1, -1 };
				std::string text = name + "(";
				for (int i = 0; i < function.arguments; ++i)
				{
					parts[i] = Read(*e.args[i], {});
					const ValueKind have = Get(parts[i]).type.kind;
					if (function.argument != ValueKind::Vec3) parts[i] = As(parts[i], { function.argument }, *e.args[i]);
					else if (have != ValueKind::Vec2 && have != ValueKind::Vec3) Fail(*e.args[i], name + " is for vectors, not for " + NameOf(Get(parts[i]).type), Get(parts[i]).text.size());
					text += (i ? ", " : "") + Get(parts[i]).text;
				}
				return Make(function.op, function.result, text + ")", parts[0], parts[1], parts[2]);
			}

			for (const Question& question : Questions)
			{
				if (name != question.name) continue;

				AnimExpression result;
				result.op = question.op;
				result.type.kind = question.result;
				result.text = name + "()";

				const bool named = question.about != About::Nothing;
				const char* const what = question.about == About::Slot ? "slot" : question.about == About::State ? "state" : "notify";
				if (e.args.size() != (named ? 1u : 0u) || (named && e.args[0]->kind != rs::EK::StringLit))
					Fail(e, named ? name + " takes the name of a " + what + ": " + name + "(\"...\")" : name + " takes nothing: " + name + "()", name.size());

				if (question.about == About::Notify)
				{
					const std::vector<std::string> known = reader.notifies();
					const std::string& asked = e.args[0]->str;
					if (std::none_of(known.begin(), known.end(), [&](const std::string& each) { return each == asked || OtherSideOf(each) == asked; }))
						Fail(*e.args[0], "no clip, montage or state sends \"" + asked + "\"" + DidYouMean(asked, known), asked.size() + 2);
					result.index = static_cast<int>(std::find(out.names.begin(), out.names.end(), asked) - out.names.begin());
					if (result.index == static_cast<int>(out.names.size())) out.names.push_back(asked);
				}
				else if (question.about == About::Slot)
				{
					const std::vector<std::string> slots = reader.slots();
					const auto found = std::find(slots.begin(), slots.end(), e.args[0]->str);
					if (found == slots.end()) Fail(*e.args[0], "no slot \"" + e.args[0]->str + "\"" + DidYouMean(e.args[0]->str, slots), e.args[0]->str.size() + 2);
					result.index = static_cast<int>(found - slots.begin());
				}
				else
				{
					if (scope.machine < 0 || scope.states == nullptr) Fail(e, name + " is for the rules of a state machine", name.size());
					result.machine = scope.machine;
					result.index = scope.state;
					if (question.about == About::State)
					{
						const auto found = std::find(scope.states->begin(), scope.states->end(), e.args[0]->str);
						if (found == scope.states->end()) Fail(*e.args[0], "no state \"" + e.args[0]->str + "\"" + DidYouMean(e.args[0]->str, *scope.states), e.args[0]->str.size() + 2);
						result.index = static_cast<int>(found - scope.states->begin());
					}
				}

				if (named) result.text = name + "(\"" + e.args[0]->str + "\")";
				if (question.op == AnimOp::ClipEnds) result.constant = AnimValue::Of(scope.blend);
				return out.Add(std::move(result));
			}

			std::vector<std::string> names;
			for (const ExpressionFunction& function : ExpressionFunctions()) names.push_back(function.name);
			Fail(e, "no \"" + name + "()\"" + DidYouMean(name, names), name.size());
		}

		int Read(const rs::Expr& e, const ValueType& wanted)
		{
			switch (e.kind)
			{
			case rs::EK::BoolLit:
				return Constant({ ValueKind::Bool }, AnimValue::Of(e.bval), e.bval ? "true" : "false");

			case rs::EK::IntLit:
				return Constant({ ValueKind::Int }, AnimValue::Of(static_cast<int>(e.ival)), std::to_string(e.ival));

			case rs::EK::FloatLit:
				return Constant({ ValueKind::Float }, AnimValue::Of(static_cast<float>(e.fval)), RealText(static_cast<float>(e.fval)));

			case rs::EK::Ident:
				return Name(e, wanted);

			case rs::EK::Unary:
				if (e.op == rs::Tok::Bang)
				{
					const int a = As(Read(*e.a, {}), { ValueKind::Bool }, *e.a);
					return Make(AnimOp::Not, ValueKind::Bool, "not " + Inside(a), a);
				}
				if (e.op == rs::Tok::Minus)
				{
					const int a = Read(*e.a, {});
					const ValueType type = Get(a).type;
					if (type.IsNumber() == false && type.kind != ValueKind::Vec2 && type.kind != ValueKind::Vec3) Fail(*e.a, "\"-\" is for numbers, not for " + NameOf(type));
					if (Get(a).op == AnimOp::Constant)
					{
						AnimValue value = Get(a).constant;
						value.vector = -value.vector;
						value.number = -value.number;
						const std::string text = "-" + Get(a).text;
						return Constant(type, value, text);
					}
					return Make(AnimOp::Negate, type.kind, "-" + Inside(a), a);
				}
				if (e.op == rs::Tok::Plus) return Read(*e.a, wanted);
				break;

			case rs::EK::Binary:
				switch (e.op)
				{
				case rs::Tok::AndAnd:
				case rs::Tok::OrOr:
				{
					const bool both = e.op == rs::Tok::AndAnd;
					const int a = As(Read(*e.a, {}), { ValueKind::Bool }, *e.a);
					const int b = As(Read(*e.b, {}), { ValueKind::Bool }, *e.b);
					const auto written = [&](int part)
					{
						const AnimOp inner = OpOf(part);
						const bool other = inner == (both ? AnimOp::Or : AnimOp::And) || inner == AnimOp::Choose;
						return other ? "(" + Get(part).text + ")" : Get(part).text;
					};
					return Make(both ? AnimOp::And : AnimOp::Or, ValueKind::Bool, written(a) + (both ? " and " : " or ") + written(b), a, b);
				}
				case rs::Tok::EqEq: return Compare(e, AnimOp::Equal, "==");
				case rs::Tok::NotEq: return Compare(e, AnimOp::NotEqual, "!=");
				case rs::Tok::Less: return Compare(e, AnimOp::Less, "<");
				case rs::Tok::LessEq: return Compare(e, AnimOp::LessEqual, "<=");
				case rs::Tok::Greater: return Compare(e, AnimOp::Greater, ">");
				case rs::Tok::GreaterEq: return Compare(e, AnimOp::GreaterEqual, ">=");
				case rs::Tok::Plus: return Math(e, AnimOp::Add, "+");
				case rs::Tok::Minus: return Math(e, AnimOp::Subtract, "-");
				case rs::Tok::Star: return Math(e, AnimOp::Multiply, "*");
				case rs::Tok::Slash: return Math(e, AnimOp::Divide, "/");
				case rs::Tok::Percent: return Math(e, AnimOp::Remainder, "%");
				default: break;
				}
				break;

			case rs::EK::Ternary:
			{
				const int a = As(Read(*e.a, {}), { ValueKind::Bool }, *e.a);
				int b = Read(*e.b, wanted);
				int c = Read(*e.c, wanted);
				if (!(Get(b).type == Get(c).type))
				{
					if (Get(b).type.IsNumber() == false || Get(c).type.IsNumber() == false)
						Fail(*e.c, "both sides of \":\" must be the same: " + NameOf(Get(b).type) + " and " + NameOf(Get(c).type), Get(c).text.size());
					b = As(b, { ValueKind::Float }, *e.b);
					c = As(c, { ValueKind::Float }, *e.c);
				}

				AnimExpression result;
				result.op = AnimOp::Choose;
				result.type = Get(b).type;
				result.text = Get(a).text + " ? " + Get(b).text + " : " + Get(c).text;
				result.a = a;
				result.b = b;
				result.c = c;
				return out.Add(std::move(result));
			}

			case rs::EK::Member:
			{
				const int a = Read(*e.a, {});
				const ValueKind kind = Get(a).type.kind;
				const int count = kind == ValueKind::Vec2 ? 2 : kind == ValueKind::Vec3 ? 3 : 0;
				const int part = e.name == "x" ? 0 : e.name == "y" ? 1 : e.name == "z" ? 2 : 3;
				if (part >= count) Fail(e, NameOf(Get(a).type) + " has no \"" + e.name + "\"", e.name.size());
				return Make(AnimOp::Part, ValueKind::Float, Inside(a) + "." + e.name, a, -1, -1, part);
			}

			case rs::EK::Call:
				return Call(e);

			case rs::EK::StringLit:
				Fail(e, "names stand without quotes here: " + e.str, e.str.size() + 2);

			case rs::EK::Assign:
				Fail(e, "a value cannot be set here; to compare, write ==");

			default:
				break;
			}

			Fail(e, "this cannot stand here");
		}
	};
}

// ---------------------------------------------------------------------------------------------------------------------

std::string DidYouMean(const std::string& wrong, const std::vector<std::string>& names)
{
	const std::string low = Lower(wrong);
	std::string best;
	int bestDistance = std::max(1, static_cast<int>(wrong.size()) / 3) + 1;

	for (const std::string& name : names)
	{
		const std::string other = Lower(name);
		int distance = EditDistance(low, other);
		if (low.size() >= 3 && (other.rfind(low, 0) == 0 || low.rfind(other, 0) == 0)) distance = std::min(distance, 1);
		if (distance < bestDistance)
		{
			best = name;
			bestDistance = distance;
		}
	}

	return best.empty() ? "" : ". Did you mean \"" + best + "\"?";
}

const std::vector<ExpressionFunction>& ExpressionFunctions()
{
	static const std::vector<ExpressionFunction> all = {
		{ "ClipEnds", "ClipEnds()", "One blend before the state's clip is over", true },
		{ "TimeInState", "TimeInState()", "Seconds since the state began", true },
		{ "TimeLeft", "TimeLeft()", "Seconds until the state's clip is over", true },
		{ "TimeSince", "TimeSince(\"\")", "Seconds since a state was left", true },
		{ "StateWeight", "StateWeight(\"\")", "How far a state is blended in, 0 to 1", true },
		{ "Playing", "Playing(\"\")", "Something plays in that slot", false },
		{ "SlotWeight", "SlotWeight(\"\")", "How far that slot covers what is below it, 0 to 1", false },
		{ "Fired", "Fired(\"\")", "That notify came in the last frame, or its range began", false },
		{ "InRange", "InRange(\"\")", "A range of that name is open", false },
		{ "Min", "Min(a, b)", "The smaller one", false },
		{ "Max", "Max(a, b)", "The larger one", false },
		{ "Abs", "Abs(a)", "Without its sign", false },
		{ "Clamp", "Clamp(a, from, to)", "Kept between two values", false },
		{ "Lerp", "Lerp(a, b, share)", "Between two values", false },
		{ "Floor", "Floor(a)", "Rounded down", false },
		{ "Ceil", "Ceil(a)", "Rounded up", false },
		{ "Round", "Round(a)", "To the nearest whole number", false },
		{ "Sqrt", "Sqrt(a)", "Square root", false },
		{ "Sin", "Sin(a)", "Of an angle in radians", false },
		{ "Cos", "Cos(a)", "Of an angle in radians", false },
		{ "Sign", "Sign(a)", "-1, 0 or 1", false },
		{ "Length", "Length(v)", "Of a vector", false },
		{ "Vec2", "Vec2(x, y)", "Two numbers as one value", false },
		{ "Vec3", "Vec3(x, y, z)", "Three numbers as one value", false },
	};
	return all;
}

int AnimExpressions::Add(AnimExpression&& expression)
{
	for (size_t i = 0; i < all.size(); ++i)
	{
		const AnimExpression& other = all[i];
		if (other.op == expression.op && other.type == expression.type && other.a == expression.a && other.b == expression.b && other.c == expression.c
			&& other.index == expression.index && other.machine == expression.machine && other.constant == expression.constant && other.text == expression.text)
			return static_cast<int>(i);
	}
	all.push_back(std::move(expression));
	return static_cast<int>(all.size()) - 1;
}

void AnimExpressions::PartsOf(int expression, std::vector<int>& parts) const
{
	const AnimExpression& at = all[expression];
	if (at.op == AnimOp::And || at.op == AnimOp::Or)
	{
		PartsOf(at.a, parts);
		PartsOf(at.b, parts);
	}
	else if (at.op == AnimOp::Not)
		PartsOf(at.a, parts);
	else if (at.op != AnimOp::Constant && std::find(parts.begin(), parts.end(), expression) == parts.end())
		parts.push_back(expression);
}

bool IsPlainName(const std::string& name)
{
	for (const char c : name)
		if (std::isalnum(static_cast<unsigned char>(c)) == false && c != '_') return false;
	for (const ExpressionFunction& function : ExpressionFunctions())
		if (name == function.name) return false;

	rs::DiagSink sink;
	sink.AddFile("name");
	const rs::ExprP parsed = name.empty() ? nullptr : rs::ParseExpressionText(WithSigns(name), sink);
	return parsed && sink.HasErrors() == false && parsed->kind == rs::EK::Ident && parsed->name == name;
}

int ExpressionReader::Read(const std::string& text, const ValueType& type, const ExpressionScope& scope, ExpressionMistake& mistake)
{
	if (text.find_first_not_of(" \t") == std::string::npos)
	{
		mistake = { "nothing is written here", 0, 0 };
		return -1;
	}

	rs::DiagSink sink;
	sink.AddFile("expression");
	const rs::ExprP parsed = rs::ParseExpressionText(WithSigns(text), sink);

	if (parsed == nullptr || sink.HasErrors())
	{
		mistake = { "this is not finished", 0, static_cast<int>(text.size()) };
		if (sink.diags.empty() == false)
		{
			// The parser counts from one and speaks of its own signs.
			const int at = std::clamp(static_cast<int>(sink.diags[0].column) - 1, 0, static_cast<int>(text.size()));
			mistake = at >= static_cast<int>(text.size()) ? ExpressionMistake{ "something is missing at the end", std::max(0, at - 1), 1 }
				: ExpressionMistake{ "\"" + text.substr(at, 1) + "\" does not fit here", at, 1 };
		}
		return -1;
	}

	const size_t before = out.all.size();
	try
	{
		Writer writer{ out, variables, scope, *this };
		return writer.As(writer.Read(*parsed, type), type, *parsed);
	}
	catch (const Wrong& wrong)
	{
		out.all.resize(before);
		mistake = { wrong.message, std::min(wrong.from, static_cast<int>(text.size())), wrong.length };
		return -1;
	}
}
