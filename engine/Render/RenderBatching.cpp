#include "RenderBatching.h"

#include <algorithm>
#include <cstring>
#include <tuple>
#include <utility>

namespace Hephaestus {

RenderInstanceRow MakeInstanceRow(const Mat4& model, uint32_t entityId)
{
    RenderInstanceRow row;
    std::memcpy(row.model, model.m, sizeof(row.model));
    row.entityId = entityId;
    return row;
}

bool DrawBatchKey::operator<(const DrawBatchKey& o) const
{
    return std::tie(layer, pipeline, material, vertexBuffer, indexBuffer, resourceSet, indexOffset, indexCount) <
           std::tie(o.layer, o.pipeline, o.material, o.vertexBuffer, o.indexBuffer, o.resourceSet, o.indexOffset,
                    o.indexCount);
}

namespace {
// Multiply-xorshift mixing: every input bit reaches the low bits that MSVC's unordered_map buckets on.
uint64_t Mix(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 29);
}
} // namespace

size_t DrawBatchKeyHash::operator()(const DrawBatchKey& key) const
{
    uint64_t h = 0;
    h = Mix(h, key.layer | (static_cast<uint64_t>(key.material) << 32));
    h = Mix(h, key.pipeline);
    h = Mix(h, key.vertexBuffer);
    h = Mix(h, key.indexBuffer);
    h = Mix(h, key.indexOffset | (static_cast<uint64_t>(key.indexCount) << 32));
    h = Mix(h, key.resourceSet);
    return static_cast<size_t>(h);
}

void AppendVisibleItems(const std::vector<DrawItem>& items, const RenderVisibilitySet& visible,
                        std::vector<DrawItem>& out)
{
    for (const DrawItem& item : items) {
        if (visible.IsVisible(item.row)) out.push_back(item);
    }
}

void DrawMaterialOrder::Reset()
{
    for (uint32_t material : m_used) m_rank[material] = UINT32_MAX;
    m_used.clear();
}

uint32_t DrawMaterialOrder::Rank(uint32_t material)
{
    if (material >= m_rank.size()) m_rank.resize(size_t(material) + 1, UINT32_MAX);
    uint32_t& rank = m_rank[material];
    if (rank == UINT32_MAX) {
        rank = static_cast<uint32_t>(m_used.size());
        m_used.push_back(material);
    }
    return rank;
}

DrawBatchStats DrawBatcher::Build(const std::vector<DrawItem>& items, bool instancing, std::vector<uint32_t>& stream,
                                  std::vector<DrawBatch>& batches, DrawMaterialOrder* order)
{
    Group(items, order);
    return Emit(items, nullptr, instancing, stream, batches);
}

DrawBatchStats DrawBatcher::BuildVisible(const std::vector<DrawItem>& items, const RenderVisibilitySet& visible,
                                         bool instancing, std::vector<uint32_t>& stream, std::vector<DrawBatch>& batches)
{
    return Emit(items, &visible, instancing, stream, batches);
}

void DrawBatcher::Group(const std::vector<DrawItem>& items, DrawMaterialOrder* order)
{
    // Group ids in first-use order. Neighbouring items usually share a key, which skips the hash lookup.
    m_lookup.Clear();
    m_groupKeys.clear();
    m_itemGroup.resize(items.size());
    uint32_t previous = UINT32_MAX;
    for (size_t i = 0; i < items.size(); ++i) {
        const DrawItem& item = items[i];
        uint32_t group;
        if (previous != UINT32_MAX && m_groupKeys[previous] == item.key) {
            group = previous;
        } else {
            group = m_lookup.FindOrInsert(item.key, static_cast<uint32_t>(m_groupKeys.size()));
            if (group == m_groupKeys.size()) m_groupKeys.push_back(item.key);
        }
        m_itemGroup[i] = group;
        previous = group;
    }

    // Groups are in first-use order, so ranking their materials in turn ranks materials by first use.
    if (!order) {
        m_localOrder.Reset();
        order = &m_localOrder;
    }
    // Buffer handles are allocation addresses: ordering by them made draw order (and overdraw) differ between runs, so
    // buffers rank by first use. Pipelines keep their handle order: they are created in a fixed order at startup.
    m_handleRank.Clear();
    uint32_t nextHandle = 0;
    auto handleRank = [&](uint64_t handle) {
        const uint32_t rank = m_handleRank.FindOrInsert(handle, nextHandle);
        nextHandle += rank == nextHandle ? 1u : 0u;
        return rank;
    };
    m_sortKeys = m_groupKeys;
    for (DrawBatchKey& key : m_sortKeys) {
        key.material = order->Rank(key.material);
        key.vertexBuffer = handleRank(key.vertexBuffer);
        key.indexBuffer = handleRank(key.indexBuffer);
    }

    // Within one layer and pipeline, first-use order usually is key order already. Groups are therefore dealt out by
    // those two first, which leaves nothing to sort where materials of a few pipelines alternate.
    m_groupOrder.resize(m_groupKeys.size());
    constexpr size_t kMaxLanes = 8; // with more, finding a group's lane would cost more than sorting
    m_lanes.clear();
    for (const DrawBatchKey& key : m_sortKeys) {
        const auto lane = std::find_if(m_lanes.begin(), m_lanes.end(), [&](const Lane& l) { return l.Holds(key); });
        if (lane != m_lanes.end()) {
            ++lane->next;
        } else {
            m_lanes.push_back({key.layer, key.pipeline, 1});
            if (m_lanes.size() > kMaxLanes) break;
        }
    }
    if (m_lanes.size() <= kMaxLanes) {
        std::sort(m_lanes.begin(), m_lanes.end(), [](const Lane& a, const Lane& b) {
            return std::tie(a.layer, a.pipeline) < std::tie(b.layer, b.pipeline);
        });
        uint32_t first = 0;
        for (Lane& lane : m_lanes) lane.next = std::exchange(first, first + lane.next);
        for (uint32_t g = 0; g < m_groupOrder.size(); ++g) {
            const auto lane = std::find_if(m_lanes.begin(), m_lanes.end(), [&](const Lane& l) { return l.Holds(m_sortKeys[g]); });
            m_groupOrder[lane->next++] = g;
        }
    } else {
        for (uint32_t g = 0; g < m_groupOrder.size(); ++g) m_groupOrder[g] = g;
    }
    const auto before = [this](uint32_t a, uint32_t b) { return m_sortKeys[a] < m_sortKeys[b]; };
    if (!std::is_sorted(m_groupOrder.begin(), m_groupOrder.end(), before)) {
        std::sort(m_groupOrder.begin(), m_groupOrder.end(), before);
    }
}

DrawBatchStats DrawBatcher::Emit(const std::vector<DrawItem>& items, const RenderVisibilitySet* visible,
                                 bool instancing, std::vector<uint32_t>& stream, std::vector<DrawBatch>& batches)
{
    DrawBatchStats stats;
    if (items.empty() || m_itemGroup.size() != items.size()) return stats;
    m_groupCounts.assign(m_groupKeys.size(), 0);
    uint32_t lastRow = UINT32_MAX;
    for (size_t i = 0; i < items.size(); ++i) {
        if (visible && !visible->IsVisible(items[i].row)) continue;
        ++m_groupCounts[m_itemGroup[i]];
        stats.rows += items[i].row != lastRow ? 1u : 0u;
        lastRow = items[i].row;
    }

    // Each group's rows are contiguous in the stream, in item order.
    const uint32_t base = static_cast<uint32_t>(stream.size());
    m_groupCursor.resize(m_groupKeys.size());
    uint32_t offset = base;
    for (uint32_t g : m_groupOrder) {
        m_groupCursor[g] = offset;
        offset += m_groupCounts[g];
    }
    stats.items = offset - base;
    stream.resize(offset);
    for (size_t i = 0; i < items.size(); ++i) {
        if (!visible || visible->IsVisible(items[i].row)) stream[m_groupCursor[m_itemGroup[i]]++] = items[i].row;
    }

    offset = base;
    for (uint32_t g : m_groupOrder) {
        const uint32_t count = m_groupCounts[g];
        if (count == 0) continue;
        if (instancing) {
            batches.push_back({m_groupKeys[g], offset, count});
            ++stats.batches;
            if (count > 1) ++stats.instancedBatches;
            stats.largestBatch = std::max(stats.largestBatch, count);
        } else {
            for (uint32_t k = 0; k < count; ++k) batches.push_back({m_groupKeys[g], offset + k, 1});
            stats.batches += count;
            stats.largestBatch = 1;
        }
        offset += count;
    }
    return stats;
}

void InstanceRowTracker::MarkWritten(const RenderObject& object)
{
    const uint32_t slot = object.id.index;
    if (slot >= m_generation.size()) {
        m_generation.resize(slot + 1, 0);
        m_changed.resize(slot + 1, 0);
    }
    m_generation[slot] = object.id.generation;
    m_changed[slot] = object.changedSync;
}

void InstanceRowTracker::Invalidate(size_t begin, size_t end)
{
    end = std::min(end, m_generation.size());
    for (size_t i = begin; i < end; ++i) m_generation[i] = 0;
}

} // namespace Hephaestus
