#include "script/Value.h"

namespace tg::script
{

namespace
{
const std::string EMPTY;
}

const std::string& Value::Str() const
{
    return s ? *s : EMPTY;
}

Value Value::Zero(ValueType type)
{
    if (type.list)
    {
        return {};
    }
    switch (type.base)
    {
    case BaseType::TEAM:
    case BaseType::FLAG:
    case BaseType::ENTITY:
        return WithInt(-1);
    default:
        return {};
    }
}

Value Value::FromLiteral(ValueType type, const Json& literal)
{
    if (literal.is_null())
    {
        return Zero(type);
    }
    switch (type.base)
    {
    case BaseType::BOOL:
        return Boolean(literal.get<bool>());
    case BaseType::INT:
    case BaseType::TEAM:
        return Integer(literal.get<std::int32_t>());
    case BaseType::FLOAT:
        return Number(literal.get<float>());
    case BaseType::VEC3:
        return Vector({literal[0].get<float>(), literal[1].get<float>(), literal[2].get<float>()});
    case BaseType::STRING:
        return Text(literal.get<std::string>());
    default:
        return Zero(type);
    }
}

bool Value::Equal(ValueType type, const Value& a, const Value& b)
{
    if (type.list)
    {
        const ValueType item{type.base, false};
        if (a.Size() != b.Size())
        {
            return false;
        }
        for (std::size_t k = 0; k < a.Size(); ++k)
        {
            if (!Equal(item, (*a.list)[k], (*b.list)[k]))
            {
                return false;
            }
        }
        return true;
    }
    switch (type.base)
    {
    case BaseType::FLOAT:
        return a.f == b.f;
    case BaseType::VEC3:
        return a.v == b.v;
    case BaseType::STRING:
        return a.Str() == b.Str();
    default:
        return a.i == b.i;
    }
}

} // namespace tg::script
