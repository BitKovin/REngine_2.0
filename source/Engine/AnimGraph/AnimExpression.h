#pragma once

#include <functional>
#include <string>
#include <vector>

#include "AnimVariable.h"

// The values of a graph that are worked out: "weapon == Held", "scared and speed < 1". One line of rscript, read by
// rscript's own parser. All of a graph's are kept together, and what is asked for twice is there once.

enum class AnimOp
{
	Constant, Variable,
	Not, Negate, And, Or, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
	Add, Subtract, Multiply, Divide, Remainder,
	Choose,          // a ? b : c
	ToFloat, Part,   // v.x
	Min, Max, Abs, Clamp, Lerp, Floor, Ceil, Round, Sqrt, Sin, Cos, Sign, Length, MakeVec2, MakeVec3,
	Playing, SlotWeight, TimeInState, TimeLeft, ClipEnds, TimeSince, StateWeight,
	Fired, InRange   // notifies
};

struct AnimExpression
{
	AnimOp op = AnimOp::Constant;
	ValueType type;
	int a = -1, b = -1, c = -1;    // what it is made of
	int index = 0;                 // of the variable, the slot, the state or the part
	int machine = -1;              // the node whose states it asks about
	AnimValue constant;
	std::string text;              // as a person would write it
};

struct AnimExpressions
{
	std::vector<AnimExpression> all;
	std::vector<std::string> names;        // of the notifies that are asked for

	int Add(AnimExpression&& expression);   // the number of an equal one if there is one

	// The parts of a rule: what stands between its "and", "or" and "not".
	void PartsOf(int expression, std::vector<int>& parts) const;
};

// Where a text stands: what it may ask.
struct ExpressionScope
{
	int machine = -1;                          // the node of the state machine
	int state = -1;                            // the state the rule leaves
	const std::vector<std::string>* states = nullptr;
	float blend = 0.0f;                        // of the transition, for ClipEnds()
};

struct ExpressionMistake
{
	std::string message;
	int from = 0, length = 0;                  // in the text
};

// A name that stands for another expression: an input of the function that the text is in.
struct ExpressionInput
{
	ValueType type;
	int expression = -1;                       // -1 = only its type counts
};

// Reads the texts of one graph. The lists of names are those the graph can choose from.
class ExpressionReader
{
public:

	ExpressionReader(AnimExpressions& into, const AnimVariables& variables) : out(into), variables(variables) {}

	// The number of a name, or -1. `names` gives all there are, for "did you mean".
	std::function<int(ValueKind kind, const std::string& name)> find;
	std::function<std::vector<std::string>(ValueKind kind)> names;
	std::function<std::vector<std::string>()> slots;
	std::function<std::vector<std::string>()> notifies;
	std::function<const ExpressionInput*(const std::string& name)> input;     // may be empty. It goes before a variable of the same name
	std::function<std::vector<std::string>()> inputs;

	// The number of the expression, or -1 with what is wrong. The result is of the type that was asked for.
	int Read(const std::string& text, const ValueType& type, const ExpressionScope& scope, ExpressionMistake& mistake);

private:

	AnimExpressions& out;
	const AnimVariables& variables;
};

// A name that expressions can use: letters, digits and _, and none of their own words.
bool IsPlainName(const std::string& name);

// "Did you mean "speed"?", or nothing when no name comes close.
std::string DidYouMean(const std::string& wrong, const std::vector<std::string>& names);

// What can be asked and calculated, for the list that is offered while typing.
struct ExpressionFunction { const char* name; const char* use; const char* doc; bool inRules; };
const std::vector<ExpressionFunction>& ExpressionFunctions();
