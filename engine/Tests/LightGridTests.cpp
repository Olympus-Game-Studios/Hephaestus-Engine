#include "Gfx/LightGrid.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <random>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

struct Light {
    float position[3];
    float range;
    float rest[20];  // the renderer's records carry colour, direction and so on after these (96 bytes in all)
};

} // namespace

int main() {
    bool pass = true;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> place(-60.0f, 60.0f), reach(1.0f, 12.0f);
    std::vector<Light> lights(400);
    for (Light& l : lights) {
        l = {};
        l.position[0] = place(rng);
        l.position[1] = place(rng) * 0.1f;
        l.position[2] = place(rng);
        l.range = reach(rng);
    }
    const auto start = std::chrono::steady_clock::now();
    const LightGrid grid = BuildLightGrid(lights.data(), sizeof(Light), lights.size(), 32, 1u << 18);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const size_t cellCount = static_cast<size_t>(grid.dims[0]) * grid.dims[1] * grid.dims[2];
    std::cout << "BuildLightGrid: " << lights.size() << " lights, " << grid.dims[0] << "x" << grid.dims[1] << "x" << grid.dims[2]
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
            const Light& l = lights[i];
            const float dx = p[0] - l.position[0], dy = p[1] - l.position[1], dz = p[2] - l.position[2];
            if (dx * dx + dy * dy + dz * dz > l.range * l.range) continue;
            ++checked;
            if (std::find(cell.begin(), cell.end(), i) == cell.end()) ++missing;
        }
    }
    std::cout << "  " << checked << " lit samples, " << missing << " missed; " << static_cast<double>(listed) / 20000.0
              << " lights listed per sample on average (of " << lights.size() << ")\n";
    pass &= Check(checked > 1000 && missing == 0, "every light that reaches a point is in its cell");

    // Over budget, references are dropped and counted rather than overrunning.
    const LightGrid tight = BuildLightGrid(lights.data(), sizeof(Light), lights.size(), 32, 100);
    pass &= Check(tight.droppedReferences > 0 && tight.cells.size() == static_cast<size_t>(tight.dims[0]) * tight.dims[1] * tight.dims[2] * 2 + 100,
                  "a full grid counts what it drops");
    pass &= Check(BuildLightGrid(lights.data(), sizeof(Light), 0, 32, 100).cells.empty(), "no lights, no grid");

    std::cout << (pass ? "LightGridTests passed\n" : "LightGridTests FAILED\n");
    return pass ? 0 : 1;
}
