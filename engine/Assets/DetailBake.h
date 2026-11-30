#pragma once

#include "MeshAsset.h"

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
bool GenerateUniqueUvs(MeshData& mesh, uint32_t resolution, std::string& error);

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
};

// Bakes the original surface into maps over its second UV set (HasUniqueUvs must hold): the interpolated
// object-space normal, and ambient occlusion from cosine-weighted rays against the mesh itself (CPU, BakeBvh).
DetailMaps BakeDetailMaps(const MeshData& mesh, const DetailBakeSettings& settings = {});

// The object-space normal a map gives at a UV (bilinear, decoded); zero outside the charts.
Vec3 SampleDetailNormal(const DetailMaps& maps, float u, float v);

} // namespace Hephaestus
