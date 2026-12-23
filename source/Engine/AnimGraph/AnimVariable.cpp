#include "AnimVariable.h"

int AnimVariables::Find(std::string_view name) const
{
	for (size_t i = 0; i < all.size(); ++i)
		if (all[i].name == name) return static_cast<int>(i);
	return -1;
}

std::vector<std::string> AnimVariables::Names() const
{
	std::vector<std::string> names;
	for (const AnimVariable& each : all) names.push_back(each.name);
	return names;
}

ValueKind VariableKind(const std::string& type)
{
	for (const ValueKind kind : { ValueKind::Bool, ValueKind::Int, ValueKind::Float, ValueKind::Vec2, ValueKind::Vec3, ValueKind::Enum, ValueKind::Clip, ValueKind::BlendSpace })
		if (NameOf(ValueType{ kind }) == type) return kind;
	return ValueKind::None;
}
