#include "script/Value.h"

namespace tg::script {

namespace {
const std::string kEmpty;
}

const std::string& Value::str() const
{
    return s ? *s : kEmpty;
}

Value Value::zero(ValueType type)
{
    if (type.list)
        return {};
    switch (type.base) {
    case BaseType::Team:
    case BaseType::Flag:
    case BaseType::Entity: return withInt(-1);
    default: return {};
    }
}

Value Value::fromLiteral(ValueType type, const Json& literal)
{
    if (literal.is_null())
        return zero(type);
    switch (type.base) {
    case BaseType::Bool: return boolean(literal.get<bool>());
    case BaseType::Int:
    case BaseType::Team: return integer(literal.get<std::int32_t>());
    case BaseType::Float: return number(literal.get<float>());
    case BaseType::Vec3: return vector({literal[0].get<float>(), literal[1].get<float>(), literal[2].get<float>()});
    case BaseType::String: return text(literal.get<std::string>());
    default: return zero(type);
    }
}

bool Value::equal(ValueType type, const Value& a, const Value& b)
{
    if (type.list) {
        const ValueType item{type.base, false};
        if (a.size() != b.size())
            return false;
        for (std::size_t k = 0; k < a.size(); ++k)
            if (!equal(item, (*a.list)[k], (*b.list)[k]))
                return false;
        return true;
    }
    switch (type.base) {
    case BaseType::Float: return a.f == b.f;
    case BaseType::Vec3: return a.v == b.v;
    case BaseType::String: return a.str() == b.str();
    default: return a.i == b.i;
    }
}

} // namespace tg::script
