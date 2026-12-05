// Script names of the engine's value types, for RsApi.h. Include it before a class that registers methods taking these types.
#pragma once
#include "RsApi.h"
#include "../glm.h"

namespace rs {
template <> struct TypeName<glm::vec3> { static std::string Get() { return "vec3"; } };
template <> struct TypeName<glm::vec2> { static std::string Get() { return "vec2"; } };
// vec3 travels as three float slots
template <> struct Marshal<glm::vec3> {
    static constexpr bool ok = true;
    static constexpr int Slots = 3;
    static glm::vec3 Read(const uint64_t*& p) { glm::vec3 v(FromSlot<float>(p[0]), FromSlot<float>(p[1]), FromSlot<float>(p[2])); p += 3; return v; }
};
template <> struct TypeName<glm::quat> { static std::string Get() { return "quat"; } };
}
