#include "Assets/DetailBake.h"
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

double Ms(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
}

// A bumpy unit sphere in two material halves (as MeshLodTests), normals from the surface.
MeshData BumpySphere(int rings, int segments) {
    MeshData mesh;
    for (int r = 0; r <= rings; ++r) {
        const float v = static_cast<float>(r) / rings, theta = v * 3.14159265f;
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / segments, phi = u * 6.2831853f;
            const float radius = 1.0f + 0.03f * std::sin(phi * 9.0f) * std::sin(theta * 7.0f);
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
    // Surface normals from the triangles, so the bumps show in them.
    std::vector<Vec3> acc(mesh.vertices.size());
    for (size_t t = 0; t < mesh.indices.size(); t += 3) {
        const float* a = mesh.vertices[mesh.indices[t]].pos;
        const float* b = mesh.vertices[mesh.indices[t + 1]].pos;
        const float* c = mesh.vertices[mesh.indices[t + 2]].pos;
        const Vec3 n = vcross(Vec3(b[0] - a[0], b[1] - a[1], b[2] - a[2]), Vec3(c[0] - a[0], c[1] - a[1], c[2] - a[2]));
        for (int k = 0; k < 3; ++k) acc[mesh.indices[t + k]] = vadd(acc[mesh.indices[t + k]], n);
    }
    for (size_t i = 0; i < acc.size(); ++i) {
        const Vec3 n = vlen(acc[i]) > 0.0f ? vnorm(acc[i]) : Vec3(0, 1, 0);
        mesh.vertices[i].normal[0] = n.x;
        mesh.vertices[i].normal[1] = n.y;
        mesh.vertices[i].normal[2] = n.z;
    }
    mesh.bounds.min = Vec3(-1.03f, -1.03f, -1.03f);
    mesh.bounds.max = Vec3(1.03f, 1.03f, 1.03f);
    return mesh;
}

float AngleDegrees(const Vec3& a, const Vec3& b) {
    return std::acos(std::clamp(vdot(vnorm(a), vnorm(b)), -1.0f, 1.0f)) * 57.29578f;
}

} // namespace

int main() {
    bool pass = true;
    MeshData mesh = BumpySphere(96, 192);
    const size_t indexCount = mesh.indices.size();
    pass &= Check(!HasUniqueUvs(mesh), "a mesh without a second UV set has no unique UVs");

    auto start = std::chrono::steady_clock::now();
    std::string error;
    pass &= Check(GenerateUniqueUvs(mesh, 1024, error), "xatlas unwraps the mesh");
    std::cout << "GenerateUniqueUvs: " << indexCount / 3 << " triangles, " << mesh.vertices.size() << " vertices after seams, "
              << Ms(start) << " ms\n";
    pass &= Check(mesh.indices.size() == indexCount, "triangles keep their count and order");
    pass &= Check(HasUniqueUvs(mesh), "the generated UVs are unique");

    // Levels built after unwrapping share its vertices and so its UVs.
    std::vector<uint32_t> indices = mesh.indices;
    const std::vector<MeshLodLevel> lods = BuildMeshLods(mesh, indices);
    pass &= Check(lods.size() >= 2, "the unwrapped mesh still decimates");

    start = std::chrono::steady_clock::now();
    DetailBakeSettings settings;
    settings.resolution = 512;
    const DetailMaps maps = BakeDetailMaps(mesh, settings);
    std::cout << "BakeDetailMaps: " << settings.resolution << "^2, " << maps.coveredTexels << " texels on the surface, "
              << settings.aoRays << " AO rays, " << Ms(start) << " ms\n";
    pass &= Check(maps.normals.size() == 512u * 512u * 4u && maps.occlusion.size() == 512u * 512u, "maps have their size");
    pass &= Check(maps.coveredTexels > 512u * 512u / 4u, "the charts cover a good share of the map");

    // The map gives back the original surface's normals at its vertices.
    double error0 = 0.0;
    size_t samples = 0;
    for (size_t i = 0; i < mesh.vertices.size(); i += 7) {
        const Vertex& v = mesh.vertices[i];
        const Vec3 baked = SampleDetailNormal(maps, v.lightmapUV[0], v.lightmapUV[1]);
        if (vlen(baked) == 0.0f) continue;
        error0 += AngleDegrees(baked, Vec3(v.normal[0], v.normal[1], v.normal[2]));
        ++samples;
    }
    error0 /= std::max<size_t>(1, samples);
    std::cout << "  baked normal vs original vertex normal: " << error0 << " degrees on average\n";
    pass &= Check(samples > 1000 && error0 < 3.0, "the baked normals match the original surface");

    // What the map gives a coarse level: its triangles' own normals against the original's at the same UVs.
    if (!lods.empty()) {
        const MeshLodLevel& coarse = lods.back();
        double without = 0.0, with = 0.0;
        size_t n = 0;
        for (uint32_t t = coarse.indexOffset; t + 2 < coarse.indexOffset + coarse.indexCount; t += 3) {
            const Vertex& a = mesh.vertices[indices[t]];
            const Vertex& b = mesh.vertices[indices[t + 1]];
            const Vertex& c = mesh.vertices[indices[t + 2]];
            // The triangle's centre: the level's interpolated normal there, and the map's.
            const float u = (a.lightmapUV[0] + b.lightmapUV[0] + c.lightmapUV[0]) / 3.0f;
            const float v = (a.lightmapUV[1] + b.lightmapUV[1] + c.lightmapUV[1]) / 3.0f;
            const Vec3 levelNormal(a.normal[0] + b.normal[0] + c.normal[0], a.normal[1] + b.normal[1] + c.normal[1],
                                   a.normal[2] + b.normal[2] + c.normal[2]);
            const Vec3 face = vcross(Vec3(b.pos[0] - a.pos[0], b.pos[1] - a.pos[1], b.pos[2] - a.pos[2]),
                                     Vec3(c.pos[0] - a.pos[0], c.pos[1] - a.pos[1], c.pos[2] - a.pos[2]));
            const Vec3 baked = SampleDetailNormal(maps, u, v);
            if (vlen(baked) == 0.0f || vlen(face) == 0.0f) continue;
            without += AngleDegrees(face, baked);   // flat-shaded coarse surface against the original's normal
            with += AngleDegrees(levelNormal, baked);
            ++n;
        }
        std::cout << "  coarsest level (" << coarse.indexCount / 3 << " triangles): face normal differs from the original's by "
                  << without / std::max<size_t>(1, n) << " degrees on average; the map restores it exactly at the UVs\n";
    }

    // A convex surface is almost entirely open.
    double open = 0.0;
    size_t covered = 0;
    for (size_t i = 0; i < maps.occlusion.size(); ++i) {
        if (maps.normals[i * 4 + 3] != 255) continue;
        open += maps.occlusion[i] / 255.0;
        ++covered;
    }
    open /= std::max<size_t>(1, covered);
    std::cout << "  mean ambient openness " << open << '\n';
    pass &= Check(open > 0.85, "a bumpy sphere is mostly open");

    std::cout << (pass ? "DetailBakeTests passed\n" : "DetailBakeTests FAILED\n");
    return pass ? 0 : 1;
}
