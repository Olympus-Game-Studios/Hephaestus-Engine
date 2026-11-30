#include "LightGrid.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Hephaestus {

namespace {

const float* Sphere(const void* lights, size_t stride, size_t i) {
    return reinterpret_cast<const float*>(static_cast<const uint8_t*>(lights) + i * stride);
}

} // namespace

LightGrid BuildLightGrid(const void* lights, size_t stride, size_t count, uint32_t maxCellsPerAxis, uint32_t maxReferences) {
    LightGrid grid;
    if (count == 0 || maxCellsPerAxis == 0) return grid;
    float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float hi[3] = {-lo[0], -lo[1], -lo[2]};
    for (size_t i = 0; i < count; ++i) {
        const float* s = Sphere(lights, stride, i);
        const float r = std::max(s[3], 0.0f);
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], s[k] - r);
            hi[k] = std::max(hi[k], s[k] + r);
        }
    }
    const float extent = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-3f});
    grid.cellSize = std::max(extent / static_cast<float>(maxCellsPerAxis), 0.25f);
    for (int k = 0; k < 3; ++k) {
        grid.dims[k] = std::clamp(static_cast<uint32_t>(std::ceil((hi[k] - lo[k]) / grid.cellSize)), 1u, maxCellsPerAxis);
    }
    grid.min = Vec3(lo[0], lo[1], lo[2]);
    const size_t cellCount = static_cast<size_t>(grid.dims[0]) * grid.dims[1] * grid.dims[2];

    // Which cells each light's sphere touches: its box of cells, less the corners the sphere misses.
    std::vector<std::vector<uint32_t>> lists(cellCount);
    size_t references = 0;
    for (size_t i = 0; i < count; ++i) {
        const float* s = Sphere(lights, stride, i);
        const float r = std::max(s[3], 0.0f);
        int from[3], to[3];
        for (int k = 0; k < 3; ++k) {
            from[k] = std::clamp(static_cast<int>(std::floor((s[k] - r - lo[k]) / grid.cellSize)), 0, static_cast<int>(grid.dims[k]) - 1);
            to[k] = std::clamp(static_cast<int>(std::floor((s[k] + r - lo[k]) / grid.cellSize)), 0, static_cast<int>(grid.dims[k]) - 1);
        }
        for (int z = from[2]; z <= to[2]; ++z) {
            for (int y = from[1]; y <= to[1]; ++y) {
                for (int x = from[0]; x <= to[0]; ++x) {
                    const int c[3] = {x, y, z};
                    float d2 = 0.0f;  // squared distance from the centre to the cell's box
                    for (int k = 0; k < 3; ++k) {
                        const float cellLo = lo[k] + c[k] * grid.cellSize, cellHi = cellLo + grid.cellSize;
                        const float d = s[k] < cellLo ? cellLo - s[k] : s[k] > cellHi ? s[k] - cellHi : 0.0f;
                        d2 += d * d;
                    }
                    if (d2 > r * r) continue;
                    if (references >= maxReferences) {
                        ++grid.droppedReferences;
                        continue;
                    }
                    lists[(static_cast<size_t>(z) * grid.dims[1] + y) * grid.dims[0] + x].push_back(static_cast<uint32_t>(i));
                    ++references;
                }
            }
        }
    }
    grid.cells.resize(cellCount * 2 + references);
    uint32_t next = static_cast<uint32_t>(cellCount * 2);
    for (size_t c = 0; c < cellCount; ++c) {
        grid.cells[c * 2] = next;
        grid.cells[c * 2 + 1] = static_cast<uint32_t>(lists[c].size());
        std::copy(lists[c].begin(), lists[c].end(), grid.cells.begin() + next);
        next += static_cast<uint32_t>(lists[c].size());
    }
    return grid;
}

} // namespace Hephaestus
