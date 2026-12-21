#include "RenderMaterialRegistry.h"

#include "RenderScene.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>

namespace Hephaestus {

uint64_t RenderMaterialRegistry::Hash(const void* data, size_t size)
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
    if (shared.epoch != m_epoch || shared.revision != revision || (shared.incomplete && shared.retry != m_retry)) {
        ++m_frame.sharedMisses;
        const uint64_t epoch = m_epoch;
        bool partial = false;
        const uint32_t entry = acquireBuilt(material, source, partial);
        if (shared.epoch != 0) m_registry.Release(shared.entry);
        shared = {entry, revision, epoch, m_retry, partial};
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
    // New references are taken before the old ones go, so an entry the record keeps is never freed and remade.
    for (const Slot& old : cache.resolved) m_registry.Release(old.entry);
    m_slotCapacity += slots.capacity();
    m_slotCapacity -= cache.resolved.capacity();
    cache.resolved = std::move(slots);
    cache.generation = object.id.generation;
    cache.contentSync = object.contentSync;
    cache.epoch = epoch;
    cache.retry = m_retry;
    cache.incomplete = incomplete;
    m_frame.resolveMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    return cache.resolved;
}

size_t RenderMaterialCache::MemoryBytes() const
{
    return m_records.capacity() * sizeof(RecordCache) + m_slotCapacity * sizeof(Slot) +
           m_shared.size() * (sizeof(std::pair<const MaterialId, SharedEntry>) + 2 * sizeof(void*)) +
           m_shared.bucket_count() * sizeof(void*) + m_scratch.capacity();
}

} // namespace Hephaestus
