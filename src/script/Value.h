#pragma once

// A script value at run time. The compiler knows every pin's type, so a value
// carries no type tag: one struct holds any of them.
//
//   bool, int, team     i (teams: -1 none, 0..3)
//   tank                i (the tank id; 0 none)
//   flag, entity        i (an index; -1 none)
//   float               f
//   vec3                v
//   string              s (null: "")
//   list<...>           list (null: empty)

#include "script/Types.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tg::script
{

struct Value
{
    std::int32_t i = 0;
    float f = 0.0f;
    glm::vec3 v{0.0f};
    std::shared_ptr<const std::string> s;
    std::shared_ptr<const std::vector<Value>> list;

    static Value Boolean(bool b)
    {
        return WithInt(b ? 1 : 0);
    }
    static Value Integer(std::int32_t n)
    {
        return WithInt(n);
    }
    static Value Number(float x)
    {
        Value r;
        r.f = x;
        return r;
    }
    static Value Vector(const glm::vec3& x)
    {
        Value r;
        r.v = x;
        return r;
    }
    static Value Text(std::string x)
    {
        Value r;
        r.s = std::make_shared<const std::string>(std::move(x));
        return r;
    }
    static Value Tank(std::uint32_t id)
    {
        return WithInt(static_cast<std::int32_t>(id));
    }
    static Value Team(int t)
    {
        return WithInt(t);
    }
    static Value Flag(int index)
    {
        return WithInt(index);
    }
    static Value Entity(int index)
    {
        return WithInt(index);
    }
    static Value Items(std::vector<Value> values)
    {
        Value r;
        r.list = std::make_shared<const std::vector<Value>>(std::move(values));
        return r;
    }
    // The zero value of a type: false, 0, "", none, an empty list.
    static Value Zero(ValueType type);
    // A literal from a checked file (entities are resolved by the compiler).
    static Value FromLiteral(ValueType type, const Json& literal);

    [[nodiscard]] bool AsBool() const
    {
        return i != 0;
    }
    [[nodiscard]] std::uint32_t TankId() const
    {
        return static_cast<std::uint32_t>(i);
    }
    [[nodiscard]] const std::string& Str() const;
    [[nodiscard]] std::size_t Size() const
    {
        return list ? list->size() : 0;
    }

    // Equality for a value of this type.
    [[nodiscard]] static bool Equal(ValueType type, const Value& a, const Value& b);

private:
    static Value WithInt(std::int32_t n)
    {
        Value r;
        r.i = n;
        return r;
    }
};

} // namespace tg::script
