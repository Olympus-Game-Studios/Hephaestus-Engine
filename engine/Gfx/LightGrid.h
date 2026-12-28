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
    Vec4 directionInner; // spot: direction, inner cone (full aperture); area: facing, half height
    Vec4 attenuation;    // constant, linear, quadratic; spot: outer cone; area: right axis, half width
    Vec4 shadow;         // x = tile, -1 unshadowed or -2 ray traced, y = strength, w = tan(half fov); z = one of the kinds below
};
static_assert(sizeof(GridLight) == 80);
// GridLight::shadow.z: a point light, a glowing object's (EmissiveLights.h), a point light that adds to baked light, a spot
// light, an area light.
inline constexpr float kGridPoint = 0.0f, kGridGlow = 0.75f, kGridBaked = 1.0f, kGridSpot = 2.0f, kGridArea = 3.0f;

// A sphere (xyz = centre, w = radius) that holds everything a spot light reaches; outerAngle is the full aperture.
Vec4 SpotLightBounds(const Vec3& position, const Vec3& direction, float range, float outerAngle);

// The light grid: a world-space grid over the reach of the frame's point and spot lights, each cell listing the lights
// whose sphere touches it, so a pixel only visits the lights that can reach it. World space (not view clusters) so every
// view of the frame (camera previews, probes) uses the same grid, and a moving camera does not change it.
struct LightGrid {
    Vec3 min;
    float cellSize = 1.0f;
    uint32_t dims[3] = {0, 0, 0};
    // Per cell (x fastest, then y, then z): the index in `cells` of its first light index, and its count; then the
    // light indices, ascending. Empty when there are no lights.
    std::vector<uint32_t> cells;
    uint32_t droppedReferences = 0;  // cell entries that did not fit maxReferences even in one cell

    // lights: xyz = centre, w = radius. At most maxCellsPerAxis cells along the longest side; fewer, larger cells when
    // the lists would not fit maxReferences. Keeps its storage between builds.
    void Build(const std::vector<Vec4>& lights, uint32_t maxCellsPerAxis, uint32_t maxReferences);

private:
    struct Run {
        uint32_t cell, length, light;
    };
    std::vector<Run> m_runs;
    std::vector<uint32_t> m_counts;
};

} // namespace Hephaestus
