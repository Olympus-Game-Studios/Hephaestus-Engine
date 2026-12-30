#pragma once

/**
 * @file RenderVisibility.h
 * @brief Per-view visibility over RenderScene records: conservative frustum tests, the spatial index a
 * RenderScene maintains over its mesh records, per-view results, and skinned-mesh bounds helpers.
 *
 * Renderer-independent: no GPU types and no knowledge of passes or pipelines. A view (an editor viewport, the
 * game camera, a preview, a future renderer's camera) builds a Frustum from its view and projection matrices and
 * queries the scene into its own RenderVisibilitySet. Authored visibility (MeshRenderer flags), consumer
 * eligibility (shadow, ray tracing, probes) and camera visibility stay separate: a query only answers "may this
 * record's bounds intersect this view", so an object outside one view remains available to every other view and
 * technique.
 *
 * Every test is conservative: an object reported outside is outside (no false negatives); an object reported
 * visible may not be (false positives are allowed).
 */

#include "../Core/Math.h"

#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Hephaestus {

class RenderScene;

/// An AABB that contains nothing (min > max); Expand() of an empty box gives the expanded point or box.
inline AABB EmptyAabb() { return AABB(Vec3(FLT_MAX, FLT_MAX, FLT_MAX), Vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX)); }
inline bool IsEmptyAabb(const AABB& box) { return box.min.x > box.max.x || box.min.y > box.max.y || box.min.z > box.max.z; }
/// Finite and non-inverted: usable for culling.
bool IsUsableAabb(const AABB& box);
void ExpandAabb(AABB& box, const Vec3& point);
void ExpandAabb(AABB& box, const AABB& other);
/// Bounds of the eight corners of box under matrix.
AABB TransformAabb(const AABB& box, const Mat4& matrix);
/// Whether any point of box lies within radius of center (a closest-point test, exact up to float rounding).
bool AabbIntersectsSphere(const AABB& box, const Vec3& center, float radius);

/**
 * Six world-space planes, inside where dot(n, p) + d >= 0, from a view and projection in the engine's Vulkan
 * convention (clip x and y in [-w, w], z in [0, w]); perspective and orthographic projections both work. Built in
 * double precision, so near/far ratios such as 0.1/10000 do not lose the far plane to cancellation.
 */
struct Frustum {
    enum class Result : uint8_t { Outside, Intersects, Inside };
    static constexpr int kMaxPlanes = 16;

    /// left, right, bottom, top, near, far, then any planes added with AddPlane (shadow receiver bounds)
    Vec4 planes[kMaxPlanes];
    int planeCount = 6;
    /// Per-plane relative tolerance: a plane extracted by cancellation (the far plane of a large far/near ratio) is
    /// only as precise as the float projection the GPU clips with, so it gets a proportionally wider margin.
    float relTolerance[kMaxPlanes] = {};
    float absTolerance[kMaxPlanes] = {}; ///< rounding of each plane's offset, in world units
    /// False for a degenerate projection (zero or non-finite plane normals). An invalid frustum culls nothing.
    bool valid = false;

    static Frustum FromViewProjection(const Mat4& view, const Mat4& projection);
    /// Further restricts the volume to dot(n, p) + d >= 0 (n unit length), keeping boxes within tolerance of the
    /// plane. False when the planes are full or the plane is not finite (the volume is then left unchanged).
    bool AddPlane(const Vec4& plane, float tolerance);

    /// Outside only if the box is entirely on the outer side of a plane, beyond a tolerance that scales with the
    /// magnitudes involved. Inside only if it is entirely inside every plane.
    Result Classify(const AABB& box) const;
    bool Intersects(const AABB& box) const { return Classify(box) != Result::Outside; }
};

/// Result of one view's query: which record slots may be visible. Owned by the view, reused across frames.
class RenderVisibilitySet {
public:
    /// Start a new result for a scene with slotCount record slots.
    void Begin(size_t slotCount);
    void MarkVisible(uint32_t slot) { m_stamp[slot] = m_serial; ++m_visible; }
    void MarkAll();
    /// RenderObjectId::index of a record from the scene that was queried.
    bool IsVisible(uint32_t slot) const { return slot < m_stamp.size() && m_stamp[slot] == m_serial; }
    uint32_t VisibleCount() const { return m_visible; }
    size_t MemoryBytes() const { return m_stamp.capacity() * sizeof(uint32_t); }

private:
    std::vector<uint32_t> m_stamp;
    uint32_t m_serial = 0;
    uint32_t m_visible = 0;
};

enum class VisibilityMode : uint8_t {
    Off,     ///< every record visible (diagnostic: compare against culling on)
    Linear,  ///< test every record's bounds (correctness reference and baseline)
    Spatial, ///< query the scene's spatial index
};
const char* VisibilityModeName(VisibilityMode mode);
bool ParseVisibilityMode(const char* text, VisibilityMode& mode);

struct VisibilityQueryStats {
    uint32_t candidates = 0;   ///< mesh records considered
    uint32_t visible = 0;
    uint32_t fallback = 0;     ///< records without usable bounds, always visible
    uint32_t boxesTested = 0;  ///< record and node boxes classified
    float ms = 0.0f;
};

/// Query one view. Records whose bounds are unknown (RenderObject::boundsUnknown) are always visible.
VisibilityQueryStats QueryVisibility(const RenderScene& scene, const Frustum& frustum, VisibilityMode mode,
                                     RenderVisibilitySet& out);

/// A local light's reach: casters whose bounds stay farther than radius from center cannot shadow anything it lights.
struct ShadowLightRange {
    Vec3 center;
    float radius = 0.0f;
};

/**
 * Potential shadow casters of one shadow view (a directional cascade, a spot light, a point light face): records
 * whose bounds intersect the view's clip volume and, for a local light, its range. frustum comes from the view's
 * light view-projection (Frustum::FromViewProjection(identity, viewProj)). Shadow pipelines do not clamp depth, so
 * the GPU discards every primitive outside that volume; a caster outside it cannot write the shadow map, wherever
 * the main camera is. Never derived from main-camera visibility.
 *
 * mode Off keeps every record within range (all records for a directional cascade), which is what the shadow
 * passes drew before per-view culling. An invalid frustum culls nothing. Records whose bounds are unknown are
 * always kept.
 */
VisibilityQueryStats QueryShadowCasters(const RenderScene& scene, const Frustum& frustum,
                                        const ShadowLightRange* range, VisibilityMode mode, RenderVisibilitySet& out);

/**
 * Restricts a directional cascade's caster volume to casters whose shadows can reach the receivers that sample the
 * cascade: the main camera's frustum slice between view depths nearDepth and farDepth. A caster shadows a point
 * when the point lies on the caster's ray along lightDirection, so the casters that matter are those whose
 * projection along the light overlaps the slice's projection. Adds one plane, parallel to the light, per edge of
 * that projected outline, each pushed out by margin (world units: the farthest a filter tap or the receiver's normal
 * offset reaches). Casters between the light and the slice stay; the cascade's own planes bound the rest.
 *
 * cameraView and cameraProjection are the main view's matrices in the engine's convention (view-space depth is +Z).
 * Adds nothing, keeping the volume conservative, when the slice is empty or the matrices are degenerate. Returns
 * the number of planes added.
 */
int AddCascadeReceiverPlanes(Frustum& cascade, const Mat4& cameraView, const Mat4& cameraProjection,
                             float nearDepth, float farDepth, const Vec3& lightDirection, float margin);

/**
 * Spatial index over a RenderScene's mesh records, maintained by RenderScene::Synchronize. Objects whose bounds
 * have not changed for a few synchronizations live in a bounding volume hierarchy; new, moving and recently changed
 * objects live in a flat list that queries test linearly, and records without usable bounds in a list that is
 * always visible. Moving an object out of the hierarchy only disables its leaf entry, so no per-frame refit or
 * rebuild happens; the hierarchy is rebuilt when settled list entries and disabled entries together exceed an
 * eighth of it. Entries carry the record slot and generation, never pointers, and are validated against each other
 * on every query.
 */
class RenderSpatialIndex {
public:
    struct Stats {
        uint32_t treeObjects = 0;    ///< live hierarchy entries
        uint32_t deadEntries = 0;    ///< disabled hierarchy entries awaiting the next rebuild
        uint32_t listObjects = 0;    ///< new or moving objects tested linearly
        uint32_t fallbackObjects = 0;
        uint32_t nodes = 0;
        uint32_t upserts = 0;        ///< this synchronization
        uint32_t removals = 0;       ///< this synchronization
        uint64_t rebuilds = 0;       ///< total
        bool rebuiltThisSync = false;
        float updateMs = 0.0f;       ///< this synchronization, including any rebuild
        float lastBuildMs = 0.0f;
        uint32_t lastBuildObjects = 0;
        size_t memoryBytes = 0;
    };

    /// Synchronizations an object's bounds must stay unchanged before a rebuild moves it into the hierarchy.
    static constexpr uint64_t kSettleSyncs = 8;
    static constexpr uint32_t kLeafSize = 6;

    void Clear();
    void BeginSync();
    /// Record created, or its bounds or fallback state changed.
    void Upsert(uint32_t slot, uint32_t generation, const AABB& bounds, bool fallback, uint64_t sync);
    void Remove(uint32_t slot);
    /// End of a synchronization: rebuild the hierarchy if enough settled or disabled entries accumulated.
    void EndSync(uint64_t sync);

    /// Calls visit(slot) for every indexed record whose bounds may intersect the frustum and pass accept(bounds),
    /// and for every fallback record. A valid frustum is required; callers handle invalid frustums by treating
    /// everything as visible.
    template <class Accept, class Visit>
    void Query(const Frustum& frustum, Accept&& accept, Visit&& visit, VisibilityQueryStats& stats) const;

    const Stats& GetStats() const { return m_stats; }
    /// Development check: every live entry agrees with its slot record. Returns an empty string when consistent.
    std::string Validate() const;

private:
    struct Entry {
        AABB box;
        uint32_t slot = UINT32_MAX;
        uint32_t generation = 0; ///< 0: disabled
    };
    struct Node {
        AABB box;
        uint32_t first = 0;  ///< entries [first, first + count) of the whole subtree
        uint32_t count = 0;
        uint32_t skip = 0;   ///< next node after this subtree; the left child of an internal node is the next node
        bool leaf = false;
    };
    enum class Where : uint8_t { None, Tree, List, Fallback };
    struct SlotState {
        uint32_t generation = 0;
        uint32_t position = 0;  ///< index in m_entries, m_list or m_fallback
        Where where = Where::None;
        uint64_t changedSync = 0;
    };

    void detach(uint32_t slot);
    void rebuild(uint64_t sync);
    uint32_t build(uint32_t first, uint32_t count);
    void updateMemory();

    std::vector<SlotState> m_slots;
    std::vector<Entry> m_entries;  ///< hierarchy entries in build order
    std::vector<Node> m_nodes;
    std::vector<Entry> m_list;
    std::vector<Entry> m_fallback;
    std::vector<Vec3> m_centroids; ///< build scratch
    Stats m_stats;
};

template <class Accept, class Visit>
void RenderSpatialIndex::Query(const Frustum& frustum, Accept&& accept, Visit&& visit,
                               VisibilityQueryStats& stats) const
{
    for (const Entry& entry : m_fallback) {
        visit(entry.slot);
        ++stats.fallback;
    }
    for (const Entry& entry : m_list) {
        ++stats.boxesTested;
        if (frustum.Intersects(entry.box) && accept(entry.box)) visit(entry.slot);
    }
    for (uint32_t i = 0; i < m_nodes.size();) {
        const Node& node = m_nodes[i];
        ++stats.boxesTested;
        const Frustum::Result result = frustum.Classify(node.box);
        if (result == Frustum::Result::Outside) {
            i = node.skip;
            continue;
        }
        if (result == Frustum::Result::Inside || node.leaf) {
            const bool inside = result == Frustum::Result::Inside;
            for (uint32_t e = node.first, end = node.first + node.count; e < end; ++e) {
                const Entry& entry = m_entries[e];
                if (entry.generation == 0) continue;
                if (!inside) {
                    ++stats.boxesTested;
                    if (!frustum.Intersects(entry.box)) continue;
                }
                if (!accept(entry.box)) continue;
                visit(entry.slot);
            }
            i = node.skip;
            continue;
        }
        ++i;
    }
}

/// Per-bone bind-space bounds of the vertices each bone influences, for conservative posed bounds. Skinning
/// blends the rigid images of a vertex under its bones' matrices; with non-negative weights that sum to at most one
/// the result lies in the convex hull of those images (and the model origin when the sum is below one), so the
/// union of each bone's box under its matrix bounds every pose.
struct SkinBounds {
    std::vector<AABB> bones;   ///< empty box for bones that move no vertex
    bool includeOrigin = false; ///< some vertex's weights sum to less than one
    bool valid = false;         ///< false: negative or over-unity weights, or a joint beyond the bone limit
};

template <class Vertex>
SkinBounds BuildSkinBounds(const std::vector<Vertex>& vertices, size_t maxBones)
{
    SkinBounds out;
    for (const Vertex& v : vertices) {
        float sum = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float w = v.weights[k];
            if (!(w >= 0.0f)) return {};
            if (w == 0.0f) continue;
            sum += w;
            const size_t bone = v.joints[k];
            if (bone >= maxBones) return {};
            if (bone >= out.bones.size()) out.bones.resize(bone + 1, EmptyAabb());
            ExpandAabb(out.bones[bone], Vec3(v.pos[0], v.pos[1], v.pos[2]));
        }
        if (sum > 1.001f) return {};
        if (sum < 0.999f) out.includeOrigin = true;
    }
    out.valid = true;
    return out;
}

/// Model-space bounds of the skinned mesh under palette; bones beyond the palette use the identity, as the
/// renderer pads bone uniforms with identity matrices.
AABB PosedSkinBounds(const SkinBounds& skin, const Mat4* palette, size_t paletteSize);

} // namespace Hephaestus
