#pragma once

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "../glm.h"

// The values that go through an anim graph beside the poses: what a pin takes, a variable holds, an expression gives.

// An enum by its names. Declared together with the enum itself:
//
//   ANIM_ENUM(WeaponPose, Holstered, Held, Ready, Aimed, Sword);
//
// It is a drop-down in the editor and can be compared by name in expressions: weapon == Held
struct AnimEnum
{
	std::string name;
	std::vector<std::string> entries;

	int Find(std::string_view entry) const;   // -1 = there is none
};

AnimEnum MakeAnimEnum(const char* name, const char* entries);

#define ANIM_ENUM(Name, ...) \
	enum class Name { __VA_ARGS__ }; \
	inline const AnimEnum& AnimEnumOf(Name) { static const AnimEnum e = MakeAnimEnum(#Name, #__VA_ARGS__); return e; }

enum class ValueKind { None, Bool, Int, Float, Vec2, Vec3, Enum, Clip, BlendSpace, Mask };

struct ValueType
{
	ValueKind kind = ValueKind::None;
	const AnimEnum* of = nullptr;   // the enum; null = any enum fits

	bool IsNumber() const { return kind == ValueKind::Int || kind == ValueKind::Float; }
	bool operator==(const ValueType& other) const { return kind == other.kind && (of == other.of || (of && other.of && of->entries == other.of->entries)); }
};

std::string NameOf(const ValueType& type);   // "float", "WeaponPose", "clip"

// Bool, int, enum and everything that is chosen by name are the whole number; the rest is in the vector.
struct AnimValue
{
	glm::vec3 vector = glm::vec3(0.0f);
	int number = 0;

	float AsFloat() const { return vector.x; }
	bool AsBool() const { return number != 0; }

	static AnimValue Of(bool value) { return { glm::vec3(0.0f), value ? 1 : 0 }; }
	static AnimValue Of(int value) { return { glm::vec3(0.0f), value }; }
	static AnimValue Of(float value) { return { glm::vec3(value, 0.0f, 0.0f), 0 }; }
	static AnimValue Of(const glm::vec2& value) { return { glm::vec3(value, 0.0f), 0 }; }
	static AnimValue Of(const glm::vec3& value) { return { value, 0 }; }

	bool operator==(const AnimValue& other) const { return vector == other.vector && number == other.number; }
};

// What a pin holds that takes a clip, a blend space, a mask or an entry of any enum. -1 = nothing.
struct ClipRef { int index = -1; };
struct BlendSpaceRef { int index = -1; };
struct MaskRef { int index = -1; };
struct AnyEnum { int entry = 0; };

// How a C++ type is a value: Type() and the two ways.
template<class T, class = void> struct ValueOf { static constexpr bool Known = false; };

#define ANIM_VALUE_OF_(CppType, Kind) \
	template<> struct ValueOf<CppType> { static constexpr bool Known = true; static ValueType Type() { return { ValueKind::Kind }; } \
		static void Set(CppType& to, const AnimValue& value); static AnimValue Get(const CppType& from); };

ANIM_VALUE_OF_(bool, Bool)
ANIM_VALUE_OF_(int, Int)
ANIM_VALUE_OF_(float, Float)
ANIM_VALUE_OF_(glm::vec2, Vec2)
ANIM_VALUE_OF_(glm::vec3, Vec3)
ANIM_VALUE_OF_(ClipRef, Clip)
ANIM_VALUE_OF_(BlendSpaceRef, BlendSpace)
ANIM_VALUE_OF_(MaskRef, Mask)
ANIM_VALUE_OF_(AnyEnum, Enum)

inline void ValueOf<bool>::Set(bool& to, const AnimValue& value) { to = value.number != 0; }
inline AnimValue ValueOf<bool>::Get(const bool& from) { return AnimValue::Of(from); }
inline void ValueOf<int>::Set(int& to, const AnimValue& value) { to = value.number; }
inline AnimValue ValueOf<int>::Get(const int& from) { return AnimValue::Of(from); }
inline void ValueOf<float>::Set(float& to, const AnimValue& value) { to = value.vector.x; }
inline AnimValue ValueOf<float>::Get(const float& from) { return AnimValue::Of(from); }
inline void ValueOf<glm::vec2>::Set(glm::vec2& to, const AnimValue& value) { to = glm::vec2(value.vector); }
inline AnimValue ValueOf<glm::vec2>::Get(const glm::vec2& from) { return AnimValue::Of(from); }
inline void ValueOf<glm::vec3>::Set(glm::vec3& to, const AnimValue& value) { to = value.vector; }
inline AnimValue ValueOf<glm::vec3>::Get(const glm::vec3& from) { return AnimValue::Of(from); }
inline void ValueOf<ClipRef>::Set(ClipRef& to, const AnimValue& value) { to.index = value.number; }
inline AnimValue ValueOf<ClipRef>::Get(const ClipRef& from) { return AnimValue::Of(from.index); }
inline void ValueOf<BlendSpaceRef>::Set(BlendSpaceRef& to, const AnimValue& value) { to.index = value.number; }
inline AnimValue ValueOf<BlendSpaceRef>::Get(const BlendSpaceRef& from) { return AnimValue::Of(from.index); }
inline void ValueOf<MaskRef>::Set(MaskRef& to, const AnimValue& value) { to.index = value.number; }
inline AnimValue ValueOf<MaskRef>::Get(const MaskRef& from) { return AnimValue::Of(from.index); }
inline void ValueOf<AnyEnum>::Set(AnyEnum& to, const AnimValue& value) { to.entry = value.number; }
inline AnimValue ValueOf<AnyEnum>::Get(const AnyEnum& from) { return AnimValue::Of(from.entry); }

#undef ANIM_VALUE_OF_

template<class T> struct ValueOf<T, std::enable_if_t<std::is_enum_v<T>>>
{
	static constexpr bool Known = true;
	static ValueType Type() { return { ValueKind::Enum, &AnimEnumOf(T{}) }; }
	static void Set(T& to, const AnimValue& value) { to = static_cast<T>(value.number); }
	static AnimValue Get(const T& from) { return AnimValue::Of(static_cast<int>(from)); }
};
