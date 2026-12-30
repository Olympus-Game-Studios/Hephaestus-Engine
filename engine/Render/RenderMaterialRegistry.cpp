#include "RenderMaterialRegistry.h"

#include "RenderScene.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <utility>

namespace Hephaestus {

namespace {

uint64_t HashBytes(const void* data, size_t size)
{
    // Word-wise multiply-xorshift: every input bit reaches the low bits unordered_map buckets on.
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint64_t h = size;
    auto mix = [&h](uint64_t v) {
        h = (h ^ v) * 0x9e3779b97f4a7c15ull;
        h ^= h >> 29;
    };
    size_t i = 0;
    for (; i + sizeof(uint64_t) <= size; i += sizeof(uint64_t)) {
        uint64_t word;
        std::memcpy(&word, bytes + i, sizeof(word));
        mix(word);
    }
    for (; i < size; ++i) mix(bytes[i]);
    return h;
}

} // namespace

uint64_t RenderMaterialRegistry::Hash(const void* data, size_t size) { return HashBytes(data, size); }

void RenderMaterialRegistry::SetBlocks(RenderParameterBlocks* blocks, std::vector<size_t> offsets)
{
    m_blocks = blocks;
    m_blockOffsets = std::move(offsets);
}

template <typename F> void RenderMaterialRegistry::forEachBlock(uint32_t id, F&& visit) const
{
    if (!m_blocks) return;
    for (size_t offset : m_blockOffsets) {
        uint32_t base = 0;
        std::memcpy(&base, Data(id) + offset, sizeof(base));
        if (base) visit(base);
    }
}

void RenderMaterialRegistry::Reset(size_t entrySize, const void* defaultData)
{
    m_entrySize = entrySize;
    m_data.assign(static_cast<const uint8_t*>(defaultData), static_cast<const uint8_t*>(defaultData) + entrySize);
    m_refs.assign(1, 1);
    m_hashes.assign(1, Hash(defaultData, entrySize));
    m_free.clear();
    m_lookup.clear();
    m_lookup.emplace(m_hashes[0], kDefault);
    m_live = 1;
    m_logBase += m_log.size();
    m_log.assign(1, kDefault);
    m_stats = {};
}

uint32_t RenderMaterialRegistry::Acquire(const void* data)
{
    assert(!m_refs.empty() && "Reset before Acquire");
    ++m_stats.acquires;
    const uint64_t hash = Hash(data, m_entrySize);
    for (auto [it, end] = m_lookup.equal_range(hash); it != end; ++it) {
        if (std::memcmp(Data(it->second), data, m_entrySize) == 0) {
            ++m_stats.shared;
            if (it->second != kDefault) ++m_refs[it->second];
            return it->second;
        }
    }
    uint32_t id;
    if (!m_free.empty()) {
        id = m_free.back();
        m_free.pop_back();
    } else {
        id = static_cast<uint32_t>(m_refs.size());
        m_refs.push_back(0);
        m_hashes.push_back(0);
        m_data.resize(m_data.size() + m_entrySize);
    }
    std::memcpy(m_data.data() + size_t(id) * m_entrySize, data, m_entrySize);
    forEachBlock(id, [this](uint32_t block) { m_blocks->AddRef(block); });
    m_refs[id] = 1;
    m_hashes[id] = hash;
    m_lookup.emplace(hash, id);
    ++m_live;
    ++m_stats.created;
    logChange(id);
    return id;
}

void RenderMaterialRegistry::AddRef(uint32_t id)
{
    if (id == kDefault || id >= m_refs.size()) return;
    assert(m_refs[id] > 0 && "AddRef of a freed material entry");
    ++m_refs[id];
}

void RenderMaterialRegistry::Release(uint32_t id)
{
    if (id == kDefault || id >= m_refs.size() || m_refs[id] == 0) {
        assert(id == kDefault || (id < m_refs.size() && m_refs[id] > 0));
        return;
    }
    if (--m_refs[id] > 0) return;
    for (auto [it, end] = m_lookup.equal_range(m_hashes[id]); it != end; ++it) {
        if (it->second == id) {
            m_lookup.erase(it);
            break;
        }
    }
    forEachBlock(id, [this](uint32_t block) { m_blocks->Release(block); });
    m_free.push_back(id);
    --m_live;
    ++m_stats.freed;
}

size_t RenderMaterialRegistry::MemoryBytes() const
{
    return m_data.capacity() + m_refs.capacity() * sizeof(uint32_t) + m_hashes.capacity() * sizeof(uint64_t) +
           m_free.capacity() * sizeof(uint32_t) + m_log.capacity() * sizeof(uint32_t) +
           m_lookup.size() * (sizeof(std::pair<const uint64_t, uint32_t>) + 2 * sizeof(void*)) +
           m_lookup.bucket_count() * sizeof(void*);
}

bool RenderMaterialRegistry::ChangedSince(uint64_t cursor, const uint32_t*& first, size_t& count) const
{
    if (cursor < m_logBase || cursor > ChangeCursor()) {
        first = nullptr;
        count = 0;
        return false;
    }
    first = m_log.data() + (cursor - m_logBase);
    count = static_cast<size_t>(ChangeCursor() - cursor);
    return true;
}

void RenderMaterialRegistry::TrimChanges(uint64_t cursor)
{
    if (cursor <= m_logBase) return;
    const size_t drop = static_cast<size_t>(std::min<uint64_t>(cursor - m_logBase, m_log.size()));
    m_log.erase(m_log.begin(), m_log.begin() + drop);
    m_logBase += drop;
}

// ── Graph parameter blocks ──────────────────────────────────────────────────

void RenderParameterBlocks::Clear()
{
    m_values.assign(1, Value{});
    m_blocks.clear();
    m_lookup.clear();
    m_free.clear();
    m_liveValues = 0;
    m_logBase += m_log.size();
    m_log.clear();
    m_stats = {};
}

uint32_t RenderParameterBlocks::Acquire(const Value* values, uint32_t count)
{
    if (count == 0) return 0;
    ++m_stats.acquires;
    const size_t bytes = size_t(count) * sizeof(Value);
    const uint64_t hash = HashBytes(values, bytes);
    for (auto [it, end] = m_lookup.equal_range(hash); it != end; ++it) {
        Block& block = m_blocks[it->second];
        if (block.count == count && std::memcmp(&m_values[it->second], values, bytes) == 0) {
            ++m_stats.shared;
            ++block.refs;
            return it->second;
        }
    }
    uint32_t base;
    auto& freed = m_free[count];
    if (!freed.empty()) {
        base = freed.back();
        freed.pop_back();
    } else {
        base = static_cast<uint32_t>(m_values.size());
        m_values.resize(m_values.size() + count);
    }
    std::memcpy(&m_values[base], values, bytes);
    m_blocks[base] = {count, 1, hash};
    m_lookup.emplace(hash, base);
    m_liveValues += count;
    ++m_stats.created;
    m_log.push_back(base);
    return base;
}

void RenderParameterBlocks::AddRef(uint32_t base)
{
    const auto it = m_blocks.find(base);
    assert((base == 0 || it != m_blocks.end()) && "AddRef of a parameter block that is not live");
    if (it != m_blocks.end()) ++it->second.refs;
}

void RenderParameterBlocks::Release(uint32_t base)
{
    const auto it = m_blocks.find(base);
    if (it == m_blocks.end()) {
        assert(base == 0 && "Release of a parameter block that is not live");
        return;
    }
    if (--it->second.refs > 0) return;
    for (auto [entry, end] = m_lookup.equal_range(it->second.hash); entry != end; ++entry) {
        if (entry->second == base) {
            m_lookup.erase(entry);
            break;
        }
    }
    m_free[it->second.count].push_back(base);
    m_liveValues -= it->second.count;
    m_blocks.erase(it);
    ++m_stats.freed;
}

uint32_t RenderParameterBlocks::BlockSize(uint32_t base) const
{
    const auto it = m_blocks.find(base);
    return it != m_blocks.end() ? it->second.count : 0;
}

uint32_t RenderParameterBlocks::RefCount(uint32_t base) const
{
    const auto it = m_blocks.find(base);
    return it != m_blocks.end() ? it->second.refs : 0;
}

size_t RenderParameterBlocks::MemoryBytes() const
{
    size_t freed = 0;
    for (const auto& [count, bases] : m_free) freed += bases.capacity() * sizeof(uint32_t) + 4 * sizeof(void*);
    return m_values.capacity() * sizeof(Value) + freed + m_log.capacity() * sizeof(uint32_t) +
           m_blocks.size() * (sizeof(std::pair<const uint32_t, Block>) + 2 * sizeof(void*)) +
           m_lookup.size() * (sizeof(std::pair<const uint64_t, uint32_t>) + 2 * sizeof(void*)) +
           (m_blocks.bucket_count() + m_lookup.bucket_count()) * sizeof(void*);
}

bool RenderParameterBlocks::ChangedSince(uint64_t cursor, const uint32_t*& first, size_t& count) const
{
    if (cursor < m_logBase || cursor > ChangeCursor()) {
        first = nullptr;
        count = 0;
        return false;
    }
    first = m_log.data() + (cursor - m_logBase);
    count = static_cast<size_t>(ChangeCursor() - cursor);
    return true;
}

void RenderParameterBlocks::TrimChanges(uint64_t cursor)
{
    if (cursor <= m_logBase) return;
    const size_t drop = static_cast<size_t>(std::min<uint64_t>(cursor - m_logBase, m_log.size()));
    m_log.erase(m_log.begin(), m_log.begin() + drop);
    m_logBase += drop;
}

// ── Resolved materials per record ───────────────────────────────────────────

void RenderMaterialCache::BeginFrame(const RenderScene* scene)
{
    m_frame = {};
    const uint64_t destroyed = scene ? scene->Stats().totalDestroyed : 0;
    if (scene == m_scene && destroyed == m_sceneDestroyed) {
        if (scene && m_records.size() < scene->SlotCount()) m_records.resize(scene->SlotCount());
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const bool switched = scene != m_scene;
    for (uint32_t slot = 0; slot < m_records.size(); ++slot) {
        RecordCache& cache = m_records[slot];
        if (cache.generation != 0 && (switched || !scene || !scene->IsValid(RenderObjectId{slot, cache.generation}))) {
            release(cache);
        }
    }
    const size_t slots = scene ? scene->SlotCount() : 0;
    if (slots == 0) {
        std::vector<RecordCache>().swap(m_records);
    } else {
        m_records.resize(slots);
    }
    m_scene = scene;
    m_sceneDestroyed = destroyed;
    m_frame.resolveMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void RenderMaterialCache::Clear()
{
    std::vector<RecordCache>().swap(m_records);
    std::vector<uint64_t>().swap(m_visited);
    m_slotCapacity = 0;
    m_shared.clear();
    m_scene = nullptr;
    m_sceneDestroyed = 0;
    ++m_epoch;
}

void RenderMaterialCache::release(RecordCache& cache)
{
    for (const Slot& slot : cache.resolved) m_registry.Release(slot.entry);
    m_slotCapacity -= cache.resolved.capacity();
    std::vector<Slot>().swap(cache.resolved);
    cache.generation = 0;
}

bool RenderMaterialCache::uses(uint32_t record, MaterialId id) const
{
    if (record >= m_records.size() || m_records[record].generation == 0) return false;
    const std::vector<Slot>& slots = m_records[record].resolved;
    return std::any_of(slots.begin(), slots.end(), [&](const Slot& slot) { return slot.id == id; });
}

size_t RenderMaterialCache::compact(SharedEntry& shared, MaterialId id, bool invalidate)
{
    if (m_visited.size() < m_records.size()) m_visited.resize(m_records.size(), 0);
    const uint64_t visit = ++m_visit;
    size_t kept = 0;
    for (const uint32_t record : shared.dependents) {
        if (!uses(record, id) || m_visited[record] == visit) continue;
        m_visited[record] = visit;
        shared.dependents[kept++] = record;
        if (invalidate) m_records[record].epoch = 0; // never equals m_epoch (starts at 1)
    }
    shared.dependents.resize(kept);
    shared.compacted = kept;
    return kept;
}

void RenderMaterialCache::InvalidateMaterial(MaterialId id)
{
    ++m_totals.materialInvalidations;
    const auto it = m_shared.find(id);
    if (it == m_shared.end()) return;
    it->second.stale = true;
    m_totals.recordsInvalidated += compact(it->second, id, true);
}

void RenderMaterialCache::InvalidateRecord(uint32_t index)
{
    ++m_totals.materialInvalidations;
    if (index >= m_records.size() || m_records[index].generation == 0) return;
    m_records[index].epoch = 0;
    ++m_totals.recordsInvalidated;
}

void RenderMaterialCache::ReleaseUnused()
{
    for (auto& [id, shared] : m_shared) {
        if (shared.epoch == 0 || compact(shared, id, false) > 0) continue;
        m_registry.Release(shared.entry);
        shared.entry = RenderMaterialRegistry::kDefault;
        shared.epoch = 0; // never equals m_epoch: rebuilt when next acquired
    }
}

size_t RenderMaterialCache::DependentCount(MaterialId id) const
{
    const auto it = m_shared.find(id);
    return it != m_shared.end() ? it->second.dependents.size() : 0;
}

uint32_t RenderMaterialCache::acquireBuilt(const MaterialRef& material, RenderMaterialSource& source,
                                           bool& incomplete)
{
    m_scratch.resize(m_registry.EntrySize());
    incomplete |= !source.BuildData(material, m_scratch.data());
    return m_registry.Acquire(m_scratch.data());
}

uint32_t RenderMaterialCache::AcquireShared(const MaterialRef& material, RenderMaterialSource& source,
                                            bool& incomplete)
{
    if (!material.values) return RenderMaterialRegistry::kDefault;
    if (!material.id) return acquireBuilt(material, source, incomplete);
    SharedEntry& shared = m_shared[material.id];
    const uint64_t revision = m_store.Revision(material.id);
    if (shared.stale || shared.epoch != m_epoch || shared.revision != revision ||
        (shared.incomplete && shared.retry != m_retry)) {
        ++m_frame.sharedMisses;
        const uint64_t epoch = m_epoch;
        bool partial = false;
        const uint32_t entry = acquireBuilt(material, source, partial);
        if (shared.epoch != 0) m_registry.Release(shared.entry);
        shared.entry = entry;
        shared.revision = revision;
        shared.epoch = epoch;
        shared.retry = m_retry;
        shared.incomplete = partial;
        shared.stale = false;
    }
    incomplete |= shared.incomplete;
    m_registry.AddRef(shared.entry);
    return shared.entry;
}

const std::vector<RenderMaterialCache::Slot>& RenderMaterialCache::Record(const RenderScene& scene,
                                                                          const RenderObject& object,
                                                                          RenderMaterialSource& source,
                                                                          size_t minSlots)
{
    const uint32_t index = object.id.index;
    if (index >= m_records.size()) m_records.resize(index + 1);
    RecordCache& cache = m_records[index];
    if (cache.generation == object.id.generation && cache.contentSync == object.contentSync && cache.epoch == m_epoch &&
        (!cache.incomplete || cache.retry == m_retry) && cache.resolved.size() >= minSlots) {
        ++m_frame.recordHits;
        return cache.resolved;
    }
    const auto start = std::chrono::steady_clock::now();
    ++m_frame.recordMisses;
    const uint64_t epoch = m_epoch; // a source that changes during the rebuild leaves it stale
    const size_t count = std::max({size_t(1), minSlots, source.SlotCount(object)});
    std::vector<Slot> slots(count);
    bool incomplete = false;
    for (size_t i = 0; i < count; ++i) {
        const MaterialRef material = source.ResolveSlot(scene, object, static_cast<int>(i));
        // The record's own copy is built with the record: it changes with it (contentSync), and sharing it by id
        // would only add a lookup.
        const uint32_t entry = material.values && material.values == object.material.get()
                                   ? acquireBuilt(material, source, incomplete)
                                   : AcquireShared(material, source, incomplete);
        slots[i] = {material.id, material.values, entry, source.HasProgram(material)};
    }
    const bool sameRecord = cache.generation == object.id.generation;
    std::vector<Slot> old = std::move(cache.resolved);
    m_slotCapacity += slots.capacity();
    m_slotCapacity -= old.capacity();
    cache.resolved = std::move(slots);
    cache.generation = object.id.generation;
    // Shared materials remember the record, once per material it starts using (after its slots and generation are
    // stored: a compaction here keeps the records that use the material now).
    const std::vector<Slot>& current = cache.resolved;
    for (size_t i = 0; i < current.size(); ++i) {
        const MaterialId id = current[i].id;
        if (!id) continue;
        const auto shared = m_shared.find(id);
        if (shared == m_shared.end()) continue; // the record's own copy: invalidated per record
        const auto seen = [&](const Slot& slot) { return slot.id == id; };
        if (std::any_of(current.begin(), current.begin() + long(i), seen)) continue;
        if (sameRecord && std::any_of(old.begin(), old.end(), seen)) continue;
        shared->second.dependents.push_back(index);
        if (shared->second.dependents.size() > 2 * shared->second.compacted + 64) compact(shared->second, id, false);
    }
    // New references are taken before the old ones go, so an entry the record keeps is never freed and remade.
    for (const Slot& slot : old) m_registry.Release(slot.entry);
    cache.contentSync = object.contentSync;
    cache.epoch = epoch;
    cache.retry = m_retry;
    cache.incomplete = incomplete;
    m_incomplete |= incomplete;
    m_frame.resolveMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    return cache.resolved;
}

size_t RenderMaterialCache::MemoryBytes() const
{
    size_t dependents = 0;
    for (const auto& [id, shared] : m_shared) dependents += shared.dependents.capacity() * sizeof(uint32_t);
    return m_records.capacity() * sizeof(RecordCache) + m_slotCapacity * sizeof(Slot) +
           m_shared.size() * (sizeof(std::pair<const MaterialId, SharedEntry>) + 2 * sizeof(void*)) +
           m_shared.bucket_count() * sizeof(void*) + m_scratch.capacity() + dependents +
           m_visited.capacity() * sizeof(uint64_t);
}

} // namespace Hephaestus
