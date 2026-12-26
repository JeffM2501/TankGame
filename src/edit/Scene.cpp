#include "edit/Scene.h"

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>

namespace tg::edit
{

sim::ShapeKind ToShapeKind(sim::ShapeType type)
{
    return type == sim::ShapeType::RAMP       ? sim::ShapeKind::RAMP
           : type == sim::ShapeType::CYLINDER ? sim::ShapeKind::CYLINDER
                                              : sim::ShapeKind::BOX;
}

Bounds ShapeBounds(const sim::CollisionShape& shape)
{
    // The footprint's corners turned by the yaw (a cylinder's square holds its circle).
    const float c = std::abs(std::cos(shape.yaw));
    const float s = std::abs(std::sin(shape.yaw));
    const float hx = c * shape.half.x + s * shape.half.z;
    const float hz = s * shape.half.x + c * shape.half.z;
    return {{shape.base.x - hx, shape.Bottom(), shape.base.z - hz},
            {shape.base.x + hx, shape.Top(), shape.base.z + hz}};
}

bool Scene::Build(const DocJson& json, const sim::PrefabSource& prefabs, const sim::ModelSource& models,
                  std::string* error)
{
    m_valid = false;
    m_map = {};
    m_sources.clear();
    m_failedSources.clear();
    m_volumes.clear();

    Json plain;
    try
    {
        plain = Json::parse(json.dump());
    }
    catch (const Json::exception& ex)
    {
        if (error)
        {
            *error = ex.what();
        }
        return false;
    }
    std::vector<std::size_t> sources;
    auto map = sim::ParseMap(plain, prefabs, models, &sources, error);
    if (!map)
    {
        m_failedSources = std::move(sources);
        return false;
    }
    m_map = std::move(*map);
    m_sources = std::move(sources);

    for (std::size_t i = 0; i < m_map.entities.size(); ++i)
    {
        const sim::MapEntity& e = m_map.entities[i];
        const std::size_t before = m_volumes.size();
        if (e.shape)
        {
            m_volumes.push_back({sim::CollisionShape::Make(ToShapeKind(e.shape->type), e.transform.position,
                                                           e.shape->size, glm::radians(e.transform.yawDegrees)),
                                 i});
        }
        if (e.model)
        {
            for (const sim::PlacedShape& c : e.model->colliders)
            {
                m_volumes.push_back({sim::CollisionShape::Make(ToShapeKind(c.shape.type), c.transform.position,
                                                               c.shape.size, glm::radians(c.transform.yawDegrees)),
                                     i});
            }
        }
        if (e.trigger)
        {
            m_volumes.push_back({sim::CollisionShape::Make(sim::ShapeKind::BOX, e.transform.position, e.trigger->size,
                                                           glm::radians(e.transform.yawDegrees)),
                                 i});
        }
        if (m_volumes.size() == before) // nothing solid: a marker to click
        {
            m_volumes.push_back(
                {sim::CollisionShape::Make(sim::ShapeKind::BOX, e.transform.position, glm::vec3(MARKER_SIZE),
                                           glm::radians(e.transform.yawDegrees)),
                 i, true});
        }
    }
    m_valid = true;
    return true;
}

std::optional<PickHit> Scene::Pick(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const
{
    const float length = glm::length(dir);
    if (length <= 0.0f || !m_valid)
    {
        return std::nullopt;
    }
    const glm::vec3 end = origin + dir / length * maxDistance;
    std::optional<PickHit> best;
    for (const PickVolume& v : m_volumes)
    {
        const auto hit = sim::SweepSphereShape(origin, end, 0.0f, v.shape);
        if (!hit || hit->t <= 0.0f)
        {
            continue; // missed, or the camera is inside it (a big trigger zone): look past it
        }
        const float distance = hit->t * maxDistance;
        if (!best || distance < best->distance)
        {
            best = PickHit{m_sources[v.entity], v.entity, distance};
        }
    }
    return best;
}

std::optional<Bounds> Scene::GetBounds(std::size_t source) const
{
    std::optional<Bounds> out;
    for (const PickVolume& v : m_volumes)
    {
        if (m_sources[v.entity] != source)
        {
            continue;
        }
        const Bounds b = ShapeBounds(v.shape);
        if (!out)
        {
            out = b;
        }
        else
        {
            out->min = glm::min(out->min, b.min);
            out->max = glm::max(out->max, b.max);
        }
    }
    return out;
}

} // namespace tg::edit
