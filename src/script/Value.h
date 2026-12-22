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

namespace tg::script {

struct Value {
    std::int32_t i = 0;
    float f = 0.0f;
    glm::vec3 v{0.0f};
    std::shared_ptr<const std::string> s;
    std::shared_ptr<const std::vector<Value>> list;

    static Value boolean(bool b) { return withInt(b ? 1 : 0); }
    static Value integer(std::int32_t n) { return withInt(n); }
    static Value number(float x)
    {
        Value r;
        r.f = x;
        return r;
    }
    static Value vector(const glm::vec3& x)
    {
        Value r;
        r.v = x;
        return r;
    }
    static Value text(std::string x)
    {
        Value r;
        r.s = std::make_shared<const std::string>(std::move(x));
        return r;
    }
    static Value tank(std::uint32_t id) { return withInt(static_cast<std::int32_t>(id)); }
    static Value team(int t) { return withInt(t); }
    static Value flag(int index) { return withInt(index); }
    static Value entity(int index) { return withInt(index); }
    static Value items(std::vector<Value> values)
    {
        Value r;
        r.list = std::make_shared<const std::vector<Value>>(std::move(values));
        return r;
    }
    // The zero value of a type: false, 0, "", none, an empty list.
    static Value zero(ValueType type);
    // A literal from a checked file (entities are resolved by the compiler).
    static Value fromLiteral(ValueType type, const Json& literal);

    [[nodiscard]] bool asBool() const { return i != 0; }
    [[nodiscard]] std::uint32_t tankId() const { return static_cast<std::uint32_t>(i); }
    [[nodiscard]] const std::string& str() const;
    [[nodiscard]] std::size_t size() const { return list ? list->size() : 0; }

    // Equality for a value of this type.
    [[nodiscard]] static bool equal(ValueType type, const Value& a, const Value& b);

private:
    static Value withInt(std::int32_t n)
    {
        Value r;
        r.i = n;
        return r;
    }
};

} // namespace tg::script
