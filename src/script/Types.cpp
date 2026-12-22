#include "script/Types.h"

#include <cmath>
#include <limits>

namespace tg::script {

const char* baseTypeName(BaseType base)
{
    switch (base) {
    case BaseType::Exec: return "exec";
    case BaseType::Bool: return "bool";
    case BaseType::Int: return "int";
    case BaseType::Float: return "float";
    case BaseType::Vec3: return "vec3";
    case BaseType::String: return "string";
    case BaseType::Tank: return "tank";
    case BaseType::Team: return "team";
    case BaseType::Flag: return "flag";
    case BaseType::Entity: return "entity";
    }
    return "?";
}

std::string typeName(ValueType type)
{
    if (type.list)
        return std::string("list<") + baseTypeName(type.base) + ">";
    return baseTypeName(type.base);
}

std::optional<ValueType> parseType(std::string_view text)
{
    bool list = false;
    if (text.starts_with("list<") && text.ends_with(">")) {
        list = true;
        text = text.substr(5, text.size() - 6);
    }
    for (int i = 0; i < kBaseTypeCount; ++i) {
        const auto base = static_cast<BaseType>(i);
        if (text == baseTypeName(base)) {
            if (base == BaseType::Exec && list)
                return std::nullopt;
            return ValueType{base, list};
        }
    }
    return std::nullopt;
}

bool canConvert(ValueType from, ValueType to)
{
    if (from == to)
        return true;
    if (from.list || to.list || from.isExec() || to.isExec())
        return false;
    if (from.base == BaseType::Int && to.base == BaseType::Float)
        return true;
    if ((from.base == BaseType::Int && to.base == BaseType::Team) ||
        (from.base == BaseType::Team && to.base == BaseType::Int))
        return true;
    return false;
}

bool hasLiteral(ValueType type)
{
    if (type.list)
        return false;
    switch (type.base) {
    case BaseType::Bool:
    case BaseType::Int:
    case BaseType::Float:
    case BaseType::Vec3:
    case BaseType::String:
    case BaseType::Team:
    case BaseType::Entity: return true;
    default: return false;
    }
}

namespace {

bool finiteNumber(const Json& j)
{
    return j.is_number() && std::isfinite(j.get<double>());
}

constexpr double kIntLimit = 2147483647.0;

} // namespace

std::optional<std::string> checkLiteral(ValueType type, const Json& value)
{
    if (!hasLiteral(type))
        return typeName(type) + " values can't be written in the file; connect a link";
    switch (type.base) {
    case BaseType::Bool:
        if (!value.is_boolean())
            return std::string("expected true or false");
        return std::nullopt;
    case BaseType::Int:
    case BaseType::Team: {
        if (!value.is_number_integer())
            return std::string("expected a whole number");
        const double v = value.get<double>();
        if (type.base == BaseType::Team && (v < -1.0 || v > 3.0))
            return std::string("a team is -1 (none) or 0 to 3");
        if (std::abs(v) > kIntLimit)
            return std::string("number out of range");
        return std::nullopt;
    }
    case BaseType::Float:
        if (!finiteNumber(value))
            return std::string("expected a number");
        if (std::abs(value.get<double>()) > static_cast<double>(std::numeric_limits<float>::max()))
            return std::string("number out of range");
        return std::nullopt;
    case BaseType::Vec3:
        if (!value.is_array() || value.size() != 3 || !finiteNumber(value[0]) || !finiteNumber(value[1]) ||
            !finiteNumber(value[2]))
            return std::string("expected [x, y, z]");
        return std::nullopt;
    case BaseType::String:
        if (!value.is_string())
            return std::string("expected a string");
        if (value.get_ref<const std::string&>().size() > kMaxStringLength)
            return "string longer than " + std::to_string(kMaxStringLength) + " bytes";
        return std::nullopt;
    case BaseType::Entity:
        if (!value.is_string() || !Guid::parse(value.get_ref<const std::string&>()))
            return std::string("expected a map entity id (a GUID)");
        return std::nullopt;
    default: return std::string("no literal for this type");
    }
}

Json zeroLiteral(ValueType type)
{
    if (type.list)
        return Json::array();
    switch (type.base) {
    case BaseType::Bool: return false;
    case BaseType::Int: return 0;
    case BaseType::Float: return 0.0;
    case BaseType::Vec3: return Json::array({0.0, 0.0, 0.0});
    case BaseType::String: return "";
    case BaseType::Team: return -1;
    default: return nullptr; // tank, flag, entity: none
    }
}

} // namespace tg::script
