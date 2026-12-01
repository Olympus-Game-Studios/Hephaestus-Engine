#pragma once

#include "MeshAsset.h"
#include "MeshLod.h"

#include <filesystem>

#include <cstdint>
#include <string>
#include <vector>

namespace Hephaestus {

// Surface detail baking (AG2): maps that carry the original surface onto its decimated levels (MeshLod.h). Levels
// keep the original's vertices and so its second UV set, so one object-space map serves every level of a rigid mesh.

// True when the mesh's second UV set (Vertex::lightmapUV) can carry baked maps: inside [0, 1], not all at one
// point, and no two triangles covering the same texels (checked on a coarse grid).
bool HasUniqueUvs(const MeshData& mesh);

// Gives the mesh a unique, non-overlapping second UV set with xatlas for a `resolution`-square map, splitting
// vertices along chart seams. Triangles keep their order, so submesh ranges stay valid. Run it before building
// levels. False (mesh unchanged) when xatlas cannot unwrap it into one map.
// Where an unwrap's time goes (milliseconds), for profiling: xatlas reading the mesh, cutting it into charts,
// packing the charts, and writing the new vertices.
struct UnwrapTimings {
    double addMesh = 0.0, charts = 0.0, pack = 0.0, output = 0.0;
    uint32_t chunks = 1;          // pieces the mesh was charted in (in parallel)
};

// Meshes over `chunkTriangles` are charted in slabs, in parallel (0 = one piece).
inline constexpr uint32_t kUnwrapChunkTriangles = 16384;
// `sourceVertex`, when given, receives the original vertex each new one was made from.
bool GenerateUniqueUvs(MeshData& mesh, uint32_t resolution, std::string& error,
                       std::vector<uint32_t>* sourceVertex = nullptr, UnwrapTimings* timings = nullptr,
                       uint32_t chunkTriangles = kUnwrapChunkTriangles);

struct DetailBakeSettings {
    uint32_t resolution = 512;
    uint32_t aoRays = 32;          // 0 skips ambient occlusion
    float aoDistance = 0.2f;       // as a share of the mesh's size: how far occluders count
    uint32_t dilate = 4;           // texels the charts are grown by, so filtering at their edges stays on the surface
    uint32_t threads = 0;          // 0 = the machine's
};

struct DetailMaps {
    uint32_t resolution = 0;
    std::vector<uint8_t> normals;   // RGBA8, object-space normal * 0.5 + 0.5, alpha 255 where the surface is
    std::vector<uint8_t> occlusion; // R8, 255 = open; empty when not baked
    uint32_t coveredTexels = 0;
    // Where the bake's time went (milliseconds): finding which triangle covers each texel, tracing (normals and
    // occlusion), and growing the charts' edges.
    double rasterMs = 0.0, traceMs = 0.0, dilateMs = 0.0;
};

// Bakes the original surface into maps over its second UV set (HasUniqueUvs must hold): the interpolated
// object-space normal, and ambient occlusion from cosine-weighted rays against the mesh itself (CPU, BakeBvh).
DetailMaps BakeDetailMaps(const MeshData& mesh, const DetailBakeSettings& settings = {});

// The object-space normal a map gives at a UV (bilinear, decoded); zero outside the charts.
Vec3 SampleDetailNormal(const DetailMaps& maps, float u, float v);

// Surface detail as derived data, for a model whose Optimise settings keep it (MeshLodSettings::detail): gives
// `mesh` a unique second UV set when it has none (the unwrap is cached, so `mesh` comes out the same every time) and
// bakes its maps into PNG files in the cache. Run it before GetMeshLods, which then builds levels over the result.
// The editor makes and stores them as models load; builds prepare them (the game's --cook-mesh-lods).
struct SurfaceDetailFiles {
    std::filesystem::path normals;   // RGBA8 object-space normals over the second UV set
    std::filesystem::path unwrap;    // the cached second UV set, when the mesh had none of its own
    std::filesystem::path choice;    // the automatic decision, kept whether or not it baked
    bool fromCache = false;
};
// What the automatic choice measured and decided (kept beside the maps, shown in the editor).
struct SurfaceDetailChoice {
    bool bake = false;
    uint32_t resolution = 0;
    float shadingShare = 0.0f;   // how many times larger the levels' error is with shading counted than shape alone
    uint64_t geometryBytes = 0;  // the original's vertex and index memory
    uint64_t mapBytes = 0;       // the normal map's memory, mips included, uncompressed
    std::string reason;
};
// Measures a mesh for surface detail: builds its levels with and without the maps carrying the shading and compares
// their errors, sizes the maps from its triangle density, and weighs map memory against the geometry's.
SurfaceDetailChoice ChooseSurfaceDetail(const MeshData& mesh, const MeshLodSettings& settings);
// `settings` comes back resolved (bakeDetail, detailResolution) for GetMeshLods; `choice` reports the decision.
bool PrepareSurfaceDetail(MeshData& mesh, MeshLodSettings& settings, DerivedDataCache* cache, bool store,
                          SurfaceDetailFiles& out, std::string& error, SurfaceDetailChoice* choice = nullptr);

} // namespace Hephaestus
