#pragma once

// Automatic instancing: per-instance GPU rows derived from render scene records, compatible draws grouped into
// instanced draws. Material data lives in RenderMaterialRegistry. Renderer-independent and GPU-free; the frame
// renderer owns the buffers (docs/universal-rendering/RENDER_INSTANCING_ARCHITECTURE.md).

#include "RenderScene.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Hephaestus {

/// One instance as the GPU reads it: std430 InstanceRow in shaders/instance_common.glsl.
struct RenderInstanceRow {
    float model[16] = {};
    uint32_t entityId = 0;     ///< picking ID
    uint32_t flags = 0;        ///< reserved for per-instance shader parameters
    uint32_t reserved[2] = {};
};
static_assert(sizeof(RenderInstanceRow) == 80, "must match shaders/instance_common.glsl InstanceRow");

RenderInstanceRow MakeInstanceRow(const Mat4& model, uint32_t entityId);

/// Everything two draws must share to become one instanced draw. Handles are opaque (Vulkan handles as integers).
/// Mesh alone is never enough: pipeline (shader, blend, culling, vertex layout, render pass), material, index range,
/// depth layer and per-object resource sets (bone palettes) all take part.
struct DrawBatchKey {
    uint32_t layer = 0;           ///< depth layer (viewport)
    uint32_t material = 0;        ///< RenderMaterialRegistry entry (0 when the pipeline reads no material)
    uint64_t pipeline = 0;
    uint64_t vertexBuffer = 0;
    uint64_t indexBuffer = 0;
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
    uint64_t resourceSet = 0;     ///< per-object descriptor set (skinned bone palette), 0 when none
    bool operator==(const DrawBatchKey&) const = default;
    /// Draw order between batches: fewest pipeline, material and buffer changes, layers in viewport order. DrawBatcher
    /// compares materials by their DrawMaterialOrder rank and buffers by first use, not by entry number or buffer
    /// handle, so draw order does not follow allocation history.
    bool operator<(const DrawBatchKey& other) const;
};

struct DrawBatchKeyHash {
    size_t operator()(const DrawBatchKey& key) const;
};

/// Key -> dense index, open addressing with linear probing. Clear keeps the storage, so a table rebuilt every frame
/// allocates nothing once it has reached its largest size.
template <typename Key, typename Hash>
class FlatIndexMap {
public:
    static constexpr uint32_t kEmpty = UINT32_MAX;
    void Clear()
    {
        std::fill(m_values.begin(), m_values.end(), kEmpty);
        m_size = 0;
    }
    /// The value stored for key, or value after storing it.
    uint32_t FindOrInsert(const Key& key, uint32_t value)
    {
        if ((m_size + 1) * 2 > m_values.size()) Grow();
        const size_t mask = m_values.size() - 1;
        for (size_t i = Hash{}(key) & mask;; i = (i + 1) & mask) {
            if (m_values[i] == kEmpty) {
                m_keys[i] = key;
                m_values[i] = value;
                ++m_size;
                return value;
            }
            if (m_keys[i] == key) return m_values[i];
        }
    }

private:
    void Grow()
    {
        std::vector<Key> keys = std::move(m_keys);
        std::vector<uint32_t> values = std::move(m_values);
        m_keys.assign(std::max<size_t>(64, values.size() * 2), Key{});
        m_values.assign(m_keys.size(), kEmpty);
        m_size = 0;
        for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] != kEmpty) FindOrInsert(keys[i], values[i]);
        }
    }
    std::vector<Key> m_keys;
    std::vector<uint32_t> m_values;
    size_t m_size = 0;
};

struct DrawItem {
    DrawBatchKey key;
    uint32_t row = 0;             ///< instance row the vertex shader reads
};

/// An indexed draw of instanceCount instances whose rows are stream[firstInstance .. firstInstance + instanceCount).
/// The vertex shader reads stream[gl_InstanceIndex], so the same batch can be issued indirectly later.
struct DrawBatch {
    DrawBatchKey key;
    uint32_t firstInstance = 0;
    uint32_t instanceCount = 0;
};

struct DrawBatchStats {
    uint32_t items = 0;
    uint32_t batches = 0;
    uint32_t instancedBatches = 0; ///< batches of more than one instance
    uint32_t largestBatch = 0;
    uint32_t rows = 0;             ///< runs of equal adjacent rows: records, when each record's items are adjacent
};

/// Appends the items whose row is a record slot visible in visible, keeping their order: one view's instances,
/// culled one by one before batching, so a batch never carries an instance its view cannot see.
void AppendVisibleItems(const std::vector<DrawItem>& items, const RenderVisibilitySet& visible,
                        std::vector<DrawItem>& out);

/**
 * Materials ranked by first use, shared by the batchers of one frame. Registry entry numbers follow allocation and edit
 * history; sorting batches by them would reorder opaque draws (and change overdraw) from frame to frame and build to
 * build. Ranks follow the order lists are batched in, as S3's per-frame material table numbered its entries.
 */
class DrawMaterialOrder {
public:
    /// Forgets every rank (start of a frame).
    void Reset();
    /// The material's rank, assigning the next one on first use.
    uint32_t Rank(uint32_t material);

private:
    std::vector<uint32_t> m_rank; ///< by material; UINT32_MAX: unranked
    std::vector<uint32_t> m_used;
};

/**
 * Groups draw items with equal keys. Batches are ordered by key; items within one keep their input order, so
 * the instanced draws rasterize exactly like the same items drawn one by one in that order. With instancing off
 * every item is its own batch, in the same order and with the same stream contents, as the reference path.
 * Reuses its internal storage between calls.
 */
class DrawBatcher {
public:
    /// Appends the items' rows to stream and their batches to batches.
    /// Materials rank in order (null: by first use in items).
    DrawBatchStats Build(const std::vector<DrawItem>& items, bool instancing, std::vector<uint32_t>& stream,
                         std::vector<DrawBatch>& batches, DrawMaterialOrder* order = nullptr);

    /// Groups items once so several views can batch subsets of them with BuildVisible.
    void Group(const std::vector<DrawItem>& items, DrawMaterialOrder* order = nullptr);
    /// The batches and rows of Build over AppendVisibleItems(items, visible), without hashing: items must be the list
    /// last passed to Group, unchanged. Several views of one frame share a grouping this way. Batches of different
    /// materials follow the materials' first use in items rather than in the filtered list.
    DrawBatchStats BuildVisible(const std::vector<DrawItem>& items, const RenderVisibilitySet& visible, bool instancing,
                                std::vector<uint32_t>& stream, std::vector<DrawBatch>& batches);

private:
    DrawBatchStats Emit(const std::vector<DrawItem>& items, const RenderVisibilitySet* visible, bool instancing,
                        std::vector<uint32_t>& stream, std::vector<DrawBatch>& batches);

    FlatIndexMap<DrawBatchKey, DrawBatchKeyHash> m_lookup;
    std::vector<DrawBatchKey> m_groupKeys;
    std::vector<DrawBatchKey> m_sortKeys; ///< group keys with material and buffers replaced by their ranks
    DrawMaterialOrder m_localOrder;
    struct HandleHash {
        size_t operator()(uint64_t h) const
        {
            h *= 0x9e3779b97f4a7c15ull;
            return static_cast<size_t>(h ^ (h >> 29));
        }
    };
    FlatIndexMap<uint64_t, HandleHash> m_handleRank; ///< buffer handle -> first use in the grouped items
    struct Lane { ///< the groups of one layer and pipeline
        uint32_t layer = 0;
        uint64_t pipeline = 0;
        uint32_t next = 0; ///< how many, then where its next one goes in m_groupOrder
        bool Holds(const DrawBatchKey& key) const { return key.pipeline == pipeline && key.layer == layer; }
    };
    std::vector<Lane> m_lanes;
    std::vector<uint32_t> m_groupCounts;
    std::vector<uint32_t> m_groupOrder;
    std::vector<uint32_t> m_groupCursor;
    std::vector<uint32_t> m_itemGroup;
};

/**
 * What one copy of the instance row buffer holds (one copy per frame in flight). A record's row is rewritten
 * only when the record changed since that copy last wrote it, or the slot now holds a different record, so
 * unchanged rows are never uploaded again and a slot reused after a delete is never read stale.
 */
class InstanceRowTracker {
public:
    bool NeedsWrite(const RenderObject& object) const
    {
        const uint32_t slot = object.id.index;
        return slot >= m_generation.size() || m_generation[slot] != object.id.generation ||
               m_changed[slot] != object.changedSync;
    }
    void MarkWritten(const RenderObject& object);
    /// Rows [begin, end) now hold something else (transient rows, a new buffer).
    void Invalidate(size_t begin, size_t end);
    void Clear()
    {
        m_generation.clear();
        m_changed.clear();
    }

private:
    std::vector<uint32_t> m_generation; ///< 0: never written (record generations start at 1)
    std::vector<uint64_t> m_changed;
};

} // namespace Hephaestus
