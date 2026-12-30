#include "RenderVisibility.h"

#include "RenderScene.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

namespace Hephaestus {

bool IsUsableAabb(const AABB& box)
{
    const float values[6] = {box.min.x, box.min.y, box.min.z, box.max.x, box.max.y, box.max.z};
    for (float value : values) {
        if (!std::isfinite(value)) return false;
    }
    return !IsEmptyAabb(box);
}

void ExpandAabb(AABB& box, const Vec3& p)
{
    box.min = Vec3(std::min(box.min.x, p.x), std::min(box.min.y, p.y), std::min(box.min.z, p.z));
    box.max = Vec3(std::max(box.max.x, p.x), std::max(box.max.y, p.y), std::max(box.max.z, p.z));
}

void ExpandAabb(AABB& box, const AABB& other)
{
    if (IsEmptyAabb(other)) return;
    ExpandAabb(box, other.min);
    ExpandAabb(box, other.max);
}

AABB TransformAabb(const AABB& box, const Mat4& matrix)
{
    AABB out = EmptyAabb();
    for (int i = 0; i < 8; ++i) {
        const Vec3 corner((i & 1) ? box.max.x : box.min.x, (i & 2) ? box.max.y : box.min.y,
                          (i & 4) ? box.max.z : box.min.z);
        ExpandAabb(out, Mat4::TransformPoint(matrix, corner));
    }
    return out;
}

AABB PosedSkinBounds(const SkinBounds& skin, const Mat4* palette, size_t paletteSize)
{
    AABB out = EmptyAabb();
    for (size_t bone = 0; bone < skin.bones.size(); ++bone) {
        if (IsEmptyAabb(skin.bones[bone])) continue;
        ExpandAabb(out, bone < paletteSize ? TransformAabb(skin.bones[bone], palette[bone]) : skin.bones[bone]);
    }
    if (skin.includeOrigin) ExpandAabb(out, Vec3(0.0f, 0.0f, 0.0f));
    return out;
}

bool AabbIntersectsSphere(const AABB& box, const Vec3& center, float radius)
{
    const double dx = std::max({static_cast<double>(box.min.x) - center.x, 0.0, static_cast<double>(center.x) - box.max.x});
    const double dy = std::max({static_cast<double>(box.min.y) - center.y, 0.0, static_cast<double>(center.y) - box.max.y});
    const double dz = std::max({static_cast<double>(box.min.z) - center.z, 0.0, static_cast<double>(center.z) - box.max.z});
    // Not finite (no usable box or range): keep the object.
    const double d2 = dx * dx + dy * dy + dz * dz, r = radius;
    return !(d2 > r * r);
}

// ── Frustum ─────────────────────────────────────────────────────────────────

Frustum Frustum::FromViewProjection(const Mat4& view, const Mat4& projection)
{
    double vp[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) {
                sum += static_cast<double>(projection.m[k * 4 + row]) * static_cast<double>(view.m[col * 4 + k]);
            }
            vp[col * 4 + row] = sum;
        }
    }
    auto row = [&](int r, double out[4]) {
        for (int c = 0; c < 4; ++c) out[c] = vp[c * 4 + r];
    };
    double r0[4], r1[4], r2[4], r3[4];
    row(0, r0);
    row(1, r1);
    row(2, r2);
    row(3, r3);
    // Clip space: -w <= x <= w, -w <= y <= w, 0 <= z <= w.
    double planes[6][4];
    // Sum of |terms| combined into each plane's normal and offset: the scale of their float rounding error.
    double magnitude[6][4] = {};
    for (int c = 0; c < 4; ++c) {
        planes[0][c] = r3[c] + r0[c];
        planes[1][c] = r3[c] - r0[c];
        planes[2][c] = r3[c] + r1[c];
        planes[3][c] = r3[c] - r1[c];
        planes[4][c] = r2[c];
        planes[5][c] = r3[c] - r2[c];
        magnitude[0][c] = magnitude[1][c] = std::abs(r3[c]) + std::abs(r0[c]);
        magnitude[2][c] = magnitude[3][c] = std::abs(r3[c]) + std::abs(r1[c]);
        magnitude[4][c] = std::abs(r2[c]);
        magnitude[5][c] = std::abs(r3[c]) + std::abs(r2[c]);
    }
    Frustum out;
    out.valid = true;
    for (int p = 0; p < 6; ++p) {
        const double length =
            std::sqrt(planes[p][0] * planes[p][0] + planes[p][1] * planes[p][1] + planes[p][2] * planes[p][2]);
        if (!(length > 1e-12) || !std::isfinite(length) || !std::isfinite(planes[p][3])) {
            out.valid = false;
            return out;
        }
        out.planes[p] = Vec4(static_cast<float>(planes[p][0] / length), static_cast<float>(planes[p][1] / length),
                             static_cast<float>(planes[p][2] / length), static_cast<float>(planes[p][3] / length));
        // The matrices are float: each term carries ~1 ulp, amplified by any cancellation in the sum (2 ulp margin).
        const double normalError = magnitude[p][0] + magnitude[p][1] + magnitude[p][2];
        out.relTolerance[p] = static_cast<float>(std::max(1.0e-5, 2.0 * FLT_EPSILON * normalError / length));
        out.absTolerance[p] = static_cast<float>(2.0 * FLT_EPSILON * magnitude[p][3] / length);
    }
    return out;
}

Frustum::Result Frustum::Classify(const AABB& box) const
{
    if (!valid) return Result::Intersects;
    const Vec3 c((box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f, (box.min.z + box.max.z) * 0.5f);
    const Vec3 e((box.max.x - box.min.x) * 0.5f, (box.max.y - box.min.y) * 0.5f, (box.max.z - box.min.z) * 0.5f);
    bool inside = true;
    for (int p = 0; p < planeCount; ++p) {
        const Vec4& plane = planes[p];
        const float nc = plane.x * c.x + plane.y * c.y + plane.z * c.z;
        const float r = std::abs(plane.x) * e.x + std::abs(plane.y) * e.y + std::abs(plane.z) * e.z;
        const float distance = nc + plane.w;
        // Rounding in the plane, the center/extent split and this sum is below this margin, so a box touching a
        // plane is never reported outside.
        const float tolerance = relTolerance[p] * (std::abs(nc) + std::abs(plane.w) + r) + absTolerance[p] + 1.0e-6f;
        if (distance + r < -tolerance) return Result::Outside;
        if (distance - r < tolerance) inside = false;
    }
    return inside ? Result::Inside : Result::Intersects;
}

bool Frustum::AddPlane(const Vec4& plane, float tolerance)
{
    if (planeCount >= kMaxPlanes || !std::isfinite(plane.x) || !std::isfinite(plane.y) || !std::isfinite(plane.z) ||
        !std::isfinite(plane.w) || !std::isfinite(tolerance)) {
        return false;
    }
    planes[planeCount] = plane;
    relTolerance[planeCount] = 1.0e-5f;
    absTolerance[planeCount] = std::max(tolerance, 0.0f);
    ++planeCount;
    return true;
}

namespace {

/// Inverse of a column-major 4x4 matrix in double; false when singular.
bool InvertDouble(const Mat4& matrix, double out[16])
{
    double m[16];
    for (int i = 0; i < 16; ++i) m[i] = matrix.m[i];
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!(std::abs(det) > 1e-300) || !std::isfinite(det)) return false;
    for (int i = 0; i < 16; ++i) out[i] = inv[i] / det;
    return true;
}

struct D3 {
    double x, y, z;
};

D3 TransformD(const double m[16], double x, double y, double z, double w, double* outW = nullptr)
{
    const double rx = m[0] * x + m[4] * y + m[8] * z + m[12] * w;
    const double ry = m[1] * x + m[5] * y + m[9] * z + m[13] * w;
    const double rz = m[2] * x + m[6] * y + m[10] * z + m[14] * w;
    const double rw = m[3] * x + m[7] * y + m[11] * z + m[15] * w;
    if (outW) *outW = rw;
    return {rx, ry, rz};
}

} // namespace

int AddCascadeReceiverPlanes(Frustum& cascade, const Mat4& cameraView, const Mat4& cameraProjection,
                             float nearDepth, float farDepth, const Vec3& lightDirection, float margin)
{
    double invProj[16], invView[16];
    if (!cascade.valid || !InvertDouble(cameraProjection, invProj) || !InvertDouble(cameraView, invView)) return 0;
    if (!std::isfinite(nearDepth) || !std::isfinite(farDepth) || !std::isfinite(margin) || margin < 0.0f) return 0;
    // Corners of the camera frustum in view space at the near (NDC z = 0) and far (z = 1) planes.
    D3 corners[8];
    int count = 0;
    for (int i = 0; i < 4; ++i) {
        const double nx = (i & 1) ? 1.0 : -1.0, ny = (i & 2) ? 1.0 : -1.0;
        double wn = 0.0, wf = 0.0;
        D3 n = TransformD(invProj, nx, ny, 0.0, 1.0, &wn);
        D3 f = TransformD(invProj, nx, ny, 1.0, 1.0, &wf);
        if (!(std::abs(wn) > 1e-300) || !(std::abs(wf) > 1e-300)) return 0;
        n = {n.x / wn, n.y / wn, n.z / wn};
        f = {f.x / wf, f.y / wf, f.z / wf};
        if (!(f.z > n.z)) return 0; // view-space depth must grow from near to far
        // The slice, clamped to the frustum: receivers exist only between its near and far planes.
        const double d0 = std::clamp(static_cast<double>(nearDepth), n.z, f.z);
        const double d1 = std::clamp(static_cast<double>(farDepth), n.z, f.z);
        if (!(d1 > d0)) return 0;
        for (double d : {d0, d1}) {
            const double t = (d - n.z) / (f.z - n.z);
            const D3 v{n.x + (f.x - n.x) * t, n.y + (f.y - n.y) * t, d};
            corners[count++] = TransformD(invView, v.x, v.y, v.z, 1.0);
        }
    }
    // A basis perpendicular to the light; points project to (u, v).
    const double lx = lightDirection.x, ly = lightDirection.y, lz = lightDirection.z;
    const double ll = std::sqrt(lx * lx + ly * ly + lz * lz);
    if (!(ll > 1e-12) || !std::isfinite(ll)) return 0;
    const D3 L{lx / ll, ly / ll, lz / ll};
    const D3 helper = std::abs(L.y) < 0.9 ? D3{0, 1, 0} : D3{1, 0, 0};
    D3 U{L.y * helper.z - L.z * helper.y, L.z * helper.x - L.x * helper.z, L.x * helper.y - L.y * helper.x};
    const double ul = std::sqrt(U.x * U.x + U.y * U.y + U.z * U.z);
    U = {U.x / ul, U.y / ul, U.z / ul};
    const D3 V{L.y * U.z - L.z * U.y, L.z * U.x - L.x * U.z, L.x * U.y - L.y * U.x};
    struct P2 {
        double u, v;
    };
    P2 points[8];
    double extent = 0.0;
    for (int i = 0; i < 8; ++i) {
        const D3& c = corners[i];
        points[i] = {c.x * U.x + c.y * U.y + c.z * U.z, c.x * V.x + c.y * V.y + c.z * V.z};
        extent = std::max({extent, std::abs(c.x), std::abs(c.y), std::abs(c.z)});
    }
    // Convex hull (monotone chain), counter-clockwise.
    std::sort(points, points + 8, [](const P2& a, const P2& b) { return a.u < b.u || (a.u == b.u && a.v < b.v); });
    P2 hull[16];
    int h = 0;
    auto cross = [](const P2& o, const P2& a, const P2& b) { return (a.u - o.u) * (b.v - o.v) - (a.v - o.v) * (b.u - o.u); };
    for (int i = 0; i < 8; ++i) {
        while (h >= 2 && cross(hull[h - 2], hull[h - 1], points[i]) <= 0.0) --h;
        hull[h++] = points[i];
    }
    for (int i = 6, lower = h + 1; i >= 0; --i) {
        while (h >= lower && cross(hull[h - 2], hull[h - 1], points[i]) <= 0.0) --h;
        hull[h++] = points[i];
    }
    --h; // the last point repeats the first
    if (h < 3) return 0; // degenerate outline (slice seen edge-on along the light): keep the cascade's own planes
    // Float rounding of the matrices and corners, at the scale of the coordinates involved.
    const float tolerance = static_cast<float>(1.0e-5 * (extent + margin) + 1.0e-4);
    int added = 0;
    for (int i = 0; i < h; ++i) {
        const P2& a = hull[i];
        const P2& b = hull[(i + 1) % h];
        double eu = b.u - a.u, ev = b.v - a.v;
        const double len = std::sqrt(eu * eu + ev * ev);
        if (!(len > 1e-12)) continue;
        // Counter-clockwise hull: the inside is to the left of each edge; inward normal (-ev, eu).
        const double nu = -ev / len, nv = eu / len;
        const D3 n{nu * U.x + nv * V.x, nu * U.y + nv * V.y, nu * U.z + nv * V.z};
        const double d = -(nu * a.u + nv * a.v) + margin;
        if (cascade.AddPlane(Vec4(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z),
                                  static_cast<float>(d)),
                             tolerance)) {
            ++added;
        }
    }
    // Test the receiver planes first: they reject most casters, and Classify stops at the first outside plane.
    const int first = cascade.planeCount - added;
    std::rotate(cascade.planes, cascade.planes + first, cascade.planes + cascade.planeCount);
    std::rotate(cascade.relTolerance, cascade.relTolerance + first, cascade.relTolerance + cascade.planeCount);
    std::rotate(cascade.absTolerance, cascade.absTolerance + first, cascade.absTolerance + cascade.planeCount);
    return added;
}

// ── Per-view results ────────────────────────────────────────────────────────

void RenderVisibilitySet::Begin(size_t slotCount)
{
    if (++m_serial == 0) {
        std::fill(m_stamp.begin(), m_stamp.end(), 0u);
        m_serial = 1;
    }
    if (m_stamp.size() < slotCount) m_stamp.resize(slotCount, 0u);
    m_visible = 0;
}

void RenderVisibilitySet::MarkAll()
{
    std::fill(m_stamp.begin(), m_stamp.end(), m_serial);
    m_visible = static_cast<uint32_t>(m_stamp.size());
}

const char* VisibilityModeName(VisibilityMode mode)
{
    switch (mode) {
    case VisibilityMode::Off: return "off";
    case VisibilityMode::Linear: return "linear";
    case VisibilityMode::Spatial: return "spatial";
    }
    return "spatial";
}

bool ParseVisibilityMode(const char* text, VisibilityMode& mode)
{
    if (!text) return false;
    for (VisibilityMode candidate : {VisibilityMode::Off, VisibilityMode::Linear, VisibilityMode::Spatial}) {
        if (std::strcmp(text, VisibilityModeName(candidate)) == 0) {
            mode = candidate;
            return true;
        }
    }
    return false;
}

VisibilityQueryStats QueryVisibility(const RenderScene& scene, const Frustum& frustum, VisibilityMode mode,
                                     RenderVisibilitySet& out)
{
    const auto start = std::chrono::steady_clock::now();
    VisibilityQueryStats stats;
    stats.candidates = static_cast<uint32_t>(scene.Objects().size());
    out.Begin(scene.SlotCount());
    if (mode == VisibilityMode::Off || !frustum.valid) {
        out.MarkAll();
    } else if (mode == VisibilityMode::Linear) {
        for (const RenderObject* object : scene.Objects()) {
            if (object->boundsUnknown) {
                ++stats.fallback;
                out.MarkVisible(object->id.index);
                continue;
            }
            ++stats.boxesTested;
            if (frustum.Intersects(object->worldBounds)) out.MarkVisible(object->id.index);
        }
    } else {
        scene.Spatial().Query(frustum, [](const AABB&) { return true; }, [&](uint32_t slot) { out.MarkVisible(slot); },
                              stats);
    }
    stats.visible = out.VisibleCount();
    stats.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    return stats;
}

VisibilityQueryStats QueryShadowCasters(const RenderScene& scene, const Frustum& frustum,
                                        const ShadowLightRange* range, VisibilityMode mode, RenderVisibilitySet& out)
{
    if (!range) return QueryVisibility(scene, frustum, mode, out);
    const auto start = std::chrono::steady_clock::now();
    VisibilityQueryStats stats;
    stats.candidates = static_cast<uint32_t>(scene.Objects().size());
    out.Begin(scene.SlotCount());
    const auto inRange = [range](const AABB& box) { return AabbIntersectsSphere(box, range->center, range->radius); };
    if (mode == VisibilityMode::Spatial && frustum.valid) {
        scene.Spatial().Query(frustum, inRange, [&](uint32_t slot) { out.MarkVisible(slot); }, stats);
    } else {
        const bool testFrustum = mode == VisibilityMode::Linear && frustum.valid;
        for (const RenderObject* object : scene.Objects()) {
            if (object->boundsUnknown) {
                ++stats.fallback;
                out.MarkVisible(object->id.index);
                continue;
            }
            ++stats.boxesTested;
            if (testFrustum && !frustum.Intersects(object->worldBounds)) continue;
            if (inRange(object->worldBounds)) out.MarkVisible(object->id.index);
        }
    }
    stats.visible = out.VisibleCount();
    stats.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    return stats;
}

// ── Spatial index ───────────────────────────────────────────────────────────

namespace {

template <class T>
void Release(std::vector<T>& values)
{
    std::vector<T>().swap(values);
}

float Centroid(const AABB& box, int axis)
{
    return axis == 0 ? box.min.x + box.max.x : axis == 1 ? box.min.y + box.max.y : box.min.z + box.max.z;
}

} // namespace

void RenderSpatialIndex::Clear()
{
    Release(m_slots);
    Release(m_entries);
    Release(m_nodes);
    Release(m_list);
    Release(m_fallback);
    const uint64_t rebuilds = m_stats.rebuilds;
    m_stats = Stats{};
    m_stats.rebuilds = rebuilds;
}

void RenderSpatialIndex::BeginSync()
{
    m_stats.upserts = 0;
    m_stats.removals = 0;
    m_stats.rebuiltThisSync = false;
}

void RenderSpatialIndex::detach(uint32_t slot)
{
    SlotState& state = m_slots[slot];
    auto swapRemove = [&](std::vector<Entry>& list) {
        const Entry last = list.back();
        list[state.position] = last;
        m_slots[last.slot].position = state.position;
        list.pop_back();
    };
    switch (state.where) {
    case Where::Tree:
        m_entries[state.position].generation = 0;
        ++m_stats.deadEntries;
        break;
    case Where::List: swapRemove(m_list); break;
    case Where::Fallback: swapRemove(m_fallback); break;
    case Where::None: break;
    }
    state.where = Where::None;
}

void RenderSpatialIndex::Upsert(uint32_t slot, uint32_t generation, const AABB& bounds, bool fallback, uint64_t sync)
{
    if (slot >= m_slots.size()) m_slots.resize(slot + 1);
    ++m_stats.upserts;
    SlotState& state = m_slots[slot];
    if (state.where != Where::None && state.generation != generation) detach(slot);
    state.generation = generation;
    state.changedSync = sync;
    if (fallback) {
        if (state.where == Where::Fallback) return;
        detach(slot);
        state.where = Where::Fallback;
        state.position = static_cast<uint32_t>(m_fallback.size());
        m_fallback.push_back({bounds, slot, generation});
        return;
    }
    if (state.where == Where::List) {
        m_list[state.position].box = bounds;
        return;
    }
    detach(slot);
    state.where = Where::List;
    state.position = static_cast<uint32_t>(m_list.size());
    m_list.push_back({bounds, slot, generation});
}

void RenderSpatialIndex::Remove(uint32_t slot)
{
    if (slot >= m_slots.size() || m_slots[slot].where == Where::None) return;
    ++m_stats.removals;
    detach(slot);
    m_slots[slot].generation = 0;
}

void RenderSpatialIndex::EndSync(uint64_t sync)
{
    const auto start = std::chrono::steady_clock::now();
    uint32_t settled = 0;
    for (const Entry& entry : m_list) {
        if (sync - m_slots[entry.slot].changedSync >= kSettleSyncs) ++settled;
    }
    const uint32_t live = static_cast<uint32_t>(m_entries.size()) - m_stats.deadEntries;
    const uint32_t stale = settled + m_stats.deadEntries;
    if (stale > 0 && stale >= std::max<uint32_t>(32u, live / 8)) {
        rebuild(sync);
    }
    m_stats.treeObjects = static_cast<uint32_t>(m_entries.size()) - m_stats.deadEntries;
    m_stats.listObjects = static_cast<uint32_t>(m_list.size());
    m_stats.fallbackObjects = static_cast<uint32_t>(m_fallback.size());
    m_stats.nodes = static_cast<uint32_t>(m_nodes.size());
    updateMemory();
    m_stats.updateMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void RenderSpatialIndex::rebuild(uint64_t sync)
{
    const auto start = std::chrono::steady_clock::now();
    std::vector<Entry> entries;
    entries.reserve(m_entries.size() - m_stats.deadEntries + m_list.size());
    for (const Entry& entry : m_entries) {
        if (entry.generation != 0) entries.push_back(entry);
    }
    std::vector<Entry> moving;
    for (const Entry& entry : m_list) {
        (sync - m_slots[entry.slot].changedSync >= kSettleSyncs ? entries : moving).push_back(entry);
    }
    m_entries = std::move(entries);
    m_list = std::move(moving);
    m_nodes.clear();
    m_stats.deadEntries = 0;
    if (!m_entries.empty()) {
        m_nodes.reserve(2 * (m_entries.size() / kLeafSize + 1));
        build(0, static_cast<uint32_t>(m_entries.size()));
    }
    for (uint32_t i = 0; i < m_entries.size(); ++i) {
        SlotState& state = m_slots[m_entries[i].slot];
        state.where = Where::Tree;
        state.position = i;
    }
    for (uint32_t i = 0; i < m_list.size(); ++i) {
        m_slots[m_list[i].slot].position = i;
    }
    ++m_stats.rebuilds;
    m_stats.rebuiltThisSync = true;
    m_stats.lastBuildObjects = static_cast<uint32_t>(m_entries.size());
    m_stats.lastBuildMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

uint32_t RenderSpatialIndex::build(uint32_t first, uint32_t count)
{
    const uint32_t index = static_cast<uint32_t>(m_nodes.size());
    m_nodes.emplace_back();
    AABB box = EmptyAabb();
    AABB centroids = EmptyAabb();
    for (uint32_t i = first; i < first + count; ++i) {
        const AABB& entryBox = m_entries[i].box;
        ExpandAabb(box, entryBox);
        ExpandAabb(centroids, Vec3(Centroid(entryBox, 0), Centroid(entryBox, 1), Centroid(entryBox, 2)));
    }
    m_nodes[index].box = box;
    m_nodes[index].first = first;
    m_nodes[index].count = count;
    if (count <= kLeafSize) {
        m_nodes[index].leaf = true;
        m_nodes[index].skip = index + 1;
        return index;
    }
    const Vec3 extent = vsub(centroids.max, centroids.min);
    const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : extent.y >= extent.z ? 1 : 2;
    const uint32_t half = count / 2;
    std::nth_element(m_entries.begin() + first, m_entries.begin() + first + half, m_entries.begin() + first + count,
                     [axis](const Entry& a, const Entry& b) { return Centroid(a.box, axis) < Centroid(b.box, axis); });
    build(first, half);
    build(first + half, count - half);
    m_nodes[index].skip = static_cast<uint32_t>(m_nodes.size());
    return index;
}

void RenderSpatialIndex::updateMemory()
{
    m_stats.memoryBytes = m_slots.capacity() * sizeof(SlotState) + m_entries.capacity() * sizeof(Entry) +
                          m_nodes.capacity() * sizeof(Node) + m_list.capacity() * sizeof(Entry) +
                          m_fallback.capacity() * sizeof(Entry);
}

std::string RenderSpatialIndex::Validate() const
{
    size_t tree = 0, list = 0, fallback = 0;
    for (uint32_t slot = 0; slot < m_slots.size(); ++slot) {
        const SlotState& state = m_slots[slot];
        const std::vector<Entry>* container = state.where == Where::Tree     ? &m_entries
                                              : state.where == Where::List   ? &m_list
                                              : state.where == Where::Fallback ? &m_fallback
                                                                               : nullptr;
        if (!container) continue;
        if (state.position >= container->size() || (*container)[state.position].slot != slot ||
            (*container)[state.position].generation != state.generation || state.generation == 0) {
            return "slot " + std::to_string(slot) + " does not match its entry";
        }
        (state.where == Where::Tree ? tree : state.where == Where::List ? list : fallback)++;
    }
    size_t liveTree = 0;
    for (const Entry& entry : m_entries) liveTree += entry.generation != 0;
    if (liveTree != tree || list != m_list.size() || fallback != m_fallback.size()) {
        return "entry counts differ from slot states";
    }
    for (const Node& node : m_nodes) {
        for (uint32_t e = node.first; e < node.first + node.count; ++e) {
            const AABB& box = m_entries[e].box;
            if (box.min.x < node.box.min.x || box.min.y < node.box.min.y || box.min.z < node.box.min.z ||
                box.max.x > node.box.max.x || box.max.y > node.box.max.y || box.max.z > node.box.max.z) {
                return "a node box does not contain its entries";
            }
        }
    }
    return {};
}

} // namespace Hephaestus
