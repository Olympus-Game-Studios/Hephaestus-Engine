#pragma once

// Persistent material registry: GPU material data deduplicated by value, under stable ids that stay valid while
// referenced, with a change log so each GPU copy uploads only what changed since it last synchronized.
// Renderer-independent and GPU-free (docs/universal-rendering/PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md).

#include "../Material/MaterialStore.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Hephaestus {

class RenderScene;
struct RenderObject;

/**
 * Entries hold fixed-size material data (the renderer's MaterialUBO). Acquire returns the id of an entry with
 * byte-identical data, or a new one, and counts a reference; Release drops it. An entry is freed only when its last
 * reference goes, and its id may then be reused for other data, so a holder must keep its reference for as long as
 * it uses the id. Entry 0 is the default material and is never freed. Ids are dense: Capacity() bounds them, and
 * grows only to the largest number of entries alive at once.
 */
class RenderMaterialRegistry {
public:
    static constexpr uint32_t kDefault = 0;

    struct Stats {
        uint64_t acquires = 0;  ///< Acquire calls
        uint64_t shared = 0;    ///< of them, answered by an existing entry with equal data
        uint64_t created = 0;   ///< entries given new data (new ids and reused ids)
        uint64_t freed = 0;
    };

    /// Drops every entry and the change log; entry 0 becomes defaultData. Ids from before are invalid.
    void Reset(size_t entrySize, const void* defaultData);

    /// The id of an entry with this data (entrySize bytes), with one more reference.
    uint32_t Acquire(const void* data);
    void AddRef(uint32_t id);
    /// Drops one reference; the entry is freed with its last one. The default entry is ignored.
    void Release(uint32_t id);

    const uint8_t* Data(uint32_t id) const { return m_data.data() + size_t(id) * m_entrySize; }
    size_t EntrySize() const { return m_entrySize; }
    uint32_t RefCount(uint32_t id) const { return id < m_refs.size() ? m_refs[id] : 0; }
    bool IsLive(uint32_t id) const { return id == kDefault ? !m_refs.empty() : RefCount(id) > 0; }
    /// Upper bound on ids: a GPU copy with this many entries can hold every live one.
    uint32_t Capacity() const { return static_cast<uint32_t>(m_refs.size()); }
    uint32_t LiveCount() const { return m_live; }
    const Stats& GetStats() const { return m_stats; }
    size_t MemoryBytes() const;

    /// Position in the change log after every change so far. A GPU copy that has applied the changes up to
    /// cursor applies ChangedSince(cursor) next.
    uint64_t ChangeCursor() const { return m_logBase + m_log.size(); }
    /// Ids whose data changed after cursor, oldest first, possibly repeated; false when the log no longer reaches
    /// back that far (the copy must then rewrite every entry).
    bool ChangedSince(uint64_t cursor, const uint32_t*& first, size_t& count) const;
    /// Forgets changes before cursor (every copy has applied them).
    void TrimChanges(uint64_t cursor);

private:
    static uint64_t Hash(const void* data, size_t size);
    void logChange(uint32_t id) { m_log.push_back(id); }

    size_t m_entrySize = 0;
    std::vector<uint8_t> m_data;
    std::vector<uint32_t> m_refs;      ///< references per id; 0: free
    std::vector<uint64_t> m_hashes;    ///< data hash per id
    std::vector<uint32_t> m_free;      ///< freed ids, reused last-freed first
    std::unordered_multimap<uint64_t, uint32_t> m_lookup; ///< data hash -> live id
    uint32_t m_live = 0;
    std::vector<uint32_t> m_log;
    uint64_t m_logBase = 0;
    Stats m_stats;
};

/// What a renderer resolves materials with (EngineFrameRenderer: asset paths, model defaults, record copies).
class RenderMaterialSource {
public:
    virtual ~RenderMaterialSource() = default;
    /// The material drawn in a record's slot (values null: the default). The values stay valid until the cache is
    /// invalidated. A slot that draws the record's own copy (RenderObject::material) returns that copy.
    virtual MaterialRef ResolveSlot(const RenderScene& scene, const RenderObject& object, int slot) = 0;
    /// Slots the record's mesh sections use (at least 1).
    virtual size_t SlotCount(const RenderObject& object) = 0;
    /// Writes the material's registry data (EntrySize() bytes; null values: the default). False when part of it is
    /// not available yet (a texture that did not load): the result is used, and built again after Retry.
    virtual bool BuildData(const MaterialRef& material, void* data) = 0;
    /// The material has its own compiled shader.
    virtual bool HasProgram(const MaterialRef& material) = 0;
};

/**
 * Resolved materials per render scene record, persistent across frames. Each record's slots hold their material, a
 * registry entry (with a reference) and whether it has its own shader. A record's cache is rebuilt only when its
 * generation or content (RenderObject::contentSync) changes, after Invalidate (a material source changed), or after
 * Retry when its data was incomplete. Materials with an identity other than a record's own copy (assets, built-ins)
 * are built once per invalidation and revision, and shared by MaterialId; a record's own copy, and values without an
 * identity, are built with the record. Destroyed records give back their entries at the next BeginFrame. Visibility
 * and other view-dependent state are never cached here.
 */
class RenderMaterialCache {
public:
    struct Slot {
        MaterialId id;                               ///< none: the default, or values without an identity
        const MaterialComponent* material = nullptr; ///< its values when resolved; null: the default
        uint32_t entry = RenderMaterialRegistry::kDefault;
        bool program = false;
    };
    struct FrameStats {
        uint32_t recordHits = 0;
        uint32_t recordMisses = 0;
        uint32_t sharedMisses = 0;
        float resolveMs = 0.0f; ///< rebuilding stale caches and releasing destroyed records' entries
    };

    RenderMaterialCache(RenderMaterialRegistry& registry, const MaterialStore& store)
        : m_registry(registry), m_store(store) {}
    RenderMaterialCache(const RenderMaterialCache&) = delete;
    RenderMaterialCache& operator=(const RenderMaterialCache&) = delete;

    /// Every cache is stale: rebuilt when next used.
    void Invalidate() { ++m_epoch; }
    /// Caches built from incomplete data are rebuilt when next used.
    void Retry() { ++m_retry; }
    /// Start of a frame on scene (may be null): releases the entries of records destroyed since the last call, or of
    /// every record when the scene is another one. Resets the frame statistics.
    void BeginFrame(const RenderScene* scene);
    /// Forgets everything without releasing (the registry was reset).
    void Clear();

    /// The record's slots (at least minSlots), rebuilt first when stale.
    const std::vector<Slot>& Record(const RenderScene& scene, const RenderObject& object, RenderMaterialSource& source,
                                    size_t minSlots = 0);
    /// A new reference to the entry of a material with an identity, built once per invalidation and revision. Values
    /// without an identity are built every call.
    uint32_t AcquireShared(const MaterialRef& material, RenderMaterialSource& source, bool& incomplete);

    uint64_t Epoch() const { return m_epoch; }
    const FrameStats& Frame() const { return m_frame; }
    size_t MemoryBytes() const;

private:
    struct RecordCache {
        uint32_t generation = 0; ///< 0: empty
        uint64_t contentSync = 0;
        uint64_t epoch = 0;
        uint64_t retry = 0;
        bool incomplete = false;
        std::vector<Slot> resolved; // by material slot (not "slots": a Qt macro)
    };
    struct SharedEntry {
        uint32_t entry = RenderMaterialRegistry::kDefault;
        uint64_t revision = 0; ///< MaterialStore revision the entry was built from
        uint64_t epoch = 0;
        uint64_t retry = 0;
        bool incomplete = false;
    };
    void release(RecordCache& cache);

    uint32_t acquireBuilt(const MaterialRef& material, RenderMaterialSource& source, bool& incomplete);

    RenderMaterialRegistry& m_registry;
    const MaterialStore& m_store;
    uint64_t m_epoch = 1;
    uint64_t m_retry = 1;
    std::vector<RecordCache> m_records; ///< by RenderObjectId::index
    size_t m_slotCapacity = 0;
    std::unordered_map<MaterialId, SharedEntry, MaterialIdHash> m_shared;
    std::vector<uint8_t> m_scratch;
    const RenderScene* m_scene = nullptr;
    uint64_t m_sceneDestroyed = 0;
    FrameStats m_frame;
};

} // namespace Hephaestus
