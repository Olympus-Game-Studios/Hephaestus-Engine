#include "Assets/MeshLod.h"
#include "Assets/DerivedDataCache.h"
#include "Assets/DetailBake.h"
#include "Assets/MeshSettings.h"
#include "Assets/ModelImporter.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <cmath>
#include <iostream>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

// A bumpy sphere of radius 1 in two halves with different materials (a material boundary around the equator).
MeshData BumpySphere(int rings, int segments) {
    MeshData mesh;
    for (int r = 0; r <= rings; ++r) {
        const float v = static_cast<float>(r) / rings, theta = v * 3.14159265f;
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / segments, phi = u * 6.2831853f;
            const float radius = 1.0f + 0.02f * std::sin(phi * 7.0f) * std::sin(theta * 5.0f);
            Vertex vertex{};
            const float n[3] = {std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)};
            for (int k = 0; k < 3; ++k) {
                vertex.pos[k] = n[k] * radius;
                vertex.normal[k] = n[k];
                vertex.color[k] = 1.0f;
            }
            vertex.texCoord[0] = u;
            vertex.texCoord[1] = v;
            mesh.vertices.push_back(vertex);
        }
    }
    for (int half = 0; half < 2; ++half) {
        MeshData::Submesh part;
        part.indexOffset = static_cast<uint32_t>(mesh.indices.size());
        part.materialSlot = half;
        for (int r = half * rings / 2; r < (half + 1) * rings / 2; ++r) {
            for (int s = 0; s < segments; ++s) {
                const uint32_t a = r * (segments + 1) + s, b = a + segments + 1;
                mesh.indices.insert(mesh.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
            }
        }
        part.indexCount = static_cast<uint32_t>(mesh.indices.size()) - part.indexOffset;
        mesh.submeshes.push_back(part);
    }
    mesh.bounds.min = Vec3(-1.02f, -1.02f, -1.02f);
    mesh.bounds.max = Vec3(1.02f, 1.02f, 1.02f);
    return mesh;
}

} // namespace

// Asset mode: MeshLodTests <model>... reports what automatic levels make of real models (triangles per level, error
// as a share of the model's size, time), loading them as the game does.
int ReportModels(int argc, char** argv) {
    const bool detail = std::string(argv[1]) == "--detail"; // also time surface detail baking (unwrap + maps)
    for (int i = detail ? 2 : 1; i < argc; ++i) {
        MeshData data;
        std::string error;
        if (!ModelImporter::LoadModel(argv[i], data, error)) {
            std::cout << argv[i] << ": could not load (" << error << ")\n";
            continue;
        }
        std::vector<uint32_t> indices = data.indices;
        const auto start = std::chrono::steady_clock::now();
        const auto lods = BuildMeshLods(data, indices, MeshSettings::LoadLodSettings(argv[i]));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (const Vertex& v : data.vertices) {
            for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], v.pos[a]), hi[a] = std::max(hi[a], v.pos[a]);
        }
        const float size = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-6f});
        std::cout << std::filesystem::path(argv[i]).filename().string() << ": " << data.indices.size() / 3 << " triangles, "
                  << data.vertices.size() << " vertices, " << data.submeshes.size() << " parts, " << ms << " ms";
        for (const MeshLodLevel& lod : lods) std::cout << " | " << lod.indexCount / 3 << " (" << 100.0f * lod.error / size << "%)";
        std::cout << '\n';
        {
            const SurfaceDetailChoice choice = ChooseSurfaceDetail(data, MeshSettings::LoadLodSettings(argv[i]));
            std::cout << "  automatic detail: " << (choice.bake ? "bake" : "skip") << " (" << choice.reason << "), shading/shape "
                      << choice.shadingShare << "x, maps " << choice.resolution << " = " << choice.mapBytes / 1024 << " KiB vs geometry "
                      << choice.geometryBytes / 1024 << " KiB\n";
        }
        if (detail) {
            const bool unique = HasUniqueUvs(data);
            auto t0 = std::chrono::steady_clock::now();
            std::string unwrapError;
            UnwrapTimings unwrap;
            const uint32_t chunk = std::getenv("UNWRAP_CHUNK") ? std::atoi(std::getenv("UNWRAP_CHUNK")) : kUnwrapChunkTriangles;
            const bool unwrapped = unique || GenerateUniqueUvs(data, 1024, unwrapError, nullptr, &unwrap, chunk);
            const double unwrapMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            t0 = std::chrono::steady_clock::now();
            const DetailMaps maps = unwrapped ? BakeDetailMaps(data, {1024}) : DetailMaps{};
            const double bakeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "  detail: second UVs " << (unique ? "already unique" : unwrapped ? "unwrapped" : "failed: " + unwrapError)
                      << " in " << unwrapMs << " ms, " << data.vertices.size() << " vertices; 1024 maps in " << bakeMs
                      << " ms, " << maps.coveredTexels << " texels covered\n"
                      << "    unwrap (" << unwrap.chunks << " pieces, unique " << HasUniqueUvs(data) << "): read " << unwrap.addMesh << " ms, charts " << unwrap.charts << " ms, pack " << unwrap.pack
                      << " ms, output " << unwrap.output << " ms; bake: raster " << maps.rasterMs << " ms, trace "
                      << maps.traceMs << " ms, dilate " << maps.dilateMs << " ms\n";
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1) return ReportModels(argc, argv);
    bool pass = true;
    const MeshData sphere = BumpySphere(128, 256);
    std::vector<uint32_t> indices = sphere.indices;
    const auto start = std::chrono::steady_clock::now();
    const std::vector<MeshLodLevel> lods = BuildMeshLods(sphere, indices);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "BuildMeshLods: " << sphere.indices.size() / 3 << " triangles, " << lods.size() << " levels in " << ms << " ms\n";

    pass &= Check(lods.size() >= 2, "a dense mesh gets at least two coarser levels");
    pass &= Check(std::equal(sphere.indices.begin(), sphere.indices.end(), indices.begin()), "the original's indices are untouched");
    uint32_t previous = static_cast<uint32_t>(sphere.indices.size());
    float previousError = 0.0f;
    for (const MeshLodLevel& lod : lods) {
        std::cout << "  level: " << lod.indexCount / 3 << " triangles, error " << lod.error << '\n';
        pass &= Check(lod.indexCount > 0 && lod.indexCount < previous, "each level has fewer triangles than the last");
        pass &= Check(lod.error >= previousError * 0.5f && lod.error <= 0.05f * 2.04f, "errors grow and stay under the limit");
        pass &= Check(lod.submeshes.size() == 2 && lod.submeshes[0].materialSlot == 0 && lod.submeshes[1].materialSlot == 1,
                      "each level keeps one part per material");
        uint32_t sum = 0;
        for (const auto& part : lod.submeshes) {
            pass &= Check(part.indexOffset >= lod.indexOffset && part.indexOffset + part.indexCount <= lod.indexOffset + lod.indexCount,
                          "parts lie inside their level");
            sum += part.indexCount;
        }
        pass &= Check(sum == lod.indexCount && lod.indexOffset + lod.indexCount <= indices.size(), "parts cover their level");
        for (uint32_t i = lod.indexOffset; i < lod.indexOffset + lod.indexCount; ++i) {
            if (indices[i] >= sphere.vertices.size()) {
                pass &= Check(false, "levels index the original vertices");
                break;
            }
        }
        previous = lod.indexCount;
        previousError = lod.error;
    }
    // The material boundary (the equator ring) keeps every vertex in every level.
    for (const MeshLodLevel& lod : lods) {
        size_t equator = 0;
        for (uint32_t i = lod.indexOffset; i < lod.indexOffset + lod.indexCount; ++i) {
            if (indices[i] / 257 == 64) ++equator;
        }
        pass &= Check(equator >= 256, "the material boundary keeps its vertices");
    }

    // A protected material slot keeps every triangle in every level while the rest simplifies.
    {
        MeshLodSettings protect;
        protect.protectedSlots = {1};
        std::vector<uint32_t> protectedIndices = sphere.indices;
        const auto kept = BuildMeshLods(sphere, protectedIndices, protect);
        bool whole = !kept.empty();
        for (const MeshLodLevel& lod : kept) {
            whole &= lod.submeshes.size() == 2 && lod.submeshes[1].indexCount == sphere.submeshes[1].indexCount &&
                     lod.submeshes[0].indexCount < sphere.submeshes[0].indexCount;
        }
        pass &= Check(whole, "a protected slot keeps all its triangles while the others simplify");
    }

    // Skinned: vertices that blend between bones (a band around the "joint") stay in every level.
    {
        std::vector<SkinnedVertex> skin(sphere.vertices.size());
        for (size_t v = 0; v < skin.size(); ++v) {
            std::memcpy(skin[v].pos, sphere.vertices[v].pos, sizeof skin[v].pos);
            std::memcpy(skin[v].normal, sphere.vertices[v].normal, sizeof skin[v].normal);
            std::memcpy(skin[v].texCoord, sphere.vertices[v].texCoord, sizeof skin[v].texCoord);
            const float y = sphere.vertices[v].pos[1];
            const float blend = std::clamp(0.5f + y * 2.0f, 0.0f, 1.0f); // 0..1 across |y| < 0.25
            skin[v].joints[0] = 0;
            skin[v].joints[1] = 1;
            skin[v].weights[0] = blend;
            skin[v].weights[1] = 1.0f - blend;
        }
        MeshLodSettings skinned;
        skinned.skinned = true;
        const MeshData input = SkinnedLodInput(skin, sphere.indices, sphere.submeshes);
        std::vector<uint32_t> skinIndices = input.indices;
        const auto levels = BuildMeshLods(input, skinIndices, skinned);
        bool jointKept = !levels.empty();
        for (const MeshLodLevel& lod : levels) {
            std::vector<bool> used(skin.size(), false);
            for (uint32_t i = lod.indexOffset; i < lod.indexOffset + lod.indexCount; ++i) used[skinIndices[i]] = true;
            for (size_t v = 0; v < skin.size(); ++v) {
                const float w = std::max(skin[v].weights[0], skin[v].weights[1]);
                if (w < 0.9f && !used[v] && std::fabs(sphere.vertices[v].pos[1]) < 0.999f) {
                    // a blending vertex no triangle of the level uses was collapsed (poles excepted: degenerate rows)
                    jointKept = false;
                }
            }
        }
        pass &= Check(jointKept, "skinned levels keep every vertex that blends between bones");
    }

    // Small meshes keep their original geometry.
    MeshData small = BumpySphere(8, 16);
    std::vector<uint32_t> smallIndices = small.indices;
    pass &= Check(BuildMeshLods(small, smallIndices).empty() && smallIndices.size() == small.indices.size(),
                  "small meshes get no levels");

    // Selection: near draws the original, far the coarsest; at the threshold it holds its level.
    if (!lods.empty()) {
        pass &= Check(SelectMeshLod(lods, 1e6f, 1.0f, 0) == 0, "close up the original is drawn");
        pass &= Check(SelectMeshLod(lods, 1e-3f, 1.0f, 0) == lods.size(), "far away the coarsest level is drawn");
        const float atFirst = 1.0f / lods[0].error;  // level 1's error is exactly one pixel
        pass &= Check(SelectMeshLod(lods, atFirst * 0.9f, 1.0f, 1) >= 1, "a level holds while under the threshold");
        pass &= Check(SelectMeshLod(lods, atFirst * 0.9f, 1.0f, 0) == 0, "a coarser level waits for the margin");
        pass &= Check(SelectMeshLod(lods, atFirst * 1.2f, 1.0f, 1) == 0, "over the threshold it goes back to finer");
    }

    // Derived data: levels round-trip through their encoding, the key follows geometry and settings, and the cache
    // gives back what was built.
    {
        std::vector<MeshLodLevel> decoded;
        std::vector<uint32_t> decodedIndices = sphere.indices;
        pass &= Check(DecodeMeshLods(EncodeMeshLods(lods, indices, sphere.indices.size()), sphere, decoded, decodedIndices) &&
                          decodedIndices == indices && decoded.size() == lods.size() &&
                          std::equal(decoded.begin(), decoded.end(), lods.begin(), [](const MeshLodLevel& a, const MeshLodLevel& b) {
                              return a.indexOffset == b.indexOffset && a.indexCount == b.indexCount && a.error == b.error &&
                                     a.submeshes.size() == b.submeshes.size() &&
                                     a.submeshes[1].materialSlot == b.submeshes[1].materialSlot;
                          }),
                      "levels survive encoding");
        std::vector<uint8_t> broken = EncodeMeshLods(lods, indices, sphere.indices.size());
        broken.resize(broken.size() - 4);
        pass &= Check(!DecodeMeshLods(broken, sphere, decoded, decodedIndices) && decodedIndices == indices,
                      "a damaged entry is refused and changes nothing");
        MeshLodSettings strict;
        strict.maxRelativeError = 0.01f;
        MeshData moved = sphere;
        moved.vertices[0].pos[0] += 0.001f;
        const std::string key = MeshLodCacheKey(sphere, {});
        pass &= Check(key == MeshLodCacheKey(sphere, {}) && key != MeshLodCacheKey(sphere, strict) && key != MeshLodCacheKey(moved, {}),
                      "the cache key follows geometry and settings");

        const std::filesystem::path root = std::filesystem::temp_directory_path() / "HephaestusMeshLodTests";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        DerivedDataCache cache;
        cache.SetRoot(root);
        MeshLodSource first = MeshLodSource::None, second = MeshLodSource::None;
        std::vector<uint32_t> a = sphere.indices, b = sphere.indices;
        const auto built = GetMeshLods(sphere, a, {}, &cache, true, &first);
        const auto cached = GetMeshLods(sphere, b, {}, &cache, true, &second);
        pass &= Check(first == MeshLodSource::Built && second == MeshLodSource::Cache && a == b && built.size() == cached.size(),
                      "the second load reads the cached levels");
        MeshLodSettings off;
        off.enabled = false;
        std::vector<uint32_t> c = sphere.indices;
        pass &= Check(GetMeshLods(sphere, c, off, &cache, true).empty() && c == sphere.indices, "levels can be turned off");

        // Surface detail: the unwrap and maps are made once and read back, so the mesh comes out the same each time.
        MeshLodSettings keep;
        keep.detail = MeshLodSettings::SurfaceDetail::On;
        keep.detailResolution = 256;
        MeshData once = sphere, again = sphere;
        SurfaceDetailFiles made, reused;
        std::string detailError;
        const bool madeOk = PrepareSurfaceDetail(once, keep, &cache, true, made, detailError);
        const bool reusedOk = PrepareSurfaceDetail(again, keep, &cache, true, reused, detailError);
        pass &= Check(madeOk && reusedOk && !made.fromCache && reused.fromCache && std::filesystem::exists(made.normals) &&
                          HasUniqueUvs(again) &&
                          once.vertices.size() == again.vertices.size() && once.indices == again.indices &&
                          std::memcmp(once.vertices.data(), again.vertices.data(), once.vertices.size() * sizeof(Vertex)) == 0,
                      "surface detail is made once and read back identically");
        DerivedDataCache empty;
        empty.SetRoot(root / "empty");
        MeshData unprepared = sphere;
        SurfaceDetailFiles none;
        pass &= Check(!PrepareSurfaceDetail(unprepared, keep, &empty, false, none, detailError) && !detailError.empty(),
                      "a read-only cache without the detail reports it instead of baking");

        // Per-model settings live in the model's .hpmesh beside its default materials.
        const std::filesystem::path model = root / "Rock.glb";
        std::string error;
        pass &= Check(MeshSettings::SaveDefaultMaterials(model, {"assets/materials/Rock.hpmat"}, error) &&
                          MeshSettings::SaveLodSettings(model, strict, error) && MeshSettings::LoadLodSettings(model) == strict &&
                          MeshSettings::LoadDefaultMaterials(model).size() == 1,
                      "Optimise settings save beside the materials and read back");
        pass &= Check(MeshSettings::SaveLodSettings(model, {}, error) && MeshSettings::LoadLodSettings(model) == MeshLodSettings{} &&
                          MeshSettings::LoadDefaultMaterials(model).size() == 1,
                      "default settings remove the section and keep the rest");
        std::filesystem::remove_all(root, ec);
    }

    std::cout << (pass ? "MeshLodTests passed\n" : "MeshLodTests FAILED\n");
    return pass ? 0 : 1;
}
