#pragma once

#include "../Core/Math.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Hephaestus {

// A light as the surface shaders read it (shaders/triangle.frag GridLight).
struct GridLight {
    Vec4 positionRange;
    Vec4 colorIntensity;
    Vec4 directionInner; // spot: direction, inner cone (full aperture)
    Vec4 attenuation;    // constant, linear, quadratic; spot: outer cone
    Vec4 shadow;         // x = tile, -1 unshadowed or -2 ray traced, y = strength, w = tan(half fov); z = 0 point, 1 point that adds to baked light, 2 spot
};
static_assert(sizeof(GridLight) == 80);

// Adaptive Lighting's light grid: a world-space grid over the reach of the frame's point and spot lights, each cell
// listing the lights whose sphere touches it, so a pixel only visits the lights that can reach it. World space (not
// view clusters) so every view of the frame (camera previews, probes) can use the same grid.
struct LightGrid {
    Vec3 min;
    float cellSize = 1.0f;
    uint32_t dims[3] = {0, 0, 0};
    // Per cell (x fastest, then y, then z): the index in `cells` of its first light index, and its count; then the
    // light indices. Empty when there are no lights.
    std::vector<uint32_t> cells;
    uint32_t droppedReferences = 0;  // cell entries left out over maxReferences
};

// `lights` points at `count` records `stride` bytes apart whose first four floats are position (xyz) and range.
// The grid is at most maxCellsPerAxis cells along its longest side.
LightGrid BuildLightGrid(const void* lights, size_t stride, size_t count, uint32_t maxCellsPerAxis, uint32_t maxReferences);

} // namespace Hephaestus
