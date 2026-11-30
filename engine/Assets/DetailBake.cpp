#include "DetailBake.h"

#include "../Gfx/BakeBvh.h"

#include <xatlas.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace Hephaestus {

namespace {

// Which triangle covers each texel centre of a square grid over a UV set, and where in it.
struct Coverage {
    uint32_t resolution = 0;
    std::vector<int32_t> triangle;  // -1 where nothing is
    std::vector<Vec3> weights;      // barycentric weights of the triangle's three corners
    uint32_t overlaps = 0;          // texels more than one triangle covered
};

Coverage Rasterize(const MeshData& mesh, uint32_t resolution) {
    Coverage c;
    c.resolution = resolution;
    c.triangle.assign(static_cast<size_t>(resolution) * resolution, -1);
    c.weights.assign(c.triangle.size(), Vec3());
    const float size = static_cast<float>(resolution);
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const float* uv[3];
        for (int k = 0; k < 3; ++k) uv[k] = mesh.vertices[mesh.indices[t + k]].lightmapUV;
        const float ax = uv[0][0] * size, ay = uv[0][1] * size, bx = uv[1][0] * size, by = uv[1][1] * size,
                    cx = uv[2][0] * size, cy = uv[2][1] * size;
        const float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        if (std::fabs(area) < 1e-12f) continue;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx}))));
        const int x1 = std::min(static_cast<int>(resolution) - 1, static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy}))));
        const int y1 = std::min(static_cast<int>(resolution) - 1, static_cast<int>(std::ceil(std::max({ay, by, cy}))));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float px = x + 0.5f, py = y + 0.5f;
                const float w0 = ((bx - px) * (cy - py) - (cx - px) * (by - py)) / area;
                const float w1 = ((cx - px) * (ay - py) - (ax - px) * (cy - py)) / area;
                const float w2 = 1.0f - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                const size_t i = static_cast<size_t>(y) * resolution + x;
                if (c.triangle[i] >= 0) ++c.overlaps;
                c.triangle[i] = static_cast<int32_t>(t / 3);
                c.weights[i] = Vec3(w0, w1, w2);
            }
        }
    }
    return c;
}

Vec3 Interpolate(const MeshData& mesh, uint32_t triangle, const Vec3& w, bool normal) {
    Vec3 out;
    for (int k = 0; k < 3; ++k) {
        const Vertex& v = mesh.vertices[mesh.indices[triangle * 3 + k]];
        const float* p = normal ? v.normal : v.pos;
        const float weight = k == 0 ? w.x : k == 1 ? w.y : w.z;
        out = vadd(out, vscale(Vec3(p[0], p[1], p[2]), weight));
    }
    return out;
}

// A cosine-weighted direction around n, from two numbers in [0, 1).
Vec3 CosineDirection(const Vec3& n, float a, float b) {
    const float r = std::sqrt(a), phi = 6.2831853f * b;
    const Vec3 helper = std::fabs(n.x) < 0.9f ? Vec3(1, 0, 0) : Vec3(0, 1, 0);
    const Vec3 t = vnorm(vcross(helper, n));
    const Vec3 s = vcross(n, t);
    return vnorm(vadd(vadd(vscale(t, r * std::cos(phi)), vscale(s, r * std::sin(phi))), vscale(n, std::sqrt(1.0f - a))));
}

float Halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    for (; i > 0; i /= base) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
    }
    return r;
}

} // namespace

bool HasUniqueUvs(const MeshData& mesh) {
    bool spread = false;
    const float* first = mesh.vertices.empty() ? nullptr : mesh.vertices[0].lightmapUV;
    for (const Vertex& v : mesh.vertices) {
        if (v.lightmapUV[0] < 0.0f || v.lightmapUV[0] > 1.0f || v.lightmapUV[1] < 0.0f || v.lightmapUV[1] > 1.0f) return false;
        spread |= v.lightmapUV[0] != first[0] || v.lightmapUV[1] != first[1];
    }
    if (!spread) return false;
    const Coverage c = Rasterize(mesh, 256);
    const size_t covered = static_cast<size_t>(std::count_if(c.triangle.begin(), c.triangle.end(), [](int32_t t) { return t >= 0; }));
    return covered > 0 && c.overlaps <= covered / 100;  // shared edges land on a few texel centres
}

bool GenerateUniqueUvs(MeshData& mesh, uint32_t resolution, std::string& error) {
    xatlas::Atlas* atlas = xatlas::Create();
    xatlas::MeshDecl decl;
    decl.vertexPositionData = mesh.vertices.data();
    decl.vertexPositionStride = sizeof(Vertex);
    decl.vertexNormalData = &mesh.vertices[0].normal[0];
    decl.vertexNormalStride = sizeof(Vertex);
    decl.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    decl.indexData = mesh.indices.data();
    decl.indexCount = static_cast<uint32_t>(mesh.indices.size());
    decl.indexFormat = xatlas::IndexFormat::UInt32;
    // Charts never cross a material boundary, so each level's material parts keep their own texels.
    std::vector<uint32_t> faceMaterials(mesh.indices.size() / 3, 0);
    for (const MeshData::Submesh& part : mesh.submeshes) {
        for (uint32_t f = part.indexOffset / 3; f < (part.indexOffset + part.indexCount) / 3 && f < faceMaterials.size(); ++f) {
            faceMaterials[f] = static_cast<uint32_t>(part.materialSlot);
        }
    }
    decl.faceMaterialData = faceMaterials.data();
    if (xatlas::AddMesh(atlas, decl) != xatlas::AddMeshError::Success) {
        error = "xatlas could not read the mesh";
        xatlas::Destroy(atlas);
        return false;
    }
    xatlas::PackOptions pack;
    pack.resolution = resolution;
    pack.padding = 2;
    pack.bilinear = true;
    xatlas::Generate(atlas, xatlas::ChartOptions(), pack);
    if (atlas->meshCount != 1 || atlas->width == 0 || atlas->height == 0 || atlas->atlasCount > 1 ||
        atlas->meshes[0].indexCount != mesh.indices.size()) {
        error = "xatlas could not fit the charts into one map";
        xatlas::Destroy(atlas);
        return false;
    }
    const xatlas::Mesh& out = atlas->meshes[0];
    std::vector<Vertex> vertices(out.vertexCount);
    for (uint32_t i = 0; i < out.vertexCount; ++i) {
        vertices[i] = mesh.vertices[out.vertexArray[i].xref];
        vertices[i].lightmapUV[0] = out.vertexArray[i].uv[0] / static_cast<float>(atlas->width);
        vertices[i].lightmapUV[1] = out.vertexArray[i].uv[1] / static_cast<float>(atlas->height);
    }
    mesh.vertices = std::move(vertices);
    mesh.indices.assign(out.indexArray, out.indexArray + out.indexCount);
    xatlas::Destroy(atlas);
    return true;
}

DetailMaps BakeDetailMaps(const MeshData& mesh, const DetailBakeSettings& settings) {
    DetailMaps maps;
    const uint32_t res = std::max(4u, settings.resolution);
    maps.resolution = res;
    const Coverage cover = Rasterize(mesh, res);
    const size_t texels = cover.triangle.size();
    std::vector<Vec3> normals(texels);
    std::vector<float> open(texels, 1.0f);

    std::vector<ProbeBakeTriangle> triangles;
    Vec3 lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        ProbeBakeTriangle tri;
        Vec3* corners[3] = {&tri.a, &tri.b, &tri.c};
        for (int k = 0; k < 3; ++k) {
            const float* p = mesh.vertices[mesh.indices[t + k]].pos;
            *corners[k] = Vec3(p[0], p[1], p[2]);
            lo = Vec3(std::min(lo.x, p[0]), std::min(lo.y, p[1]), std::min(lo.z, p[2]));
            hi = Vec3(std::max(hi.x, p[0]), std::max(hi.y, p[1]), std::max(hi.z, p[2]));
        }
        triangles.push_back(tri);
    }
    const float size = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1e-6f});
    const BakeBvh bvh(triangles);
    const float reach = settings.aoDistance * size, lift = 1e-4f * size;

    const uint32_t threads = settings.threads ? settings.threads : std::max(1u, std::thread::hardware_concurrency());
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t row; (row = next.fetch_add(1)) < res;) {
            for (size_t x = 0; x < res; ++x) {
                const size_t i = row * res + x;
                const int32_t tri = cover.triangle[i];
                if (tri < 0) continue;
                const Vec3 n = vnorm(Interpolate(mesh, tri, cover.weights[i], true));
                normals[i] = n;
                if (settings.aoRays == 0) continue;
                const ProbeBakeTriangle& t = triangles[tri];
                Vec3 face = vnorm(vcross(vsub(t.b, t.a), vsub(t.c, t.a)));
                if (vdot(face, n) < 0.0f) face = vscale(face, -1.0f);
                const Vec3 origin = vadd(Interpolate(mesh, tri, cover.weights[i], false), vscale(face, lift));
                uint32_t blocked = 0;
                for (uint32_t r = 0; r < settings.aoRays; ++r) {
                    // Halton directions, rotated per texel so neighbours do not share a pattern.
                    const float jitter = static_cast<float>((i * 2654435761u) & 0xffff) / 65536.0f;
                    const Vec3 dir = CosineDirection(n, std::fmod(Halton(r + 1, 2) + jitter, 1.0f), Halton(r + 1, 3));
                    float hitT = 0.0f;
                    uint32_t hitTri = 0;
                    if (bvh.Intersect(origin, dir, hitT, hitTri) && hitT < reach) ++blocked;
                }
                open[i] = 1.0f - static_cast<float>(blocked) / static_cast<float>(settings.aoRays);
            }
        }
    };
    std::vector<std::thread> pool;
    for (uint32_t k = 1; k < threads; ++k) pool.emplace_back(work);
    work();
    for (std::thread& t : pool) t.join();

    // Grow the charts outwards so bilinear filtering and mip levels at their edges read surface values.
    std::vector<uint8_t> covered(texels, 0);
    for (size_t i = 0; i < texels; ++i) covered[i] = cover.triangle[i] >= 0 ? 1 : 0;
    maps.coveredTexels = static_cast<uint32_t>(std::count(covered.begin(), covered.end(), 1));
    std::vector<uint8_t> alive = covered;
    for (uint32_t pass = 0; pass < settings.dilate; ++pass) {
        std::vector<uint8_t> grown = alive;
        for (uint32_t y = 0; y < res; ++y) {
            for (uint32_t x = 0; x < res; ++x) {
                const size_t i = static_cast<size_t>(y) * res + x;
                if (alive[i]) continue;
                Vec3 n;
                float o = 0.0f;
                int count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = static_cast<int>(x) + dx, ny = static_cast<int>(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= static_cast<int>(res) || ny >= static_cast<int>(res)) continue;
                        const size_t j = static_cast<size_t>(ny) * res + nx;
                        if (!alive[j]) continue;
                        n = vadd(n, normals[j]);
                        o += open[j];
                        ++count;
                    }
                }
                if (count == 0) continue;
                normals[i] = vnorm(n);
                open[i] = o / static_cast<float>(count);
                grown[i] = 1;
            }
        }
        alive.swap(grown);
    }

    maps.normals.assign(texels * 4, 0);
    if (settings.aoRays) maps.occlusion.assign(texels, 255);
    for (size_t i = 0; i < texels; ++i) {
        if (!alive[i]) continue;
        const Vec3& n = normals[i];
        maps.normals[i * 4 + 0] = static_cast<uint8_t>(std::lround(std::clamp(n.x * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
        maps.normals[i * 4 + 1] = static_cast<uint8_t>(std::lround(std::clamp(n.y * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
        maps.normals[i * 4 + 2] = static_cast<uint8_t>(std::lround(std::clamp(n.z * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
        maps.normals[i * 4 + 3] = covered[i] ? 255 : 128;
        if (settings.aoRays) maps.occlusion[i] = static_cast<uint8_t>(std::lround(std::clamp(open[i], 0.0f, 1.0f) * 255.0f));
    }
    return maps;
}

Vec3 SampleDetailNormal(const DetailMaps& maps, float u, float v) {
    const uint32_t res = maps.resolution;
    if (res == 0 || maps.normals.empty()) return Vec3();
    const float fx = std::clamp(u * res - 0.5f, 0.0f, static_cast<float>(res - 1));
    const float fy = std::clamp(v * res - 0.5f, 0.0f, static_cast<float>(res - 1));
    const uint32_t x0 = static_cast<uint32_t>(fx), y0 = static_cast<uint32_t>(fy);
    const uint32_t x1 = std::min(x0 + 1, res - 1), y1 = std::min(y0 + 1, res - 1);
    const float tx = fx - x0, ty = fy - y0;
    Vec3 sum;
    float weight = 0.0f;
    const uint32_t xs[2] = {x0, x1}, ys[2] = {y0, y1};
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const size_t k = (static_cast<size_t>(ys[j]) * res + xs[i]) * 4;
            if (maps.normals[k + 3] == 0) continue;
            const float w = (i ? tx : 1 - tx) * (j ? ty : 1 - ty);
            sum = vadd(sum, vscale(Vec3(maps.normals[k] / 127.5f - 1.0f, maps.normals[k + 1] / 127.5f - 1.0f,
                                        maps.normals[k + 2] / 127.5f - 1.0f), w));
            weight += w;
        }
    }
    return weight > 0.0f ? vnorm(sum) : Vec3();
}

} // namespace Hephaestus
