#pragma once

#include "MeshAsset.h"

#include <cstdint>
#include <string>
#include <vector>

class DerivedDataCache;

namespace Hephaestus {

// Automatic decimation (AG1): coarser levels of a static mesh made with meshoptimizer, chosen at draw time by how
// many pixels their error covers on screen. The source mesh is never changed. A model's own settings are in its
// .hpmesh (MeshSettings::LoadLodSettings), edited in the Inspector's Optimise section.
struct MeshLodSettings {
    bool enabled = true;          // false keeps only the original geometry
    float reduction = 0.5f;       // each level keeps this share of the previous level's triangles
    uint32_t maxLevels = 4;
    uint32_t minTriangles = 512;  // meshes smaller than this keep only their original geometry
    float maxRelativeError = 0.05f; // the chain stops where a level strays more than this share of the mesh's size
    // Surface detail (DetailBake.h): the original's normals and occlusion baked into maps the simpler versions draw
    // with. Automatic bakes them where measurement shows the levels' error is mostly shading, and the maps cost less
    // memory than the geometry they let the levels drop.
    enum class SurfaceDetail : uint8_t { Automatic, On, Off };
    SurfaceDetail detail = SurfaceDetail::Automatic;
    uint32_t detailResolution = 0; // 0 = chosen from the mesh's density
    // Resolved by PrepareSurfaceDetail: the maps carry the shading, so levels are simplified by shape and texture
    // coordinates and no longer held back by normals.
    bool bakeDetail = false;
    // Material slots whose parts keep every triangle in every level (a face, a logo, a cockpit), so the rest of the
    // model simplifies around them; their borders stay where they are.
    std::vector<int> protectedSlots;
    // Skinned input (SkinnedLodInput): each vertex's largest bone weight rides in lightmapUV[0], and vertices that
    // blend between bones (around joints) are locked, so levels keep the geometry that bends and simplify the rigid rest.
    bool skinned = false;

    bool operator==(const MeshLodSettings&) const = default;
};

// Appends the levels' indices to `indices` (which holds the original's, all of `data`'s) and returns the levels,
// finest first. Each level is simplified from the original, one submesh at a time with its border locked, so
// material boundaries and open edges keep their shape; normals, colours and UVs weigh in so seams and shading hold.
// Empty when the mesh is too small, the settings turn levels off, or no level reduces it enough to be worth drawing.
std::vector<MeshLodLevel> BuildMeshLods(const MeshData& data, std::vector<uint32_t>& indices,
                                        const MeshLodSettings& settings = {});

// The level to draw: 0 is the original, n is lods[n - 1]. pixelsPerUnit: screen pixels per mesh unit at the mesh
// (projection scale * object scale / distance). A level is used while its error covers at most maxPixelError
// pixels; moving to a coarser level needs a margin below that, so a mesh at the threshold does not flicker.
uint32_t SelectMeshLod(const std::vector<MeshLodLevel>& lods, float pixelsPerUnit, float maxPixelError, uint32_t current);

// Project Settings > Rendering > Mesh Detail (game.ini mesh_detail): "Original" (0, no simpler versions), "Fine" (half
// a pixel, the default), "Balanced" (one) or "Fast" (two); the largest error in pixels a simpler version may show.
// Negative for an unknown name.
float MeshDetailPixels(const std::string& name);

// A skinned mesh as BuildMeshLods input (settings.skinned): position, normal, colour and UV, with the vertex's largest
// bone weight in lightmapUV[0]. Levels index the skinned vertex buffer the same way.
MeshData SkinnedLodInput(const std::vector<SkinnedVertex>& vertices, const std::vector<uint32_t>& indices,
                         const std::vector<MeshData::Submesh>& submeshes);

// Levels as derived data: built once for a mesh's geometry and settings, then read back. The editor stores them in
// the project's cache as meshes load; a build prepares every packaged model's (the game's --cook-mesh-lods) so
// players never build them. The key changes with the geometry, the settings and the simplifier's version.
std::string MeshLodCacheKey(const MeshData& data, const MeshLodSettings& settings);
std::vector<uint8_t> EncodeMeshLods(const std::vector<MeshLodLevel>& lods, const std::vector<uint32_t>& indices,
                                    size_t originalIndexCount);
// Restores what BuildMeshLods returned and appended; false (and nothing changed) for data that does not fit `data`.
bool DecodeMeshLods(const std::vector<uint8_t>& bytes, const MeshData& data, std::vector<MeshLodLevel>& lods,
                    std::vector<uint32_t>& indices);

enum class MeshLodSource { None, Cache, Built };
// BuildMeshLods through the cache: read from `cache` when it has them, otherwise built (and stored when `store`).
std::vector<MeshLodLevel> GetMeshLods(const MeshData& data, std::vector<uint32_t>& indices, const MeshLodSettings& settings,
                                      DerivedDataCache* cache, bool store, MeshLodSource* source = nullptr);

} // namespace Hephaestus
