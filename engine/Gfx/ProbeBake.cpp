#include "ProbeBake.h"
#include "BakeBvh.h"

#include "../Scene/Components.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <thread>

namespace Hephaestus {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr char kMagic[4] = {'H', 'P', 'P', 'B'};
constexpr uint32_t kVersion = 2;
// DDGI (Majercik et al. 2019): a probe that sees backfaces on over 25% of its rays is inside geometry.
constexpr float kBackfaceInsideFraction = 0.25f;

struct TraceResult {
    ProbeRayHit hit;
    bool backface = false;
};

TraceResult Trace(const BakeBvh& bvh, const ProbeBakeGeometry& geometry, const Vec3& origin, const Vec3& dir) {
    TraceResult r;
    float t = 0.0f;
    uint32_t tri = 0;
    if (!bvh.Intersect(origin, dir, t, tri)) {
        return r;
    }
    const ProbeBakeTriangle& triangle = geometry.triangles[tri];
    Vec3 n = vnorm(vcross(vsub(triangle.b, triangle.a), vsub(triangle.c, triangle.a)));
    r.backface = vdot(n, dir) > 0.0f;
    r.hit.backface = r.backface;
    if (r.backface) {
        n = vscale(n, -1.0f);
    }
    r.hit.distance = t;
    r.hit.normal = n;
    if (triangle.material < geometry.materials.size()) {
        r.hit.albedo = geometry.materials[triangle.material].albedo;
        r.hit.emissive = geometry.materials[triangle.material].emissive;
    }
    return r;
}

// Fills rays for one probe and returns how many hit a backface.
int TraceProbe(const BakeBvh& bvh, const ProbeBakeGeometry& geometry, const Vec3& position, uint32_t rays,
               ProbeRayHit* out, float* closestBackface, Vec3* closestBackfaceDir) {
    int backfaces = 0;
    *closestBackface = std::numeric_limits<float>::max();
    for (uint32_t i = 0; i < rays; ++i) {
        const Vec3 dir = ProbeRayDirection(i, rays);
        const TraceResult r = Trace(bvh, geometry, position, dir);
        out[i] = r.hit;
        if (r.backface) {
            ++backfaces;
            if (r.hit.distance < *closestBackface) {
                *closestBackface = r.hit.distance;
                *closestBackfaceDir = dir;
            }
        }
    }
    return backfaces;
}

template <typename T>
void Put(std::ofstream& out, const T& value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(T));
}

template <typename T>
bool Get(std::ifstream& in, T& value) {
    return static_cast<bool>(in.read(reinterpret_cast<char*>(&value), sizeof(T)));
}

int16_t PackSnorm(float v) {
    return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
}

uint8_t PackUnorm(float v) {
    return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

// Octahedral normal encoding.
std::array<float, 2> OctEncode(const Vec3& n) {
    const float l1 = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    float x = n.x / l1, y = n.y / l1;
    if (n.z < 0.0f) {
        const float ox = (1.0f - std::fabs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - std::fabs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = ox;
        y = oy;
    }
    return {x, y};
}

Vec3 OctDecode(float x, float y) {
    Vec3 n(x, y, 1.0f - std::fabs(x) - std::fabs(y));
    if (n.z < 0.0f) {
        const float ox = (1.0f - std::fabs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - std::fabs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f);
        n.x = ox;
        n.y = oy;
    }
    return vnorm(n);
}

} // namespace

Vec3 ProbeRayDirection(uint32_t i, uint32_t n) {
    const float golden = kPi * (3.0f - std::sqrt(5.0f));
    const float y = 1.0f - (static_cast<float>(i) + 0.5f) * 2.0f / static_cast<float>(n);
    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    const float phi = golden * static_cast<float>(i);
    return Vec3(r * std::cos(phi), y, r * std::sin(phi));
}

ProbeBake BakeProbeVolume(const ProbeBakeGeometry& geometry, const Vec3& center,
                          const ProbeVolumeComponent& volume, uint32_t raysPerProbe) {
    ProbeBake bake;
    bake.center = center;
    bake.size = volume.size;
    bake.probeCounts[0] = std::max(1, volume.probeCountX);
    bake.probeCounts[1] = std::max(1, volume.probeCountY);
    bake.probeCounts[2] = std::max(1, volume.probeCountZ);
    bake.raysPerProbe = raysPerProbe;
    bake.geometrySignature = ProbeBakeGeometrySignature(geometry);
    const size_t probes = static_cast<size_t>(bake.probeCounts[0]) * bake.probeCounts[1] * bake.probeCounts[2];
    bake.probeOffsets.assign(probes, Vec3());
    bake.hits.assign(probes * raysPerProbe, ProbeRayHit{});
    if (raysPerProbe == 0) {
        return bake;
    }

    float spacing = std::numeric_limits<float>::max();
    const float sizes[3] = {volume.size.x, volume.size.y, volume.size.z};
    for (int a = 0; a < 3; ++a) {
        if (bake.probeCounts[a] > 1) {
            spacing = std::min(spacing, sizes[a] / static_cast<float>(bake.probeCounts[a] - 1));
        }
    }
    // Relocated probes stay within their own cell so neighbouring probes never swap places.
    const float maxOffset = spacing == std::numeric_limits<float>::max() ? 0.0f : 0.45f * spacing;

    const BakeBvh bvh(geometry.triangles);
    auto bakeProbe = [&](size_t index) {
        const int x = static_cast<int>(index % bake.probeCounts[0]);
        const int y = static_cast<int>((index / bake.probeCounts[0]) % bake.probeCounts[1]);
        const int z = static_cast<int>(index / (static_cast<size_t>(bake.probeCounts[0]) * bake.probeCounts[1]));
        const Vec3 gridPos = vadd(center, volume.ProbeOffset(x, y, z));
        ProbeRayHit* out = &bake.hits[index * raysPerProbe];
        float closest = 0.0f;
        Vec3 closestDir;
        const int backfaces = TraceProbe(bvh, geometry, gridPos, raysPerProbe, out, &closest, &closestDir);
        if (static_cast<float>(backfaces) <= kBackfaceInsideFraction * static_cast<float>(raysPerProbe) ||
            maxOffset <= 0.0f) {
            return;
        }
        // Step through the nearest backface, just past the surface, if that stays inside the cell.
        const float step = closest + 0.05f * maxOffset;
        if (step > maxOffset) {
            return;
        }
        const Vec3 offset = vscale(closestDir, step);
        std::vector<ProbeRayHit> moved(raysPerProbe);
        Vec3 unusedDir;
        const int movedBackfaces =
            TraceProbe(bvh, geometry, vadd(gridPos, offset), raysPerProbe, moved.data(), &closest, &unusedDir);
        if (movedBackfaces < backfaces) {
            bake.probeOffsets[index] = offset;
            std::copy(moved.begin(), moved.end(), out);
        }
    };

    const unsigned workers = std::max(1u, std::min(std::thread::hardware_concurrency(), 32u));
    std::vector<std::thread> threads;
    for (unsigned w = 0; w < workers; ++w) {
        threads.emplace_back([&, w]() {
            for (size_t i = w; i < probes; i += workers) {
                bakeProbe(i);
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    return bake;
}

uint64_t ProbeBakeGeometrySignature(const ProbeBakeGeometry& geometry) {
    // Per-triangle FNV-1a summed, so the order entities are visited in does not matter.
    uint64_t sum = 0;
    for (const ProbeBakeTriangle& t : geometry.triangles) {
        const ProbeBakeMaterial material =
            t.material < geometry.materials.size() ? geometry.materials[t.material] : ProbeBakeMaterial{};
        const float values[15] = {t.a.x, t.a.y, t.a.z, t.b.x, t.b.y, t.b.z, t.c.x, t.c.y, t.c.z,
                                  material.albedo.x, material.albedo.y, material.albedo.z,
                                  material.emissive.x, material.emissive.y, material.emissive.z};
        uint64_t hash = 14695981039346656037ull;
        const auto* bytes = reinterpret_cast<const unsigned char*>(values);
        for (size_t i = 0; i < sizeof(values); ++i) {
            hash = (hash ^ bytes[i]) * 1099511628211ull;
        }
        sum += hash;
    }
    return sum == 0 ? 1 : sum;
}

bool ProbeBakeMatchesVolume(const ProbeBake& bake, const Vec3& center, const ProbeVolumeComponent& volume) {
    constexpr float kTolerance = 1.0e-4f;
    return bake.probeCounts[0] == std::max(1, volume.probeCountX) &&
           bake.probeCounts[1] == std::max(1, volume.probeCountY) &&
           bake.probeCounts[2] == std::max(1, volume.probeCountZ) &&
           vlen(vsub(bake.size, volume.size)) <= kTolerance && vlen(vsub(bake.center, center)) <= kTolerance;
}

bool WriteProbeBake(const std::filesystem::path& path, const ProbeBake& bake, std::string& outError) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        outError = "Cannot write " + path.generic_string();
        return false;
    }
    out.write(kMagic, 4);
    Put(out, kVersion);
    Put(out, bake.center);
    Put(out, bake.size);
    for (int c : bake.probeCounts) Put(out, static_cast<int32_t>(c));
    Put(out, bake.raysPerProbe);
    Put(out, bake.geometrySignature);
    for (const Vec3& offset : bake.probeOffsets) Put(out, offset);
    for (const ProbeRayHit& hit : bake.hits) {
        Put(out, hit.distance);
        const auto oct = OctEncode(hit.distance >= 0.0f ? hit.normal : Vec3(0.0f, 1.0f, 0.0f));
        Put(out, PackSnorm(oct[0]));
        Put(out, PackSnorm(oct[1]));
        const uint8_t albedo[4] = {PackUnorm(hit.albedo.x), PackUnorm(hit.albedo.y), PackUnorm(hit.albedo.z),
                                   static_cast<uint8_t>(hit.backface ? 255 : 0)};
        out.write(reinterpret_cast<const char*>(albedo), 4);
        Put(out, hit.emissive);
    }
    if (!out) {
        outError = "Failed while writing " + path.generic_string();
        return false;
    }
    return true;
}

namespace {

bool ReadHeader(std::ifstream& in, const std::filesystem::path& path, ProbeBake& result, std::string& outError) {
    if (!in) {
        outError = "Cannot open " + path.generic_string();
        return false;
    }
    char magic[4];
    uint32_t version = 0;
    if (!in.read(magic, 4) || std::memcmp(magic, kMagic, 4) != 0 || !Get(in, version) || version < 1 ||
        version > kVersion) {
        outError = path.generic_string() + " is not a version 1-" + std::to_string(kVersion) + " probe bake";
        return false;
    }
    int32_t counts[3];
    if (!Get(in, result.center) || !Get(in, result.size) || !Get(in, counts[0]) || !Get(in, counts[1]) ||
        !Get(in, counts[2]) || !Get(in, result.raysPerProbe) ||
        (version >= 2 && !Get(in, result.geometrySignature))) {
        outError = path.generic_string() + " has a truncated header";
        return false;
    }
    for (int a = 0; a < 3; ++a) {
        if (counts[a] < 1 || counts[a] > 1024) {
            outError = path.generic_string() + " has an invalid probe count";
            return false;
        }
        result.probeCounts[a] = counts[a];
    }
    if (result.raysPerProbe == 0 || result.raysPerProbe > 4096) {
        outError = path.generic_string() + " has an invalid ray count";
        return false;
    }
    return true;
}

} // namespace

bool ReadProbeBakeHeader(const std::filesystem::path& path, ProbeBake& header, std::string& outError) {
    std::ifstream in(path, std::ios::binary);
    ProbeBake result;
    if (!ReadHeader(in, path, result, outError)) {
        return false;
    }
    header = std::move(result);
    return true;
}

bool ReadProbeBake(const std::filesystem::path& path, ProbeBake& bake, std::string& outError) {
    std::ifstream in(path, std::ios::binary);
    ProbeBake result;
    if (!ReadHeader(in, path, result, outError)) {
        return false;
    }
    const uint64_t probes =
        static_cast<uint64_t>(result.probeCounts[0]) * result.probeCounts[1] * result.probeCounts[2];
    constexpr uint64_t kHitBytes = sizeof(float) + 2 * sizeof(int16_t) + 4 + sizeof(Vec3);
    const uint64_t payload = probes * sizeof(Vec3) + probes * result.raysPerProbe * kHitBytes;
    const std::streamoff dataStart = in.tellg();
    in.seekg(0, std::ios::end);
    const std::streamoff fileEnd = in.tellg();
    in.seekg(dataStart);
    if (dataStart < 0 || fileEnd < dataStart || payload > static_cast<uint64_t>(fileEnd - dataStart)) {
        outError = path.generic_string() + " is truncated";
        return false;
    }
    result.probeOffsets.resize(probes);
    for (Vec3& offset : result.probeOffsets) {
        if (!Get(in, offset)) {
            outError = path.generic_string() + " is truncated";
            return false;
        }
    }
    result.hits.resize(probes * result.raysPerProbe);
    for (ProbeRayHit& hit : result.hits) {
        int16_t ox = 0, oy = 0;
        uint8_t albedo[4];
        if (!Get(in, hit.distance) || !Get(in, ox) || !Get(in, oy) ||
            !in.read(reinterpret_cast<char*>(albedo), 4) || !Get(in, hit.emissive)) {
            outError = path.generic_string() + " is truncated";
            return false;
        }
        hit.normal = OctDecode(ox / 32767.0f, oy / 32767.0f);
        hit.albedo = Vec3(albedo[0] / 255.0f, albedo[1] / 255.0f, albedo[2] / 255.0f);
        hit.backface = albedo[3] > 127;
    }
    bake = std::move(result);
    return true;
}

} // namespace Hephaestus
