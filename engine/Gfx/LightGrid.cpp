#include "LightGrid.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Hephaestus {

Vec4 SpotLightBounds(const Vec3& position, const Vec3& direction, float range, float outerAngle)
{
    // Up to 60 degrees off its axis a cone fits the sphere through its tip and its rim, which is smaller than the
    // range's. A little wider than the cone, so rounding never puts a lit pixel outside.
    const float half = outerAngle * 0.5f + 0.01f;
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (half >= 1.047f || length < 1e-6f) return Vec4(position.x, position.y, position.z, range);
    const float radius = range / (2.0f * std::cos(half));
    const float along = radius / length;
    return Vec4(position.x + direction.x * along, position.y + direction.y * along, position.z + direction.z * along, radius);
}

void LightGrid::Build(const std::vector<Vec4>& lights, uint32_t maxCellsPerAxis, uint32_t maxReferences)
{
    cells.clear();
    dims[0] = dims[1] = dims[2] = 0;
    droppedReferences = 0;
    if (lights.empty() || maxCellsPerAxis == 0) return;
    constexpr float kMax = std::numeric_limits<float>::max();
    float lo[3] = {kMax, kMax, kMax};
    float hi[3] = {-kMax, -kMax, -kMax};
    for (const Vec4& light : lights) {
        const float s[3] = {light.x, light.y, light.z}, r = std::max(light.w, 0.0f);
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], s[k] - r);
            hi[k] = std::max(hi[k], s[k] + r);
        }
    }
    min = Vec3(lo[0], lo[1], lo[2]);
    const float extent = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-3f});

    // First every run of cells along x that a light's sphere touches, counting each cell's lights on the way (a run adds
    // one at its first cell and takes it back after its last). Too many for the budget: larger cells, not fewer lights.
    size_t cellCount = 0, references = 0;
    for (uint32_t axis = maxCellsPerAxis;; axis /= 2) {
        cellSize = std::max(extent / static_cast<float>(axis), 0.25f);
        for (int k = 0; k < 3; ++k) {
            dims[k] = std::clamp(static_cast<uint32_t>(std::ceil((hi[k] - lo[k]) / cellSize)), 1u, axis);
        }
        cellCount = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
        m_counts.assign(cellCount + 1, 0);
        m_runs.clear();
        references = 0;
        for (size_t i = 0; i < lights.size(); ++i) {
            const float s[3] = {lights[i].x - lo[0], lights[i].y - lo[1], lights[i].z - lo[2]};
            const float r = std::max(lights[i].w, 0.0f) + cellSize * 1e-3f; // covers the shader's rounding
            const auto cell = [&](float at, int k) {
                return static_cast<uint32_t>(std::clamp(at / cellSize, 0.0f, static_cast<float>(dims[k] - 1)));
            };
            const auto distance = [&](uint32_t c, int k) { // from the centre to the slab of cells c
                const float from = static_cast<float>(c) * cellSize;
                return std::max({from - s[k], s[k] - (from + cellSize), 0.0f});
            };
            const uint32_t lastZ = cell(s[2] + r, 2), lastY = cell(s[1] + r, 1);
            for (uint32_t z = cell(s[2] - r, 2); z <= lastZ; ++z) {
                const float dz = distance(z, 2);
                for (uint32_t y = cell(s[1] - r, 1); y <= lastY; ++y) {
                    const float dy = distance(y, 1);
                    const float left = r * r - dz * dz - dy * dy;
                    if (left < 0.0f) continue;
                    const float half = std::sqrt(left);
                    const uint32_t first = cell(s[0] - half, 0), last = cell(s[0] + half, 0);
                    const uint32_t row = (z * dims[1] + y) * dims[0];
                    m_runs.push_back({row + first, last - first + 1, static_cast<uint32_t>(i)});
                    ++m_counts[row + first];
                    --m_counts[row + last + 1];
                    references += last - first + 1;
                }
            }
        }
        if (references <= maxReferences || axis == 1) break;
    }

    cells.resize(cellCount * 2 + std::min<size_t>(references, maxReferences));
    const uint32_t end = static_cast<uint32_t>(cells.size());
    uint32_t next = static_cast<uint32_t>(cellCount * 2), count = 0;
    for (size_t c = 0; c < cellCount; ++c) {
        count += m_counts[c]; // unsigned wrap undoes itself
        const uint32_t kept = std::min(count, end - next);
        cells[c * 2] = next;
        cells[c * 2 + 1] = kept;
        droppedReferences += count - kept;
        m_counts[c] = next; // from here on: where the cell's next light goes
        next += kept;
    }
    if (droppedReferences == 0) {
        for (const Run& run : m_runs) {
            for (uint32_t c = run.cell; c < run.cell + run.length; ++c) cells[m_counts[c]++] = run.light;
        }
        return;
    }
    for (const Run& run : m_runs) {
        for (uint32_t c = run.cell; c < run.cell + run.length; ++c) {
            if (m_counts[c] < cells[c * 2] + cells[c * 2 + 1]) cells[m_counts[c]++] = run.light;
        }
    }
}

} // namespace Hephaestus
