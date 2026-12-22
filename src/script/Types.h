#pragma once

// Value types of node-graph pins and variables.
//
// Exec pins carry no value: they say what runs next. Data pins carry one of the
// base types below, or a list of one. Handles (tank, team, flag, entity) name
// something in the game; a tank or flag handle can be "none".

#include "core/Json.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tg::script {

enum class BaseType : std::uint8_t { Exec, Bool, Int, Float, Vec3, String, Tank, Team, Flag, Entity };
inline constexpr int kBaseTypeCount = 10;

struct ValueType {
    BaseType base = BaseType::Bool;
    bool list = false;

    [[nodiscard]] bool isExec() const { return base == BaseType::Exec; }
    bool operator==(const ValueType&) const = default;
};

namespace types {
inline constexpr ValueType Exec{BaseType::Exec};
inline constexpr ValueType Bool{BaseType::Bool};
inline constexpr ValueType Int{BaseType::Int};
inline constexpr ValueType Float{BaseType::Float};
inline constexpr ValueType Vec3{BaseType::Vec3};
inline constexpr ValueType String{BaseType::String};
inline constexpr ValueType Tank{BaseType::Tank};
inline constexpr ValueType Team{BaseType::Team};
inline constexpr ValueType Flag{BaseType::Flag};
inline constexpr ValueType Entity{BaseType::Entity};
constexpr ValueType listOf(ValueType t) { return {t.base, true}; }
} // namespace types

// "int", "list<tank>", "exec"...
[[nodiscard]] std::string typeName(ValueType type);
[[nodiscard]] const char* baseTypeName(BaseType base);
[[nodiscard]] std::optional<ValueType> parseType(std::string_view text);

// Whether a link may carry a value of type `from` into a pin of type `to`:
// the same type, or an int into a float, or between int and team.
[[nodiscard]] bool canConvert(ValueType from, ValueType to);

// Whether a pin of this type can be given a literal in the file (lists, tanks
// and flags can't: they only come from links).
[[nodiscard]] bool hasLiteral(ValueType type);

// Checks a literal for a pin or variable of this type. Teams are -1 (none) to
// 3; entities are map entity GUIDs. On failure returns a readable reason.
[[nodiscard]] std::optional<std::string> checkLiteral(ValueType type, const Json& value);

// The value a pin or variable of this type has when nothing sets it.
[[nodiscard]] Json zeroLiteral(ValueType type);

inline constexpr std::size_t kMaxStringLength = 1024;

} // namespace tg::script
