#pragma once

// A uniform grid over the map's static solids, so movement, shots and line of
// sight test only the shapes near them instead of every shape in the map.
// Each shape is listed in every cell its footprint (grown by MARGIN) touches,
// so a sphere of radius up to MARGIN swept along a segment finds every shape
// it could hit by visiting only the cells the segment crosses.
//
// Queries return shape indices sorted ascending, so callers process shapes in
// map order exactly as if they had looped over all of them: results do not
// depend on the grid, which keeps server and client predictions identical.

#include "sim/Collision.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <vector>

namespace tg::sim
{

class SolidGrid
{
public:
    static constexpr float MARGIN = 1.0f;

    void Build(const std::vector<CollisionShape>& shapes);

    // Shapes whose footprint may overlap the axis-aligned rectangle.
    void QueryRect(glm::vec2 lo, glm::vec2 hi, std::vector<std::uint32_t>& out) const;
    // Shapes a sphere of `radius` swept from a to b may touch.
    void QuerySegment(const glm::vec3& a, const glm::vec3& b, float radius, std::vector<std::uint32_t>& out) const;

    [[nodiscard]] float CellSize() const
    {
        return m_cell;
    }
    [[nodiscard]] int Columns() const
    {
        return m_cols;
    }
    [[nodiscard]] int Rows() const
    {
        return m_rows;
    }

private:
    [[nodiscard]] int Column(float x) const;
    [[nodiscard]] int Row(float z) const;
    void AppendCell(int col, int row, std::vector<std::uint32_t>& out) const;
    static void Finish(std::vector<std::uint32_t>& out);

    glm::vec2 m_origin{0.0f};
    float m_cell = 8.0f;
    int m_cols = 0;
    int m_rows = 0;
    std::vector<std::uint32_t> m_cellStart; // CSR: m_items[m_cellStart[c] .. m_cellStart[c + 1])
    std::vector<std::uint32_t> m_items;
};

} // namespace tg::sim
