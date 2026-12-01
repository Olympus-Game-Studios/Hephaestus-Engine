#include "DetailBake.h"

#include "DerivedDataCache.h"
#include "../Gfx/BakeBvh.h"

#include <xatlas.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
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

bool GenerateUniqueUvs(MeshData& mesh, uint32_t resolution, std::string& error, std::vector<uint32_t>* sourceVertex,
                       UnwrapTimings* timings, uint32_t chunkTriangles) {
    using Clock = std::chrono::steady_clock;
    const auto since = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
    auto stage = Clock::now();
    const uint32_t faceCount = static_cast<uint32_t>(mesh.indices.size() / 3);
    if (faceCount == 0) {
        error = "the mesh has no triangles";
        return false;
    }
    // Charts never cross a material boundary, so each level's material parts keep their own texels.
    std::vector<uint32_t> faceMaterials(faceCount, 0);
    for (const MeshData::Submesh& part : mesh.submeshes) {
        for (uint32_t f = part.indexOffset / 3; f < (part.indexOffset + part.indexCount) / 3 && f < faceCount; ++f) {
            faceMaterials[f] = static_cast<uint32_t>(part.materialSlot);
        }
    }
    // Cutting a dense mesh into charts is the slow part, and it grows faster than the mesh (50 s for a 395k-triangle
    // ship hull as one piece). Large meshes are cut into slabs along their longest side, each charted on its own and
    // in parallel; charts then never cross a slab edge, which costs a few more seams.
    std::vector<uint32_t> faceChunk(faceCount, 0);
    uint32_t chunkCount = 1;
    if (chunkTriangles > 0 && faceCount > chunkTriangles) {
        chunkCount = (faceCount + chunkTriangles - 1) / chunkTriangles;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (const Vertex& v : mesh.vertices) {
            for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], v.pos[a]), hi[a] = std::max(hi[a], v.pos[a]);
        }
        int axis = 0;
        for (int a = 1; a < 3; ++a) {
            if (hi[a] - lo[a] > hi[axis] - lo[axis]) axis = a;
        }
        std::vector<std::pair<float, uint32_t>> order(faceCount);
        for (uint32_t f = 0; f < faceCount; ++f) {
            float c = 0.0f;
            for (int k = 0; k < 3; ++k) c += mesh.vertices[mesh.indices[f * 3 + k]].pos[axis];
            order[f] = {c, f};
        }
        std::sort(order.begin(), order.end());
        for (uint32_t i = 0; i < faceCount; ++i) faceChunk[order[i].second] = static_cast<uint32_t>(uint64_t(i) * chunkCount / faceCount);
    }
    struct Chunk {
        std::vector<uint32_t> vertices;  // original vertex of each chunk vertex
        std::vector<uint32_t> indices;   // into `vertices`
        std::vector<uint32_t> faces;     // original face of each chunk face
        std::vector<uint32_t> materials;
        std::vector<Vertex> data;
    };
    std::vector<Chunk> chunks(chunkCount);
    std::vector<uint32_t> local(mesh.vertices.size(), ~0u);
    for (uint32_t c = 0; c < chunkCount; ++c) {
        Chunk& chunk = chunks[c];
        for (uint32_t f = 0; f < faceCount; ++f) {
            if (faceChunk[f] != c) continue;
            chunk.faces.push_back(f);
            chunk.materials.push_back(faceMaterials[f]);
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = mesh.indices[f * 3 + k];
                if (local[v] == ~0u) {
                    local[v] = static_cast<uint32_t>(chunk.vertices.size());
                    chunk.vertices.push_back(v);
                    chunk.data.push_back(mesh.vertices[v]);
                }
                chunk.indices.push_back(local[v]);
            }
        }
        for (uint32_t v : chunk.vertices) local[v] = ~0u;
    }
    xatlas::Atlas* atlas = xatlas::Create();
    for (Chunk& chunk : chunks) {
        xatlas::MeshDecl decl;
        decl.vertexPositionData = chunk.data.data();
        decl.vertexPositionStride = sizeof(Vertex);
        decl.vertexNormalData = &chunk.data[0].normal[0];
        decl.vertexNormalStride = sizeof(Vertex);
        decl.vertexCount = static_cast<uint32_t>(chunk.data.size());
        decl.indexData = chunk.indices.data();
        decl.indexCount = static_cast<uint32_t>(chunk.indices.size());
        decl.indexFormat = xatlas::IndexFormat::UInt32;
        decl.faceMaterialData = chunk.materials.data();
        if (xatlas::AddMesh(atlas, decl, chunkCount) != xatlas::AddMeshError::Success) {
            error = "xatlas could not read the mesh";
            xatlas::Destroy(atlas);
            return false;
        }
    }
    xatlas::AddMeshJoin(atlas);
    if (timings) timings->addMesh = since(stage);
    stage = Clock::now();
    xatlas::ComputeCharts(atlas, xatlas::ChartOptions());
    if (timings) {
        timings->charts = since(stage);
        timings->chunks = chunkCount;
    }
    stage = Clock::now();
    xatlas::PackOptions pack;
    pack.resolution = resolution;
    pack.padding = 2;
    pack.bilinear = true;
    xatlas::PackCharts(atlas, pack);
    if (timings) timings->pack = since(stage);
    stage = Clock::now();
    bool fits = atlas->meshCount == chunkCount && atlas->width != 0 && atlas->height != 0 && atlas->atlasCount <= 1;
    for (uint32_t c = 0; fits && c < chunkCount; ++c) fits = atlas->meshes[c].indexCount == chunks[c].indices.size();
    if (!fits) {
        error = "xatlas could not fit the charts into one map";
        xatlas::Destroy(atlas);
        return false;
    }
    // Chunk outputs back into one mesh, every triangle in its original place so submesh ranges stay valid.
    std::vector<Vertex> vertices;
    std::vector<uint32_t> source;
    std::vector<uint32_t> indices(mesh.indices.size());
    for (uint32_t c = 0; c < chunkCount; ++c) {
        const xatlas::Mesh& out = atlas->meshes[c];
        const uint32_t base = static_cast<uint32_t>(vertices.size());
        for (uint32_t i = 0; i < out.vertexCount; ++i) {
            const uint32_t original = chunks[c].vertices[out.vertexArray[i].xref];
            Vertex v = mesh.vertices[original];
            v.lightmapUV[0] = out.vertexArray[i].uv[0] / static_cast<float>(atlas->width);
            v.lightmapUV[1] = out.vertexArray[i].uv[1] / static_cast<float>(atlas->height);
            vertices.push_back(v);
            source.push_back(original);
        }
        for (size_t j = 0; j < chunks[c].faces.size(); ++j) {
            for (int k = 0; k < 3; ++k) indices[chunks[c].faces[j] * 3 + k] = base + out.indexArray[j * 3 + k];
        }
    }
    xatlas::Destroy(atlas);
    mesh.vertices = std::move(vertices);
    mesh.indices = std::move(indices);
    if (sourceVertex) *sourceVertex = std::move(source);
    if (timings) timings->output = since(stage);
    return true;
}

DetailMaps BakeDetailMaps(const MeshData& mesh, const DetailBakeSettings& settings) {
    DetailMaps maps;
    using Clock = std::chrono::steady_clock;
    const auto since = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
    auto stage = Clock::now();
    const uint32_t res = std::max(4u, settings.resolution);
    maps.resolution = res;
    const Coverage cover = Rasterize(mesh, res);
    maps.rasterMs = since(stage);
    stage = Clock::now();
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
    maps.traceMs = since(stage);  // includes building the BVH
    stage = Clock::now();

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
    maps.dilateMs = since(stage);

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

namespace {

constexpr uint32_t kUnwrapMagic = 0x57554448; // "HDUW"

// The cached unwrap: for each new vertex the original it copies and its second UV, then the new indices.
std::vector<uint8_t> EncodeUnwrap(const MeshData& mesh, const std::vector<uint32_t>& source) {
    std::vector<uint8_t> out(16 + mesh.vertices.size() * 12 + mesh.indices.size() * 4);
    const uint32_t head[4] = {kUnwrapMagic, 1, static_cast<uint32_t>(mesh.vertices.size()), static_cast<uint32_t>(mesh.indices.size())};
    std::memcpy(out.data(), head, 16);
    uint8_t* at = out.data() + 16;
    for (size_t i = 0; i < mesh.vertices.size(); ++i, at += 12) {
        std::memcpy(at, &source[i], 4);
        std::memcpy(at + 4, mesh.vertices[i].lightmapUV, 8);
    }
    std::memcpy(at, mesh.indices.data(), mesh.indices.size() * 4);
    return out;
}

bool ApplyUnwrap(const std::vector<uint8_t>& bytes, MeshData& mesh) {
    uint32_t head[4] = {};
    if (bytes.size() < 16) return false;
    std::memcpy(head, bytes.data(), 16);
    const uint64_t count = head[2], indexCount = head[3];
    if (head[0] != kUnwrapMagic || head[1] != 1 || indexCount != mesh.indices.size() ||
        bytes.size() != 16 + count * 12 + indexCount * 4) {
        return false;
    }
    std::vector<Vertex> vertices(count);
    const uint8_t* at = bytes.data() + 16;
    for (uint64_t i = 0; i < count; ++i, at += 12) {
        uint32_t from = 0;
        std::memcpy(&from, at, 4);
        if (from >= mesh.vertices.size()) return false;
        vertices[i] = mesh.vertices[from];
        std::memcpy(vertices[i].lightmapUV, at + 4, 8);
    }
    std::vector<uint32_t> indices(indexCount);
    std::memcpy(indices.data(), at, indexCount * 4);
    if (std::any_of(indices.begin(), indices.end(), [&](uint32_t i) { return i >= count; })) return false;
    mesh.vertices = std::move(vertices);
    mesh.indices = std::move(indices);
    return true;
}

} // namespace

SurfaceDetailChoice ChooseSurfaceDetail(const MeshData& mesh, const MeshLodSettings& settings) {
    SurfaceDetailChoice choice;
    const uint64_t triangles = mesh.indices.size() / 3;
    choice.geometryBytes = mesh.vertices.size() * sizeof(Vertex) + mesh.indices.size() * sizeof(uint32_t);
    // About eight texels per triangle, so each keeps its own normal; 512 to 2048 a side.
    uint32_t resolution = settings.detailResolution;
    if (resolution == 0) {
        resolution = 512;
        while (resolution < 2048 && static_cast<uint64_t>(resolution) * resolution < triangles * 8) resolution *= 2;
    }
    choice.resolution = resolution;
    choice.mapBytes = static_cast<uint64_t>(resolution) * resolution * 4 * 4 / 3; // RGBA8, with mips
    if (!settings.enabled || settings.detail == MeshLodSettings::SurfaceDetail::Off) {
        choice.reason = "off";
        return choice;
    }
    if (settings.detail == MeshLodSettings::SurfaceDetail::On) {
        choice.bake = true;
        choice.reason = "on";
        return choice;
    }
    if (triangles < std::max<uint64_t>(settings.minTriangles, 2048)) {
        choice.reason = "too few triangles to gain from it";
        return choice;
    }
    MeshLodSettings shading = settings, shape = settings;
    shading.bakeDetail = false;
    shape.bakeDetail = true;
    std::vector<uint32_t> a = mesh.indices, b = mesh.indices;
    const auto withShading = BuildMeshLods(mesh, a, shading);
    const auto shapeOnly = BuildMeshLods(mesh, b, shape);
    std::vector<float> ratios;
    for (size_t k = 0; k < std::min(withShading.size(), shapeOnly.size()); ++k) {
        ratios.push_back(withShading[k].error / std::max(shapeOnly[k].error, 1e-9f));
    }
    if (ratios.empty()) {
        choice.reason = "no simpler version";
        return choice;
    }
    std::nth_element(ratios.begin(), ratios.begin() + ratios.size() / 2, ratios.end());
    choice.shadingShare = ratios[ratios.size() / 2];
    // A level is drawn once its error covers less than the pixel threshold, so when shading doubles that error,
    // maps that carry the shading let each level be drawn from half the distance: fewer triangles for the same look.
    // The original stays in memory (closest view, ray tracing), so the maps are extra: worth it only while they add
    // less than half the model's geometry memory.
    if (choice.shadingShare < 2.0f) {
        choice.reason = "the simpler versions already keep its shading";
    } else if (choice.mapBytes * 2 > choice.geometryBytes) {
        choice.reason = "the maps would add more than half the model's memory";
    } else {
        choice.bake = true;
        choice.reason = "shading limits its simpler versions";
    }
    return choice;
}

bool PrepareSurfaceDetail(MeshData& mesh, MeshLodSettings& settings, DerivedDataCache* cache, bool store,
                          SurfaceDetailFiles& out, std::string& error, SurfaceDetailChoice* choiceOut) {
    out = {};
    settings.bakeDetail = false;
    if (!settings.enabled || settings.detail == MeshLodSettings::SurfaceDetail::Off || mesh.vertices.empty() ||
        mesh.indices.size() / 3 < settings.minTriangles) {
        return false;
    }
    if (!cache || !cache->HasRoot()) {
        error = "no derived-data cache";
        return false;
    }
    // Keyed by the geometry and the detail settings only, so changing how levels simplify keeps the maps.
    MeshLodSettings keyed;
    keyed.detail = settings.detail;
    keyed.detailResolution = settings.detailResolution;
    std::string base = MeshLodCacheKey(mesh, keyed);
    base.replace(0, base.find('/'), "detail");
    // The decision is derived data too: measuring builds two sets of levels.
    SurfaceDetailChoice choice;
    std::vector<uint8_t> bytes;
    out.choice = cache->GetPathForKey(base + ".choice");
    if (cache->Load(base + ".choice", bytes) && bytes.size() >= 4 * 4) {
        uint32_t v[4];
        std::memcpy(v, bytes.data(), sizeof v);
        choice.bake = v[0] != 0;
        choice.resolution = v[1];
        std::memcpy(&choice.shadingShare, &v[2], 4);
        choice.reason.assign(bytes.begin() + 16, bytes.end());
        choice.geometryBytes = mesh.vertices.size() * sizeof(Vertex) + mesh.indices.size() * sizeof(uint32_t);
        choice.mapBytes = static_cast<uint64_t>(choice.resolution) * choice.resolution * 4 * 4 / 3;
    } else if (store) {
        choice = ChooseSurfaceDetail(mesh, settings);
        uint32_t v[4] = {choice.bake ? 1u : 0u, choice.resolution, 0, 0};
        std::memcpy(&v[2], &choice.shadingShare, 4);
        bytes.assign(reinterpret_cast<const uint8_t*>(v), reinterpret_cast<const uint8_t*>(v) + sizeof v);
        bytes.insert(bytes.end(), choice.reason.begin(), choice.reason.end());
        cache->Store(base + ".choice", bytes);
    } else {
        error = "it was not measured when the game was built";
        return false;
    }
    if (choiceOut) *choiceOut = choice;
    if (!choice.bake) return false;
    base += "_" + std::to_string(choice.resolution);
    if (!HasUniqueUvs(mesh)) {
        out.unwrap = cache->GetPathForKey(base + ".uv");
        if (!(cache->Load(base + ".uv", bytes) && ApplyUnwrap(bytes, mesh))) {
            if (!store) {
                error = "its second UV set was not prepared";
                return false;
            }
            std::vector<uint32_t> source;
            if (!GenerateUniqueUvs(mesh, choice.resolution, error, &source)) return false;
            cache->Store(base + ".uv", EncodeUnwrap(mesh, source));
        }
    }
    out.normals = cache->GetPathForKey(base + "_n.png");
    std::error_code ec;
    if (std::filesystem::exists(out.normals, ec)) {
        out.fromCache = true;
    } else if (!store) {
        error = "its maps were not prepared";
        return false;
    } else {
        // Normals only: the original is drawn without per-pixel occlusion (only the probes' lighting), so baked
        // occlusion would make the simpler versions darker than the original they stand in for.
        DetailBakeSettings bake;
        bake.resolution = choice.resolution;
        bake.aoRays = 0;
        const DetailMaps maps = BakeDetailMaps(mesh, bake);
        std::filesystem::create_directories(out.normals.parent_path(), ec);
        const int size = static_cast<int>(maps.resolution);
        if (!stbi_write_png(out.normals.string().c_str(), size, size, 4, maps.normals.data(), size * 4)) {
            error = "could not write " + out.normals.parent_path().string();
            return false;
        }
    }
    settings.bakeDetail = true;
    settings.detailResolution = choice.resolution;
    return true;
}

} // namespace Hephaestus
