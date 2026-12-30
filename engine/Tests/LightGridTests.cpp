#include "Gfx/LightGrid.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <vector>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

// The lists the grid must give at least: every cell's box against every light's sphere.
bool ListsEveryTouch(const LightGrid& grid, const std::vector<Vec4>& lights)
{
    for (uint32_t z = 0; z < grid.dims[2]; ++z)
        for (uint32_t y = 0; y < grid.dims[1]; ++y)
            for (uint32_t x = 0; x < grid.dims[0]; ++x) {
                const uint32_t* cell = &grid.cells[((size_t(z) * grid.dims[1] + y) * grid.dims[0] + x) * 2];
                const auto from = grid.cells.begin() + cell[0], to = from + cell[1];
                if (!std::is_sorted(from, to) || std::adjacent_find(from, to) != to) return false;
                for (uint32_t i = 0; i < lights.size(); ++i) {
                    const auto axis = [&](float at, float corner, uint32_t c) {
                        const float lo = corner + float(c) * grid.cellSize;
                        const float d = std::max({lo - at, at - (lo + grid.cellSize), 0.0f});
                        return d * d;
                    };
                    const float d2 = axis(lights[i].x, grid.min.x, x) + axis(lights[i].y, grid.min.y, y) + axis(lights[i].z, grid.min.z, z);
                    if (d2 <= lights[i].w * lights[i].w && !std::binary_search(from, to, i)) return false;
                }
            }
    return true;
}

} // namespace

int main() {
    bool pass = true;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> place(-60.0f, 60.0f), reach(1.0f, 12.0f);
    std::vector<Vec4> lights(400);
    for (Vec4& l : lights) {
        l.x = place(rng);
        l.y = place(rng) * 0.1f;
        l.z = place(rng);
        l.w = reach(rng);
    }
    const auto start = std::chrono::steady_clock::now();
    LightGrid grid;
    grid.Build(lights, 32, 1u << 18);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const size_t cellCount = static_cast<size_t>(grid.dims[0]) * grid.dims[1] * grid.dims[2];
    std::cout << "LightGrid::Build: " << lights.size() << " lights, " << grid.dims[0] << "x" << grid.dims[1] << "x" << grid.dims[2]
              << " cells of " << grid.cellSize << " m, " << grid.cells.size() - cellCount * 2 << " references, " << ms << " ms\n";
    pass &= Check(grid.dims[0] <= 32 && grid.dims[1] <= 32 && grid.dims[2] <= 32 && cellCount > 0, "the grid stays in its size");
    pass &= Check(grid.droppedReferences == 0, "nothing is dropped under the budget");

    // Every point a light reaches finds that light in its cell; most cells list few lights.
    std::uniform_real_distribution<float> any(-70.0f, 70.0f);
    size_t checked = 0, missing = 0, listed = 0;
    for (int n = 0; n < 20000; ++n) {
        const float p[3] = {any(rng), any(rng) * 0.15f, any(rng)};
        int c[3];
        bool inside = true;
        const float lo[3] = {grid.min.x, grid.min.y, grid.min.z};
        for (int k = 0; k < 3; ++k) {
            c[k] = static_cast<int>(std::floor((p[k] - lo[k]) / grid.cellSize));
            inside &= c[k] >= 0 && c[k] < static_cast<int>(grid.dims[k]);
        }
        std::vector<uint32_t> cell;
        if (inside) {
            const size_t index = (static_cast<size_t>(c[2]) * grid.dims[1] + c[1]) * grid.dims[0] + c[0];
            cell.assign(grid.cells.begin() + grid.cells[index * 2], grid.cells.begin() + grid.cells[index * 2] + grid.cells[index * 2 + 1]);
        }
        listed += cell.size();
        for (uint32_t i = 0; i < lights.size(); ++i) {
            const Vec4& l = lights[i];
            const float dx = p[0] - l.x, dy = p[1] - l.y, dz = p[2] - l.z;
            if (dx * dx + dy * dy + dz * dz > l.w * l.w) continue;
            ++checked;
            if (std::find(cell.begin(), cell.end(), i) == cell.end()) ++missing;
        }
    }
    std::cout << "  " << checked << " lit samples, " << missing << " missed; " << static_cast<double>(listed) / 20000.0
              << " lights listed per sample on average (of " << lights.size() << ")\n";
    pass &= Check(checked > 1000 && missing == 0, "every light that reaches a point is in its cell");

    pass &= Check(ListsEveryTouch(grid, lights), "every cell lists each light that touches it once, in order");

    // Over budget the cells grow and no light is lost; only a budget below one entry per light drops, and counts it.
    LightGrid tight;
    tight.Build(lights, 32, 2000);
    pass &= Check(tight.droppedReferences == 0 && tight.cellSize > grid.cellSize && ListsEveryTouch(tight, lights),
                  "a full grid uses larger cells");
    tight.Build(lights, 32, 100);
    pass &= Check(tight.droppedReferences == 300 && tight.cells.size() == 102, "what cannot fit is counted");

    // Its storage is kept: an earlier build leaves nothing behind.
    tight.Build(lights, 32, 1u << 18);
    pass &= Check(tight.cells == grid.cells, "a build does not depend on the one before");
    tight.Build({}, 32, 100);
    pass &= Check(tight.cells.empty(), "no lights, no grid");

    // A spot light's sphere holds its whole cone.
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f), aperture(0.05f, 3.1f);
    size_t outside = 0, smaller = 0;
    for (int n = 0; n < 20000; ++n) {
        const Vec3 at(place(rng), place(rng), place(rng)), axis(unit(rng), unit(rng), unit(rng));
        const float range = reach(rng), angle = aperture(rng);
        const Vec4 sphere = SpotLightBounds(at, axis, range, angle);
        smaller += sphere.w < range;
        const Vec3 to(unit(rng), unit(rng), unit(rng));
        const float axisLength = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
        const float toLength = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
        const float cosine = (axis.x * to.x + axis.y * to.y + axis.z * to.z) / (axisLength * toLength);
        if (!(cosine >= std::cos(angle * 0.5f))) continue;
        const float scale = range / toLength; // the far end of the cone is the worst case, with its tip
        const float dx = at.x + to.x * scale - sphere.x, dy = at.y + to.y * scale - sphere.y, dz = at.z + to.z * scale - sphere.z;
        const float tx = at.x - sphere.x, ty = at.y - sphere.y, tz = at.z - sphere.z;
        const float limit = sphere.w * sphere.w * 1.0001f + 1e-4f;
        outside += dx * dx + dy * dy + dz * dz > limit || tx * tx + ty * ty + tz * tz > limit;
    }
    pass &= Check(outside == 0 && smaller > 5000, "a spot light's sphere holds its cone");

    std::cout << (pass ? "LightGridTests passed\n" : "LightGridTests FAILED\n");
    return pass ? 0 : 1;
}
