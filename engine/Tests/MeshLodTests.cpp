#include "Assets/MeshLod.h"

#include <chrono>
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

int main() {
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

    std::cout << (pass ? "MeshLodTests passed\n" : "MeshLodTests FAILED\n");
    return pass ? 0 : 1;
}
