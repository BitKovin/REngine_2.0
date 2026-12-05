// Script names of the engine's value types, for RsApi.h. Include it before a class that registers methods taking these types.
#pragma once
#include "RsApi.h"
#include "../glm.h"

class Entity;
namespace rs {
// Entities cross the script boundary as handles (ScriptHost.cpp defines these).
uint64_t EntityToHandle(const Entity* e);
Entity* HandleToEntity(uint64_t handle);
template <> struct TypeName<glm::vec3> { static std::string Get() { return "vec3"; } };
template <> struct TypeName<glm::vec2> { static std::string Get() { return "vec2"; } };
// vec3 travels as three float slots
template <> struct Marshal<glm::vec3> {
    static constexpr bool ok = true;
    static constexpr int Slots = 3;
    static glm::vec3 Read(const uint64_t*& p) { glm::vec3 v(FromSlot<float>(p[0]), FromSlot<float>(p[1]), FromSlot<float>(p[2])); p += 3; return v; }
    static void Write(uint64_t*& p, const glm::vec3& v) { *p++ = ToSlot<float>(v.x); *p++ = ToSlot<float>(v.y); *p++ = ToSlot<float>(v.z); }
};
template <> struct TypeName<glm::quat> { static std::string Get() { return "quat"; } };
// A pointer to an RS_CLASS class is an entity handle (three slots would be wasteful: one).
template <class T> struct Marshal<T*, std::enable_if_t<HasClassName<T>::value>> {
    static constexpr bool ok = true;
    static constexpr int Slots = 1;
    static T* Read(const uint64_t*& p) { return static_cast<T*>(HandleToEntity(*p++)); }
    static void Write(uint64_t*& p, const T* v) { *p++ = EntityToHandle(v); }
};
}
