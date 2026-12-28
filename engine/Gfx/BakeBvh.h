#pragma once

#include "ProbeBake.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

// The CPU ray tracer shared by the bakers (probe volumes, ProbeBake.cpp; surface detail, DetailBake.cpp): a median
// split BVH over triangles and a closest-hit query. It works on any machine and is the reference the GPU bakers
// are checked against.
namespace Hephaestus {

struct BakeAabb {
    Vec3 min{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
             std::numeric_limits<float>::max()};
    Vec3 max{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
             -std::numeric_limits<float>::max()};

    void Grow(const Vec3& p) {
        min = v3(std::min(min.x, p.x), std::min(min.y, p.y), std::min(min.z, p.z));
        max = v3(std::max(max.x, p.x), std::max(max.y, p.y), std::max(max.z, p.z));
    }
    void Grow(const BakeAabb& b) {
        Grow(b.min);
        Grow(b.max);
    }
};

struct BakeBvhNode {
    BakeAabb bounds;
    uint32_t first = 0;  // first child index for inner nodes, first triangle for leaves
    uint32_t count = 0;  // triangle count; 0 for inner nodes
};

class BakeBvh {
public:
    explicit BakeBvh(const std::vector<ProbeBakeTriangle>& triangles) : m_tris(triangles) {
        m_order.resize(triangles.size());
        for (uint32_t i = 0; i < m_order.size(); ++i) m_order[i] = i;
        m_centroids.resize(triangles.size());
        for (size_t i = 0; i < triangles.size(); ++i) {
            const auto& t = triangles[i];
            m_centroids[i] = vscale(vadd(vadd(t.a, t.b), t.c), 1.0f / 3.0f);
        }
        if (!triangles.empty()) {
            m_nodes.reserve(triangles.size() * 2);
            m_nodes.push_back({});
            build(0, 0, static_cast<uint32_t>(triangles.size()));
        }
    }

    // Closest hit along origin + t * dir, t in (0, maxT).
    bool Intersect(const Vec3& origin, const Vec3& dir, float& outT, uint32_t& outTri) const {
        Vec2 barycentric;
        return Intersect(origin, dir, outT, outTri, barycentric);
    }
    // The same, with the hit's barycentric coordinates (weights of b and c).
    bool Intersect(const Vec3& origin, const Vec3& dir, float& outT, uint32_t& outTri, Vec2& outBarycentric) const {
        if (m_nodes.empty()) return false;
        const Vec3 inv(1.0f / dir.x, 1.0f / dir.y, 1.0f / dir.z);
        float best = std::numeric_limits<float>::max();
        bool hit = false;
        uint32_t stack[64];  // median splits bound the depth by log2(triangle count) + 1
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const BakeBvhNode& node = m_nodes[stack[--top]];
            if (!hitsBox(node.bounds, origin, inv, best)) continue;
            if (node.count > 0) {
                for (uint32_t i = 0; i < node.count; ++i) {
                    const uint32_t tri = m_order[node.first + i];
                    float t, u, v;
                    if (intersectTriangle(m_tris[tri], origin, dir, t, u, v) && t < best) {
                        best = t;
                        outTri = tri;
                        outBarycentric = Vec2(u, v);
                        hit = true;
                    }
                }
            } else {
                stack[top++] = node.first;
                stack[top++] = node.first + 1;
            }
        }
        outT = best;
        return hit;
    }

private:
    void build(uint32_t nodeIndex, uint32_t first, uint32_t count) {
        BakeAabb bounds, centroidBounds;
        for (uint32_t i = first; i < first + count; ++i) {
            const auto& t = m_tris[m_order[i]];
            bounds.Grow(t.a);
            bounds.Grow(t.b);
            bounds.Grow(t.c);
            centroidBounds.Grow(m_centroids[m_order[i]]);
        }
        m_nodes[nodeIndex].bounds = bounds;
        const Vec3 extent = vsub(centroidBounds.max, centroidBounds.min);
        const int axis = extent.x > extent.y ? (extent.x > extent.z ? 0 : 2) : (extent.y > extent.z ? 1 : 2);
        const float axisExtent = axis == 0 ? extent.x : axis == 1 ? extent.y : extent.z;
        if (count <= 4 || axisExtent <= 0.0f) {
            m_nodes[nodeIndex].first = first;
            m_nodes[nodeIndex].count = count;
            return;
        }
        auto key = [&](uint32_t tri) {
            const Vec3& c = m_centroids[tri];
            return axis == 0 ? c.x : axis == 1 ? c.y : c.z;
        };
        const uint32_t mid = first + count / 2;
        std::nth_element(m_order.begin() + first, m_order.begin() + mid, m_order.begin() + first + count,
                         [&](uint32_t l, uint32_t r) { return key(l) < key(r); });
        const uint32_t left = static_cast<uint32_t>(m_nodes.size());
        m_nodes.push_back({});
        m_nodes.push_back({});
        m_nodes[nodeIndex].first = left;
        m_nodes[nodeIndex].count = 0;
        build(left, first, mid - first);
        build(left + 1, mid, first + count - mid);
    }

    static bool hitsBox(const BakeAabb& b, const Vec3& o, const Vec3& inv, float maxT) {
        float t0 = 0.0f, t1 = maxT;
        const float lo[3] = {b.min.x, b.min.y, b.min.z};
        const float hi[3] = {b.max.x, b.max.y, b.max.z};
        const float org[3] = {o.x, o.y, o.z};
        const float id[3] = {inv.x, inv.y, inv.z};
        for (int a = 0; a < 3; ++a) {
            float tn = (lo[a] - org[a]) * id[a];
            float tf = (hi[a] - org[a]) * id[a];
            if (tn > tf) std::swap(tn, tf);
            t0 = std::max(t0, tn);
            t1 = std::min(t1, tf);
            if (t0 > t1) return false;
        }
        return true;
    }

    static bool intersectTriangle(const ProbeBakeTriangle& tri, const Vec3& o, const Vec3& d, float& t, float& u, float& v) {
        const Vec3 e1 = vsub(tri.b, tri.a);
        const Vec3 e2 = vsub(tri.c, tri.a);
        const Vec3 p = vcross(d, e2);
        const float det = vdot(e1, p);
        if (std::fabs(det) < 1.0e-12f) return false;
        const float invDet = 1.0f / det;
        const Vec3 s = vsub(o, tri.a);
        u = vdot(s, p) * invDet;
        if (u < 0.0f || u > 1.0f) return false;
        const Vec3 q = vcross(s, e1);
        v = vdot(d, q) * invDet;
        if (v < 0.0f || u + v > 1.0f) return false;
        t = vdot(e2, q) * invDet;
        return t > 1.0e-5f;
    }

    const std::vector<ProbeBakeTriangle>& m_tris;
    std::vector<uint32_t> m_order;
    std::vector<Vec3> m_centroids;
    std::vector<BakeBvhNode> m_nodes;
};

} // namespace Hephaestus
