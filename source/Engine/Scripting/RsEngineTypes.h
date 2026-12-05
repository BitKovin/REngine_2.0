// Script names of the engine's value types, for RsApi.h. Include it before a class that registers methods taking these types.
#pragma once
#include "RsApi.h"
#include "../glm.h"

namespace rs {
template <> struct TypeName<glm::vec3> { static std::string Get() { return "vec3"; } };
template <> struct TypeName<glm::vec2> { static std::string Get() { return "vec2"; } };
template <> struct TypeName<glm::quat> { static std::string Get() { return "quat"; } };
}
