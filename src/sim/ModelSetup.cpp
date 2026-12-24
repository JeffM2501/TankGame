#include "sim/ModelSetup.h"

#include "sim/ModelCollision.h"

#include <cmath>
#include <fstream>
#include <set>

namespace tg::sim {

namespace {

bool fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

bool finite(const glm::vec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

constexpr float kMaxExtent = 10000.0f; // metres from the model's origin, or across

std::optional<PlacedShape> parseCollider(const Json& j, const std::string& label, std::string* error)
{
    if (!j.is_object()) {
        fail(error, label + ": not an object");
        return std::nullopt;
    }
    PlacedShape placed;
    const std::string type = jsonGetOr<std::string>(j, "type", "box");
    if (type == "box" || type == "ramp") {
        placed.shape.type = type == "box" ? ShapeType::Box : ShapeType::Ramp;
        placed.shape.size = j.at("size").get<glm::vec3>();
    } else if (type == "cylinder") {
        placed.shape.type = ShapeType::Cylinder;
        const float radius = j.at("radius").get<float>();
        placed.shape.size = {2.0f * radius, j.at("height").get<float>(), 2.0f * radius};
    } else {
        fail(error, label + ": unknown type '" + type + "' (box, ramp or cylinder)");
        return std::nullopt;
    }
    placed.transform.position = jsonGetOr(j, "position", glm::vec3(0.0f));
    placed.transform.yawDegrees = jsonGetOr(j, "yaw", 0.0f);
    const glm::vec3& size = placed.shape.size;
    if (!finite(size) || size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f || size.x > kMaxExtent ||
        size.y > kMaxExtent || size.z > kMaxExtent) {
        fail(error, label + ": size must be positive (and under 10 km)");
        return std::nullopt;
    }
    const glm::vec3& p = placed.transform.position;
    if (!finite(p) || std::abs(p.x) > kMaxExtent || std::abs(p.y) > kMaxExtent || std::abs(p.z) > kMaxExtent ||
        !std::isfinite(placed.transform.yawDegrees)) {
        fail(error, label + ": position and yaw must be numbers (within 10 km)");
        return std::nullopt;
    }
    return placed;
}

// Floats as the file should have them: 0.8, not 0.800000011920929.
Json number(float v)
{
    const double d = std::round(static_cast<double>(v) * 10000.0) / 10000.0;
    return d == 0.0 ? Json(0) : d == std::floor(d) && std::abs(d) < 1e9 ? Json(static_cast<long long>(d)) : Json(d);
}

Json vec(const glm::vec3& v)
{
    return Json::array({number(v.x), number(v.y), number(v.z)});
}

} // namespace

const ModelPoint* ModelSetup::findPoint(std::string_view name) const
{
    for (const ModelPoint& p : points)
        if (p.name == name)
            return &p;
    return nullptr;
}

bool isValidPointName(std::string_view name)
{
    if (name.empty() || name.size() > 32)
        return false;
    for (const char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    return true;
}

std::filesystem::path modelSetupFile(const std::filesystem::path& model)
{
    std::filesystem::path file = model;
    file.replace_extension(kModelSetupExtension);
    return file;
}

std::optional<ModelSetup> parseModelSetup(const Json& json, std::string* error)
{
    try {
        if (!json.is_object()) {
            fail(error, "not a JSON object");
            return std::nullopt;
        }
        const int format = jsonGetOr(json, "format", kModelSetupFormat);
        if (format != kModelSetupFormat) {
            fail(error, "format " + std::to_string(format) + " (this build reads " +
                            std::to_string(kModelSetupFormat) + ")");
            return std::nullopt;
        }
        ModelSetup setup;
        if (const auto c = json.find("colliders"); c != json.end()) {
            if (!c->is_array()) {
                fail(error, "colliders: not a list");
                return std::nullopt;
            }
            if (c->size() > kMaxModelColliders) {
                fail(error, "more than " + std::to_string(kMaxModelColliders) + " colliders");
                return std::nullopt;
            }
            setup.colliders.emplace();
            for (std::size_t i = 0; i < c->size(); ++i) {
                auto collider = parseCollider((*c)[i], "collider #" + std::to_string(i + 1), error);
                if (!collider)
                    return std::nullopt;
                setup.colliders->push_back(std::move(*collider));
            }
        }
        if (const auto p = json.find("points"); p != json.end()) {
            if (!p->is_object()) {
                fail(error, "points: not an object of name: [x, y, z]");
                return std::nullopt;
            }
            if (p->size() > kMaxModelPoints) {
                fail(error, "more than " + std::to_string(kMaxModelPoints) + " points");
                return std::nullopt;
            }
            for (const auto& [name, value] : p->items()) {
                if (!isValidPointName(name)) {
                    fail(error, "point name '" + name + "': letters, digits, _ and -, up to 32");
                    return std::nullopt;
                }
                const glm::vec3 position = value.get<glm::vec3>();
                if (!finite(position) || std::abs(position.x) > kMaxExtent || std::abs(position.y) > kMaxExtent ||
                    std::abs(position.z) > kMaxExtent) {
                    fail(error, "point '" + name + "': not a position within 10 km");
                    return std::nullopt;
                }
                setup.points.push_back({name, position});
            }
        }
        return setup;
    } catch (const std::exception& e) {
        fail(error, e.what());
        return std::nullopt;
    }
}

Json modelSetupJson(const ModelSetup& setup)
{
    Json j = Json::object();
    j["format"] = kModelSetupFormat;
    if (setup.colliders) {
        Json list = Json::array();
        for (const PlacedShape& c : *setup.colliders) {
            Json o = Json::object();
            const bool cylinder = c.shape.type == ShapeType::Cylinder;
            o["type"] = c.shape.type == ShapeType::Box ? "box" : cylinder ? "cylinder" : "ramp";
            o["position"] = vec(c.transform.position);
            if (c.transform.yawDegrees != 0.0f)
                o["yaw"] = number(c.transform.yawDegrees);
            if (cylinder) {
                o["radius"] = number(c.shape.size.x * 0.5f);
                o["height"] = number(c.shape.size.y);
            } else {
                o["size"] = vec(c.shape.size);
            }
            list.push_back(std::move(o));
        }
        j["colliders"] = std::move(list);
    }
    if (!setup.points.empty()) {
        Json points = Json::object();
        for (const ModelPoint& p : setup.points)
            points[p.name] = vec(p.position);
        j["points"] = std::move(points);
    }
    return j;
}

std::optional<ModelSetup> loadModelSetup(const std::filesystem::path& model, std::string* error)
{
    const std::filesystem::path file = modelSetupFile(model);
    std::error_code ec;
    if (!std::filesystem::exists(file, ec))
        return ModelSetup{};
    auto json = loadJsonFile(file, error);
    if (!json)
        return std::nullopt;
    auto setup = parseModelSetup(*json, error);
    if (!setup && error)
        *error = file.filename().string() + ": " + *error;
    return setup;
}

} // namespace tg::sim
