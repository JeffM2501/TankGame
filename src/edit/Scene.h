#pragma once

// What the editor shows and picks: the document loaded the way the game
// loads it (prefabs expanded, models' colliders placed), with a volume to
// click for every entity. Each loaded entity remembers the entry of the
// file's "entities" list it came from, so clicking a wall inside a prefab
// instance selects the instance.

#include "edit/MapDocument.h"
#include "sim/Collision.h"
#include "sim/Map.h"

#include <glm/vec3.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tg::edit
{

struct PickVolume
{
    sim::CollisionShape shape;
    std::size_t entity = 0; // index in Scene::GetMap().entities
    bool marker = false;    // stands in for an entity with nothing solid (a spawn, a pickup)
};

struct PickHit
{
    std::size_t source = 0; // index in the file's "entities"
    std::size_t entity = 0; // index in the loaded map
    float distance = 0.0f;
};

struct Bounds
{
    glm::vec3 min{0.0f};
    glm::vec3 max{0.0f};
};

class Scene
{
public:
    inline static constexpr float MARKER_SIZE = 1.5f; // metres, the box clicked for a spawn or pickup

    // Loads the document; on failure keeps nothing and returns false with *error set.
    bool Build(const DocJson& json, const sim::PrefabSource& prefabs, const sim::ModelSource& models,
               std::string* error);

    [[nodiscard]] bool Valid() const
    {
        return m_valid;
    }
    [[nodiscard]] const sim::Map& GetMap() const
    {
        return m_map;
    }
    // Per loaded entity: its index in the file's "entities".
    [[nodiscard]] const std::vector<std::size_t>& Sources() const
    {
        return m_sources;
    }
    // After a failed build: the sources of what had loaded when it failed (to
    // find the entity an error is about).
    [[nodiscard]] const std::vector<std::size_t>& FailedSources() const
    {
        return m_failedSources;
    }
    [[nodiscard]] const std::vector<PickVolume>& Volumes() const
    {
        return m_volumes;
    }

    // The nearest volume the ray hits within maxDistance (dir need not be unit length).
    [[nodiscard]] std::optional<PickHit> Pick(const glm::vec3& origin, const glm::vec3& dir,
                                              float maxDistance = 5000.0f) const;
    // The box around everything a file entity loaded as, if it loaded as anything.
    [[nodiscard]] std::optional<Bounds> GetBounds(std::size_t source) const;

private:
    sim::Map m_map;
    std::vector<std::size_t> m_sources;
    std::vector<std::size_t> m_failedSources;
    std::vector<PickVolume> m_volumes;
    bool m_valid = false;
};

sim::ShapeKind ToShapeKind(sim::ShapeType type);
// The axis-aligned box around a shape.
Bounds ShapeBounds(const sim::CollisionShape& shape);

} // namespace tg::edit
