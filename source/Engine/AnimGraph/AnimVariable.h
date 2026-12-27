#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "AnimValue.h"

// The variables of a graph. They are made in the graph and belong to it; code sets them by name (AnimInstance::Set).
//
//   "variables": [
//       { "name": "speed", "type": "float", "default": 0, "unit": "m/s", "range": [0, 6], "doc": "How fast it moves" },
//       { "name": "weapon", "type": "enum", "entries": ["Holstered", "Held", "Aimed"], "default": "Holstered" }
//   ]
//
// Types: bool, int, float, vec2, vec3, enum, clip, blend space.
struct AnimVariable
{
	std::string name;
	std::string doc;
	std::string unit;
	bool hasRange = false;
	glm::vec2 range = glm::vec2(0.0f, 1.0f);   // the slider of the editor; code may set more
	ValueType type;
	AnimValue start;
};

struct AnimVariables
{
	std::vector<AnimVariable> all;
	std::vector<std::shared_ptr<const AnimEnum>> enums;   // what the types of `all` point at

	int Find(std::string_view name) const;                // -1 = there is none
	std::vector<std::string> Names() const;
};

ValueKind VariableKind(const std::string& type);   // None when a variable cannot be of that type
