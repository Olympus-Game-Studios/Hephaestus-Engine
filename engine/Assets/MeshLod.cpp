#include "MeshLod.h"

#include "DerivedDataCache.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace Hephaestus {

namespace {

constexpr float kCoarserMargin = 0.75f; // a coarser level must be this far under the threshold before it is taken
// Bump when BuildMeshLods would make different levels from the same input, so cached ones are made again.
constexpr uint32_t kLodFormat = 5; // 2: identical vertices joined; 3: attribute weights scale with the mesh; 4: chunked unwrap; 5: normal-only detail
constexpr uint32_t kMagic = 0x444F4C48; // "HLOD"

struct Hash {
    uint64_t value = 1469598103934665603ull; // FNV-1a
    void Add(const void* data, size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) value = (value ^ bytes[i]) * 1099511628211ull;
    }
    template <typename T> void Add(const T& v) { Add(&v, sizeof v); }
};

template <typename T> void Put(std::vector<uint8_t>& out, const T& v) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), bytes, bytes + sizeof v);
}

template <typename T> bool Take(const std::vector<uint8_t>& in, size_t& at, T& v) {
    if (in.size() - at < sizeof v || at > in.size()) return false;
    std::memcpy(&v, in.data() + at, sizeof v);
    at += sizeof v;
    return true;
}

} // namespace

std::vector<MeshLodLevel> BuildMeshLods(const MeshData& data, std::vector<uint32_t>& indices, const MeshLodSettings& settings) {
    std::vector<MeshLodLevel> levels;
    const size_t originalCount = data.indices.size();
    if (!settings.enabled || data.vertices.empty() || originalCount / 3 < settings.minTriangles) return levels;
    std::vector<MeshData::Submesh> parts = data.submeshes;
    if (parts.empty()) parts.push_back({0, static_cast<uint32_t>(originalCount), 0, {}, data.bounds});

    // The mesh's size from its vertices (not data.bounds, which an importer may leave empty), so every caller and the
    // build's cook agree.
    float lo[3] = {data.vertices[0].pos[0], data.vertices[0].pos[1], data.vertices[0].pos[2]};
    float hi[3] = {lo[0], lo[1], lo[2]};
    for (const Vertex& v : data.vertices) {
        for (int a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], v.pos[a]);
            hi[a] = std::max(hi[a], v.pos[a]);
        }
    }
    const float size = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-6f});
    const float maxError = settings.maxRelativeError * size;

    // Normals (3), colour (3) and the first UV set (2) sit next to each other in the vertex.
    static_assert(offsetof(Vertex, color) == offsetof(Vertex, normal) + 3 * sizeof(float), "vertex layout");
    static_assert(offsetof(Vertex, texCoord) == offsetof(Vertex, color) + 3 * sizeof(float), "vertex layout");
    // The error is in mesh units (ErrorAbsolute), so attribute weights scale with the mesh: a texture shifted by a whole
    // UV unit counts as far as the mesh is large, and the level's error (which picks it on screen) includes shading.
    // With surface detail the maps restore the normals, so they barely hold a level back.
    const float normalWeight = settings.bakeDetail ? 0.05f : 0.5f;
    const float w[8] = {normalWeight, normalWeight, normalWeight, 0.1f, 0.1f, 0.1f, 1.0f, 1.0f};
    float weights[8];
    for (int i = 0; i < 8; ++i) weights[i] = w[i] * size;
    const float* positions = data.vertices[0].pos;
    const float* attributes = data.vertices[0].normal;
    const unsigned int options = meshopt_SimplifyLockBorder | meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute;

    // Exported models often give every triangle its own three vertices. Identical vertices are joined (each to the
    // first of its kind in the buffer) so the simplifier sees connected surfaces; levels still index the original buffer.
    std::vector<uint32_t> remap(data.vertices.size());
    const size_t unique = meshopt_generateVertexRemap(remap.data(), data.indices.data(), originalCount, data.vertices.data(),
                                                      data.vertices.size(), sizeof(Vertex));
    std::vector<uint32_t> firstOfKind(unique, ~0u);
    for (uint32_t v = 0; v < remap.size(); ++v) {
        if (remap[v] != ~0u && firstOfKind[remap[v]] == ~0u) firstOfKind[remap[v]] = v;
    }
    std::vector<uint32_t> welded(originalCount);
    for (size_t i = 0; i < originalCount; ++i) welded[i] = firstOfKind[remap[data.indices[i]]];

    // Skinned: vertices blending between bones stay put, so joints keep the geometry that bends.
    std::vector<unsigned char> locked;
    if (settings.skinned) {
        locked.resize(data.vertices.size());
        for (size_t v = 0; v < data.vertices.size(); ++v) locked[v] = data.vertices[v].lightmapUV[0] < 0.9f ? 1 : 0;
    }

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
            const bool keep = std::find(settings.protectedSlots.begin(), settings.protectedSlots.end(), part.materialSlot) !=
                              settings.protectedSlots.end();
            if (keep && part.indexCount >= 3) {
                // Protected: the original's triangles, at every level.
                const size_t at = indices.size();
                indices.insert(indices.end(), welded.begin() + part.indexOffset, welded.begin() + part.indexOffset + part.indexCount);
                out.indexCount = static_cast<uint32_t>(indices.size() - at);
            } else if (part.indexCount >= 3) {
                const size_t target = std::max<size_t>(3, static_cast<size_t>(part.indexCount * ratio) / 3 * 3);
                simplified.resize(part.indexCount);
                float error = 0.0f;
                const size_t count = meshopt_simplifyWithAttributes(
                    simplified.data(), welded.data() + part.indexOffset, part.indexCount, positions, data.vertices.size(),
                    sizeof(Vertex), attributes, sizeof(Vertex), weights, 8, locked.empty() ? nullptr : locked.data(), target,
                    maxError, options, &error);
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

std::string MeshLodCacheKey(const MeshData& data, const MeshLodSettings& settings) {
    Hash h;
    h.Add(kLodFormat);
    h.Add(static_cast<uint32_t>(MESHOPTIMIZER_VERSION));
    h.Add(settings.enabled);
    h.Add(settings.reduction);
    h.Add(settings.maxLevels);
    h.Add(settings.minTriangles);
    h.Add(settings.maxRelativeError);
    h.Add(settings.detail);
    h.Add(settings.detailResolution);
    h.Add(settings.bakeDetail);
    h.Add(settings.skinned);
    for (int slot : settings.protectedSlots) h.Add(slot);
    h.Add(data.vertices.size());
    if (!data.vertices.empty()) h.Add(data.vertices.data(), data.vertices.size() * sizeof(Vertex));
    h.Add(data.indices.size());
    if (!data.indices.empty()) h.Add(data.indices.data(), data.indices.size() * sizeof(uint32_t));
    for (const MeshData::Submesh& part : data.submeshes) {
        h.Add(part.indexOffset);
        h.Add(part.indexCount);
        h.Add(part.materialSlot);
    }
    char key[32];
    std::snprintf(key, sizeof key, "meshlod/%016llx", static_cast<unsigned long long>(h.value));
    return key;
}

std::vector<uint8_t> EncodeMeshLods(const std::vector<MeshLodLevel>& lods, const std::vector<uint32_t>& indices,
                                    size_t originalIndexCount) {
    std::vector<uint8_t> out;
    Put(out, kMagic);
    Put(out, kLodFormat);
    Put(out, static_cast<uint32_t>(lods.size()));
    const uint32_t extra = static_cast<uint32_t>(indices.size() - std::min(indices.size(), originalIndexCount));
    Put(out, extra);
    for (const MeshLodLevel& lod : lods) {
        Put(out, lod.error);
        Put(out, lod.indexOffset);
        Put(out, lod.indexCount);
        Put(out, static_cast<uint32_t>(lod.submeshes.size()));
        for (const MeshData::Submesh& part : lod.submeshes) {
            Put(out, part.indexOffset);
            Put(out, part.indexCount);
        }
    }
    const size_t at = out.size();
    out.resize(at + extra * sizeof(uint32_t));
    if (extra) std::memcpy(out.data() + at, indices.data() + originalIndexCount, extra * sizeof(uint32_t));
    return out;
}

bool DecodeMeshLods(const std::vector<uint8_t>& bytes, const MeshData& data, std::vector<MeshLodLevel>& lods,
                    std::vector<uint32_t>& indices) {
    const size_t original = data.indices.size();
    std::vector<MeshData::Submesh> parts = data.submeshes;
    if (parts.empty()) parts.push_back({0, static_cast<uint32_t>(original), 0, {}, data.bounds});
    size_t at = 0;
    uint32_t magic = 0, format = 0, count = 0, extra = 0;
    if (!Take(bytes, at, magic) || !Take(bytes, at, format) || !Take(bytes, at, count) || !Take(bytes, at, extra) ||
        magic != kMagic || format != kLodFormat || count > 16) {
        return false;
    }
    const uint64_t end = original + extra;
    std::vector<MeshLodLevel> levels(count);
    for (MeshLodLevel& lod : levels) {
        uint32_t partCount = 0;
        if (!Take(bytes, at, lod.error) || !Take(bytes, at, lod.indexOffset) || !Take(bytes, at, lod.indexCount) ||
            !Take(bytes, at, partCount) || partCount != parts.size() || lod.indexOffset < original ||
            uint64_t(lod.indexOffset) + lod.indexCount > end) {
            return false;
        }
        for (const MeshData::Submesh& source : parts) {
            MeshData::Submesh part = source; // the original's material and name
            if (!Take(bytes, at, part.indexOffset) || !Take(bytes, at, part.indexCount) || part.indexOffset < lod.indexOffset ||
                uint64_t(part.indexOffset) + part.indexCount > uint64_t(lod.indexOffset) + lod.indexCount) {
                return false;
            }
            lod.submeshes.push_back(part);
        }
    }
    if (bytes.size() - at != extra * sizeof(uint32_t)) return false;
    const size_t vertexCount = data.vertices.size();
    const auto* tail = reinterpret_cast<const uint32_t*>(bytes.data() + at);
    std::vector<uint32_t> appended(extra);
    if (extra) std::memcpy(appended.data(), tail, extra * sizeof(uint32_t));
    if (std::any_of(appended.begin(), appended.end(), [&](uint32_t i) { return i >= vertexCount; })) return false;
    indices.resize(original);
    indices.insert(indices.end(), appended.begin(), appended.end());
    lods = std::move(levels);
    return true;
}

std::vector<MeshLodLevel> GetMeshLods(const MeshData& data, std::vector<uint32_t>& indices, const MeshLodSettings& settings,
                                      DerivedDataCache* cache, bool store, MeshLodSource* source) {
    if (source) *source = MeshLodSource::None;
    if (!settings.enabled || data.vertices.empty() || data.indices.size() / 3 < settings.minTriangles) return {};
    const bool cached = cache && cache->HasRoot();
    const std::string key = cached ? MeshLodCacheKey(data, settings) : std::string();
    std::vector<uint8_t> bytes;
    std::vector<MeshLodLevel> lods;
    if (cached && cache->Load(key, bytes) && DecodeMeshLods(bytes, data, lods, indices)) {
        if (source) *source = MeshLodSource::Cache;
        return lods;
    }
    indices.resize(data.indices.size());
    lods = BuildMeshLods(data, indices, settings);
    if (source) *source = MeshLodSource::Built;
    if (cached && store) cache->Store(key, EncodeMeshLods(lods, indices, data.indices.size()));
    return lods;
}

float MeshDetailPixels(const std::string& name) {
    if (name == "Original") return 0.0f;
    if (name == "Fine") return 0.5f;
    if (name == "Balanced") return 1.0f;
    if (name == "Fast") return 2.0f;
    return -1.0f;
}

MeshData SkinnedLodInput(const std::vector<SkinnedVertex>& vertices, const std::vector<uint32_t>& indices,
                         const std::vector<MeshData::Submesh>& submeshes) {
    MeshData data;
    data.vertices.resize(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        const SkinnedVertex& s = vertices[i];
        Vertex& v = data.vertices[i];
        std::memcpy(v.pos, s.pos, sizeof v.pos);
        std::memcpy(v.normal, s.normal, sizeof v.normal);
        std::memcpy(v.color, s.color, sizeof v.color);
        std::memcpy(v.texCoord, s.texCoord, sizeof v.texCoord);
        v.lightmapUV[0] = std::max({s.weights[0], s.weights[1], s.weights[2], s.weights[3]});
        v.lightmapUV[1] = 0.0f;
    }
    data.indices = indices;
    data.submeshes = submeshes;
    return data;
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
