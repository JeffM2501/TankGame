#include "sim/SolidGrid.h"

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace tg::sim
{

void SolidGrid::Build(const std::vector<CollisionShape>& shapes)
{
    m_cols = m_rows = 0;
    m_cellStart.clear();
    m_items.clear();
    if (shapes.empty())
    {
        return;
    }

    glm::vec2 lo{std::numeric_limits<float>::max()}, hi{std::numeric_limits<float>::lowest()};
    for (const CollisionShape& s : shapes)
    {
        const float r = s.FootprintRadius() + MARGIN;
        lo = glm::min(lo, glm::vec2(s.base.x, s.base.z) - r);
        hi = glm::max(hi, glm::vec2(s.base.x, s.base.z) + r);
    }
    const glm::vec2 extent = hi - lo;
    m_cell = std::max(8.0f, std::max(extent.x, extent.y) / 128.0f); // at most about 128 x 128 cells
    m_origin = lo;
    m_cols = static_cast<int>(extent.x / m_cell) + 1;
    m_rows = static_cast<int>(extent.y / m_cell) + 1;

    // Two passes (count, then fill) into one flat array; shapes go in in
    // index order, so every cell's list is already sorted.
    const auto cells = static_cast<std::size_t>(m_cols) * static_cast<std::size_t>(m_rows);
    std::vector<std::uint32_t> count(cells + 1, 0);
    auto forCells = [&](const CollisionShape& s, auto&& fn)
    {
        const float r = s.FootprintRadius() + MARGIN;
        const int c0 = Column(s.base.x - r), c1 = Column(s.base.x + r);
        const int r0 = Row(s.base.z - r), r1 = Row(s.base.z + r);
        for (int z = r0; z <= r1; ++z)
        {
            for (int x = c0; x <= c1; ++x)
            {
                fn(static_cast<std::size_t>(z) * static_cast<std::size_t>(m_cols) + static_cast<std::size_t>(x));
            }
        }
    };
    for (const CollisionShape& s : shapes)
    {
        forCells(s,
                 [&](std::size_t c)
                 {
                     ++count[c + 1];
                 });
    }
    m_cellStart.assign(cells + 1, 0);
    for (std::size_t c = 0; c < cells; ++c)
    {
        m_cellStart[c + 1] = m_cellStart[c] + count[c + 1];
    }
    m_items.resize(m_cellStart[cells]);
    std::vector<std::uint32_t> fill(m_cellStart.begin(), m_cellStart.end() - 1);
    for (std::size_t i = 0; i < shapes.size(); ++i)
    {
        forCells(shapes[i],
                 [&](std::size_t c)
                 {
                     m_items[fill[c]++] = static_cast<std::uint32_t>(i);
                 });
    }
}

int SolidGrid::Column(float x) const
{
    return std::clamp(static_cast<int>(std::floor((x - m_origin.x) / m_cell)), 0, m_cols - 1);
}

int SolidGrid::Row(float z) const
{
    return std::clamp(static_cast<int>(std::floor((z - m_origin.y) / m_cell)), 0, m_rows - 1);
}

void SolidGrid::AppendCell(int col, int row, std::vector<std::uint32_t>& out) const
{
    const std::size_t c =
        static_cast<std::size_t>(row) * static_cast<std::size_t>(m_cols) + static_cast<std::size_t>(col);
    out.insert(out.end(), m_items.begin() + m_cellStart[c], m_items.begin() + m_cellStart[c + 1]);
}

void SolidGrid::Finish(std::vector<std::uint32_t>& out)
{
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

void SolidGrid::QueryRect(glm::vec2 lo, glm::vec2 hi, std::vector<std::uint32_t>& out) const
{
    out.clear();
    if (m_cols == 0)
    {
        return;
    }
    const glm::vec2 gridHi = m_origin + glm::vec2(static_cast<float>(m_cols), static_cast<float>(m_rows)) * m_cell;
    if (hi.x < m_origin.x || hi.y < m_origin.y || lo.x > gridHi.x || lo.y > gridHi.y)
    {
        return;
    }
    const int c0 = Column(lo.x), c1 = Column(hi.x), r0 = Row(lo.y), r1 = Row(hi.y);
    for (int z = r0; z <= r1; ++z)
    {
        for (int x = c0; x <= c1; ++x)
        {
            AppendCell(x, z, out);
        }
    }
    Finish(out);
}

void SolidGrid::QuerySegment(const glm::vec3& a, const glm::vec3& b, float radius,
                             std::vector<std::uint32_t>& out) const
{
    out.clear();
    if (m_cols == 0)
    {
        return;
    }
    const glm::vec2 p0{a.x, a.z}, p1{b.x, b.z};
    if (radius > MARGIN)
    { // wider than the cells were grown by: fall back to the box around it
        QueryRect(glm::min(p0, p1) - radius, glm::max(p0, p1) + radius, out);
        return;
    }

    // Clip the segment to the grid.
    const glm::vec2 d = p1 - p0;
    const glm::vec2 gridHi = m_origin + glm::vec2(static_cast<float>(m_cols), static_cast<float>(m_rows)) * m_cell;
    float t0 = 0.0f, t1 = 1.0f;
    for (int axis = 0; axis < 2; ++axis)
    {
        if (std::abs(d[axis]) < 1e-9f)
        {
            if (p0[axis] < m_origin[axis] || p0[axis] > gridHi[axis])
            {
                return;
            }
            continue;
        }
        float ta = (m_origin[axis] - p0[axis]) / d[axis], tb = (gridHi[axis] - p0[axis]) / d[axis];
        if (ta > tb)
        {
            std::swap(ta, tb);
        }
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1)
        {
            return;
        }
    }

    // Walk the cells the segment crosses (Amanatides & Woo).
    const glm::vec2 start = p0 + d * t0;
    int cx = Column(start.x), cz = Row(start.y);
    const glm::vec2 end = p0 + d * t1;
    const int ex = Column(end.x), ez = Row(end.y);
    const int stepX = d.x > 0.0f ? 1 : (d.x < 0.0f ? -1 : 0);
    const int stepZ = d.y > 0.0f ? 1 : (d.y < 0.0f ? -1 : 0);
    constexpr float NEVER = std::numeric_limits<float>::max();
    auto firstCrossing = [&](int cell, int step, int axis)
    {
        if (step == 0)
        {
            return NEVER;
        }
        const float boundary = m_origin[axis] + static_cast<float>(cell + (step > 0 ? 1 : 0)) * m_cell;
        return (boundary - p0[axis]) / d[axis];
    };
    float tMaxX = firstCrossing(cx, stepX, 0), tMaxZ = firstCrossing(cz, stepZ, 1);
    const float tDeltaX = stepX ? m_cell / std::abs(d.x) : NEVER;
    const float tDeltaZ = stepZ ? m_cell / std::abs(d.y) : NEVER;
    for (int guard = m_cols + m_rows + 2; guard > 0; --guard)
    {
        AppendCell(cx, cz, out);
        if (cx == ex && cz == ez)
        {
            break;
        }
        if (tMaxX < tMaxZ)
        {
            cx += stepX;
            tMaxX += tDeltaX;
        }
        else
        {
            cz += stepZ;
            tMaxZ += tDeltaZ;
        }
        if (cx < 0 || cx >= m_cols || cz < 0 || cz >= m_rows)
        {
            break;
        }
    }
    Finish(out);
}

} // namespace tg::sim
