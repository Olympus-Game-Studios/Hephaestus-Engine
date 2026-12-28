#pragma once

#include "MeshAsset.h"

#include <cstdint>
#include <vector>

namespace Hephaestus {

// Automatic decimation (AG1): coarser levels of a static mesh made with meshoptimizer, chosen at draw time by how
// many pixels their error covers on screen. The source mesh is never changed.
struct MeshLodSettings {
    float reduction = 0.5f;       // each level keeps this share of the previous level's triangles
    uint32_t maxLevels = 4;
    uint32_t minTriangles = 512;  // meshes smaller than this keep only their original geometry
    float maxRelativeError = 0.05f; // the chain stops where a level strays more than this share of the mesh's size
};

// Appends the levels' indices to `indices` (which holds the original's, all of `data`'s) and returns the levels,
// finest first. Each level is simplified from the original, one submesh at a time with its border locked, so
// material boundaries and open edges keep their shape; normals, colours and UVs weigh in so seams and shading hold.
// Empty when the mesh is too small or no level reduces it enough to be worth drawing.
std::vector<MeshLodLevel> BuildMeshLods(const MeshData& data, std::vector<uint32_t>& indices,
                                        const MeshLodSettings& settings = {});

// The level to draw: 0 is the original, n is lods[n - 1]. pixelsPerUnit: screen pixels per mesh unit at the mesh
// (projection scale * object scale / distance). A level is used while its error covers at most maxPixelError
// pixels; moving to a coarser level needs a margin below that, so a mesh at the threshold does not flicker.
uint32_t SelectMeshLod(const std::vector<MeshLodLevel>& lods, float pixelsPerUnit, float maxPixelError, uint32_t current);

} // namespace Hephaestus
