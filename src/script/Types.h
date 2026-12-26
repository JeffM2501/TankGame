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

namespace tg::script
{

enum class BaseType : std::uint8_t
{
    EXEC,
    BOOL,
    INT,
    FLOAT,
    VEC3,
    STRING,
    TANK,
    TEAM,
    FLAG,
    ENTITY
};
inline constexpr int BASE_TYPE_COUNT = 10;

struct ValueType
{
    BaseType base = BaseType::BOOL;
    bool list = false;

    [[nodiscard]] bool IsExec() const
    {
        return base == BaseType::EXEC;
    }
    bool operator==(const ValueType&) const = default;
};

namespace types
{
inline constexpr ValueType EXEC{BaseType::EXEC};
inline constexpr ValueType BOOL{BaseType::BOOL};
inline constexpr ValueType INT{BaseType::INT};
inline constexpr ValueType FLOAT{BaseType::FLOAT};
inline constexpr ValueType VEC3{BaseType::VEC3};
inline constexpr ValueType STRING{BaseType::STRING};
inline constexpr ValueType TANK{BaseType::TANK};
inline constexpr ValueType TEAM{BaseType::TEAM};
inline constexpr ValueType FLAG{BaseType::FLAG};
inline constexpr ValueType ENTITY{BaseType::ENTITY};
constexpr ValueType ListOf(ValueType t)
{
    return {t.base, true};
}
} // namespace types

// "int", "list<tank>", "exec"...
[[nodiscard]] std::string TypeName(ValueType type);
[[nodiscard]] const char* BaseTypeName(BaseType base);
[[nodiscard]] std::optional<ValueType> ParseType(std::string_view text);

// Whether a link may carry a value of type `from` into a pin of type `to`:
// the same type, or an int into a float, or between int and team.
[[nodiscard]] bool CanConvert(ValueType from, ValueType to);

// Whether a pin of this type can be given a literal in the file (lists, tanks
// and flags can't: they only come from links).
[[nodiscard]] bool HasLiteral(ValueType type);

// Checks a literal for a pin or variable of this type. Teams are -1 (none) to
// 3; entities are map entity GUIDs. On failure returns a readable reason.
[[nodiscard]] std::optional<std::string> CheckLiteral(ValueType type, const Json& value);

// The value a pin or variable of this type has when nothing sets it.
[[nodiscard]] Json ZeroLiteral(ValueType type);

inline constexpr std::size_t MAX_STRING_LENGTH = 1024;

} // namespace tg::script
