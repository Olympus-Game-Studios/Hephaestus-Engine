#include "MeshLod.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cstddef>

namespace Hephaestus {

namespace {

constexpr float kCoarserMargin = 0.75f; // a coarser level must be this far under the threshold before it is taken

} // namespace

std::vector<MeshLodLevel> BuildMeshLods(const MeshData& data, std::vector<uint32_t>& indices, const MeshLodSettings& settings) {
    std::vector<MeshLodLevel> levels;
    const size_t originalCount = data.indices.size();
    if (data.vertices.empty() || originalCount / 3 < settings.minTriangles) return levels;
    std::vector<MeshData::Submesh> parts = data.submeshes;
    if (parts.empty()) parts.push_back({0, static_cast<uint32_t>(originalCount), 0, {}, data.bounds});

    const Vec3 extent(data.bounds.max.x - data.bounds.min.x, data.bounds.max.y - data.bounds.min.y,
                      data.bounds.max.z - data.bounds.min.z);
    const float size = std::max({extent.x, extent.y, extent.z, 1e-6f});
    const float maxError = settings.maxRelativeError * size;

    // Normals (3), colour (3) and the first UV set (2) sit next to each other in the vertex.
    static_assert(offsetof(Vertex, color) == offsetof(Vertex, normal) + 3 * sizeof(float), "vertex layout");
    static_assert(offsetof(Vertex, texCoord) == offsetof(Vertex, color) + 3 * sizeof(float), "vertex layout");
    const float weights[8] = {0.5f, 0.5f, 0.5f, 0.1f, 0.1f, 0.1f, 1.0f, 1.0f};
    const float* positions = data.vertices[0].pos;
    const float* attributes = data.vertices[0].normal;
    const unsigned int options = meshopt_SimplifyLockBorder | meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute;

    size_t previousCount = originalCount;
    float ratio = 1.0f;
    std::vector<uint32_t> simplified;
    for (uint32_t level = 0; level < settings.maxLevels; ++level) {
        ratio *= settings.reduction;
        MeshLodLevel lod;
        lod.indexOffset = static_cast<uint32_t>(indices.size());
        bool tooFar = false;
        for (const MeshData::Submesh& part : parts) {
            MeshData::Submesh out = part;
            out.indexOffset = static_cast<uint32_t>(indices.size());
            out.indexCount = 0;
            if (part.indexCount >= 3) {
                const size_t target = std::max<size_t>(3, static_cast<size_t>(part.indexCount * ratio) / 3 * 3);
                simplified.resize(part.indexCount);
                float error = 0.0f;
                const size_t count = meshopt_simplifyWithAttributes(
                    simplified.data(), data.indices.data() + part.indexOffset, part.indexCount, positions, data.vertices.size(),
                    sizeof(Vertex), attributes, sizeof(Vertex), weights, 8, nullptr, target, maxError, options, &error);
                // A part that cannot get under the error limit at all keeps its original triangles.
                const uint32_t* source = count > 0 ? simplified.data() : data.indices.data() + part.indexOffset;
                const size_t kept = count > 0 ? count : part.indexCount;
                tooFar |= error > maxError;
                lod.error = std::max(lod.error, error);
                const size_t at = indices.size();
                indices.insert(indices.end(), source, source + kept);
                meshopt_optimizeVertexCache(indices.data() + at, indices.data() + at, kept, data.vertices.size());
                out.indexCount = static_cast<uint32_t>(kept);
            }
            lod.submeshes.push_back(out);
        }
        lod.indexCount = static_cast<uint32_t>(indices.size()) - lod.indexOffset;
        // Stop when a level barely reduces the last one (locked borders, flat parts), or strays too far.
        if (tooFar || lod.indexCount > previousCount * 9 / 10) {
            indices.resize(lod.indexOffset);
            break;
        }
        previousCount = lod.indexCount;
        levels.push_back(std::move(lod));
    }
    return levels;
}

uint32_t SelectMeshLod(const std::vector<MeshLodLevel>& lods, float pixelsPerUnit, float maxPixelError, uint32_t current) {
    uint32_t level = 0;
    for (uint32_t i = 0; i < lods.size(); ++i) {
        const float pixels = lods[i].error * pixelsPerUnit;
        // Finer than or at the current level: the plain threshold; coarser: under the margin as well.
        const float limit = i + 1 <= current ? maxPixelError : maxPixelError * kCoarserMargin;
        if (pixels > limit) break;
        level = i + 1;
    }
    return level;
}

} // namespace Hephaestus
