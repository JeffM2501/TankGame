#pragma once

// The editing operations: each returns the document edits that make it (so
// a whole operation is one undo step), or nullopt with a reason. Entities
// are named by their index in the file's "entities". Values are checked
// against the component schema (sim/MapSchema.h) before they go in.

#include "edit/MapDocument.h"
#include "sim/MapSchema.h"

#include <glm/vec3.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tg::edit
{

using Edits = std::optional<std::vector<DocEdit>>;

// What "Add" offers for new plain entities.
inline const std::vector<std::string> NEW_ENTITY_KINDS = {"box",         "ramp", "cylinder", "spawn",   "armor pickup",
                                                          "ammo pickup", "flag", "target",   "trigger", "empty"};

std::string NewId();
// "base", or "base 2", "base 3"... whichever no entity is called yet.
std::string UniqueName(const MapDocument& doc, const std::string& base);

// New entities (not yet in the document), standing at `position`.
std::optional<DocJson> NewEntity(const MapDocument& doc, const std::string& kind, const glm::vec3& position);
DocJson NewModelEntity(const MapDocument& doc, const std::string& model, const glm::vec3& position);
DocJson NewPrefabEntity(const MapDocument& doc, const std::string& prefab, const glm::vec3& position);
std::vector<DocEdit> AddEntities(const std::vector<DocJson>& entities);

// Removes entities, and their ids from triggers' mover lists.
Edits DeleteEntities(const MapDocument& doc, std::vector<std::size_t> indices, std::string* error);
// Copies of entities with new ids, moved by `offset`; triggers copied with
// the movers they start keep pointing at the copies. *ids gets the new ids.
Edits DuplicateEntities(const MapDocument& doc, const std::vector<std::size_t>& indices, const glm::vec3& offset,
                        std::vector<std::string>* ids, std::string* error);

struct Placement
{
    std::size_t index = 0;
    glm::vec3 position{0.0f};
    float yaw = 0.0f; // degrees
};
// An entity's transform as the file has it (zeros where missing).
Placement PlacementOf(const MapDocument& doc, std::size_t index);
// Sets transforms (moves and turns), writing only what changed.
Edits SetPlacements(const MapDocument& doc, const std::vector<Placement>& placements, std::string* error);

// Components.
// The components that could be added to an entity now (not there, nothing in the way).
std::vector<std::string> AddableComponents(const MapDocument& doc, std::size_t index);
Edits AddComponent(const MapDocument& doc, std::size_t index, const std::string& component, std::string* error);
Edits RemoveComponent(const MapDocument& doc, std::size_t index, const std::string& component, std::string* error);
// Sets a component field (a missing component's field is an error). Changing
// a shape's type converts its size (a box's width and depth to a radius).
Edits SetComponentField(const MapDocument& doc, std::size_t index, const std::string& component,
                        const std::string& field, const DocJson& value, std::string* error);
// A field typed as text: part is the element of a vector (0, 1, 2).
std::optional<DocJson> FieldValueFromText(const sim::FieldSpec& field, const DocJson& current, int part,
                                          const std::string& text, std::string* error);

// Mover keys (path[0] is the rest pose and stays at time 0 with no offset).
Edits AddMoverKey(const MapDocument& doc, std::size_t index, std::string* error);
Edits RemoveMoverKey(const MapDocument& doc, std::size_t index, std::size_t key, std::string* error);
// part: "time", "x", "y", "z" or "yaw".
Edits SetMoverKey(const MapDocument& doc, std::size_t index, std::size_t key, const std::string& part,
                  const std::string& text, std::string* error);

// The triggered movers a trigger could start (id and name), and changing its list.
std::vector<std::pair<std::string, std::string>> TriggeredMovers(const MapDocument& doc);
Edits AddTriggerMover(const MapDocument& doc, std::size_t index, const std::string& moverId, std::string* error);
Edits RemoveTriggerMover(const MapDocument& doc, std::size_t index, const std::string& moverId, std::string* error);

// Prefab instances.
Edits SetPrefabName(const MapDocument& doc, std::size_t index, const std::string& prefab, std::string* error);
Edits ClearOverrides(const MapDocument& doc, std::size_t index, std::string* error);

// The map header (name, author, license, url) and size.
Edits SetHeaderField(const MapDocument& doc, const std::string& field, int part, const std::string& text,
                     std::string* error);

// Makes a prefab from entities: the prefab file's JSON (transforms relative
// to `pivot`) and the edits that put one instance of it in their place.
struct MadePrefab
{
    DocJson prefab;
    std::vector<DocEdit> edits;
    std::string instanceId;
};
std::optional<MadePrefab> MakePrefab(const MapDocument& doc, const std::vector<std::size_t>& indices,
                                     const std::string& name, const glm::vec3& pivot, std::string* error);

} // namespace tg::edit
