#include "script/Types.h"

#include <cmath>
#include <limits>

namespace tg::script
{

const char* BaseTypeName(BaseType base)
{
    switch (base)
    {
    case BaseType::EXEC:
        return "exec";
    case BaseType::BOOL:
        return "bool";
    case BaseType::INT:
        return "int";
    case BaseType::FLOAT:
        return "float";
    case BaseType::VEC3:
        return "vec3";
    case BaseType::STRING:
        return "string";
    case BaseType::TANK:
        return "tank";
    case BaseType::TEAM:
        return "team";
    case BaseType::FLAG:
        return "flag";
    case BaseType::ENTITY:
        return "entity";
    }
    return "?";
}

std::string TypeName(ValueType type)
{
    if (type.list)
    {
        return std::string("list<") + BaseTypeName(type.base) + ">";
    }
    return BaseTypeName(type.base);
}

std::optional<ValueType> ParseType(std::string_view text)
{
    bool list = false;
    if (text.starts_with("list<") && text.ends_with(">"))
    {
        list = true;
        text = text.substr(5, text.size() - 6);
    }
    for (int i = 0; i < BASE_TYPE_COUNT; ++i)
    {
        const auto base = static_cast<BaseType>(i);
        if (text == BaseTypeName(base))
        {
            if (base == BaseType::EXEC && list)
            {
                return std::nullopt;
            }
            return ValueType{base, list};
        }
    }
    return std::nullopt;
}

bool CanConvert(ValueType from, ValueType to)
{
    if (from == to)
    {
        return true;
    }
    if (from.list || to.list || from.IsExec() || to.IsExec())
    {
        return false;
    }
    if (from.base == BaseType::INT && to.base == BaseType::FLOAT)
    {
        return true;
    }
    if ((from.base == BaseType::INT && to.base == BaseType::TEAM) ||
        (from.base == BaseType::TEAM && to.base == BaseType::INT))
    {
        return true;
    }
    return false;
}

bool HasLiteral(ValueType type)
{
    if (type.list)
    {
        return false;
    }
    switch (type.base)
    {
    case BaseType::BOOL:
    case BaseType::INT:
    case BaseType::FLOAT:
    case BaseType::VEC3:
    case BaseType::STRING:
    case BaseType::TEAM:
    case BaseType::ENTITY:
        return true;
    default:
        return false;
    }
}

namespace
{

bool FiniteNumber(const Json& j)
{
    return j.is_number() && std::isfinite(j.get<double>());
}

constexpr double INT_LIMIT = 2147483647.0;

} // namespace

std::optional<std::string> CheckLiteral(ValueType type, const Json& value)
{
    if (!HasLiteral(type))
    {
        return TypeName(type) + " values can't be written in the file; connect a link";
    }
    switch (type.base)
    {
    case BaseType::BOOL:
        if (!value.is_boolean())
        {
            return std::string("expected true or false");
        }
        return std::nullopt;
    case BaseType::INT:
    case BaseType::TEAM:
    {
        if (!value.is_number_integer())
        {
            return std::string("expected a whole number");
        }
        const double v = value.get<double>();
        if (type.base == BaseType::TEAM && (v < -1.0 || v > 3.0))
        {
            return std::string("a team is -1 (none) or 0 to 3");
        }
        if (std::abs(v) > INT_LIMIT)
        {
            return std::string("number out of range");
        }
        return std::nullopt;
    }
    case BaseType::FLOAT:
        if (!FiniteNumber(value))
        {
            return std::string("expected a number");
        }
        if (std::abs(value.get<double>()) > static_cast<double>(std::numeric_limits<float>::max()))
        {
            return std::string("number out of range");
        }
        return std::nullopt;
    case BaseType::VEC3:
        if (!value.is_array() || value.size() != 3 || !FiniteNumber(value[0]) || !FiniteNumber(value[1]) ||
            !FiniteNumber(value[2]))
        {
            return std::string("expected [x, y, z]");
        }
        return std::nullopt;
    case BaseType::STRING:
        if (!value.is_string())
        {
            return std::string("expected a string");
        }
        if (value.get_ref<const std::string&>().size() > MAX_STRING_LENGTH)
        {
            return "string longer than " + std::to_string(MAX_STRING_LENGTH) + " bytes";
        }
        return std::nullopt;
    case BaseType::ENTITY:
        if (!value.is_string() || !Guid::Parse(value.get_ref<const std::string&>()))
        {
            return std::string("expected a map entity id (a GUID)");
        }
        return std::nullopt;
    default:
        return std::string("no literal for this type");
    }
}

Json ZeroLiteral(ValueType type)
{
    if (type.list)
    {
        return Json::array();
    }
    switch (type.base)
    {
    case BaseType::BOOL:
        return false;
    case BaseType::INT:
        return 0;
    case BaseType::FLOAT:
        return 0.0;
    case BaseType::VEC3:
        return Json::array({0.0, 0.0, 0.0});
    case BaseType::STRING:
        return "";
    case BaseType::TEAM:
        return -1;
    default:
        return nullptr; // tank, flag, entity: none
    }
}

} // namespace tg::script
