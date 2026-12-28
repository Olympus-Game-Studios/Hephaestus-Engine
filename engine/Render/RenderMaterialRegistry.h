#pragma once

// Persistent material registry: GPU material data deduplicated by value, under stable ids that stay valid while
// referenced, with a change log so each GPU copy uploads only what changed since it last synchronized.
// Renderer-independent and GPU-free (docs/universal-rendering/PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md).

#include "../Material/MaterialStore.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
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
    /// Entries hold, at these byte offsets, the bases of parameter blocks they read (0: none). Each live entry keeps a
    /// reference to its blocks, so a block lives exactly as long as an entry that names it. Set before Reset; the
    /// default entry never names a block.
    void SetBlocks(class RenderParameterBlocks* blocks, std::vector<size_t> offsets);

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
    template <typename F> void forEachBlock(uint32_t id, F&& visit) const; ///< the blocks the entry names
    void logChange(uint32_t id) { m_log.push_back(id); }

    size_t m_entrySize = 0;
    class RenderParameterBlocks* m_blocks = nullptr;
    std::vector<size_t> m_blockOffsets;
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

/**
 * Material Graph parameter values (A4.7) as blocks of vec4s, the form a renderer's parameter buffer holds: one block
 * per distinct list of values, deduplicated by value and reference counted like registry entries. Acquire returns a
 * block's base (its first vec4), Release drops a reference. Freed space is reused by later blocks of the same size,
 * last freed first, so storage grows only to the largest number of vec4s alive at once per block size. Vec4 0 is a
 * reserved zero block: base 0 means "no parameters", and materials without parameters use no storage. Each new or
 * reused block is logged, so a GPU copy writes only the blocks changed since it last synchronized. A freed base is
 * reused only by a later Acquire, whose data reaches a GPU copy when that copy is next written: the same frame
 * safety argument as registry ids. Renderer-independent and GPU-free.
 */
class RenderParameterBlocks {
public:
    using Value = std::array<float, 4>;
    struct Stats {
        uint64_t acquires = 0;
        uint64_t shared = 0;  ///< answered by a live block with equal values
        uint64_t created = 0; ///< blocks given new values
        uint64_t freed = 0;
    };

    /// Drops every block; every GPU copy must be rewritten.
    void Clear();
    /// The base of a block holding values[0..count), with one more reference; 0 when count is 0.
    uint32_t Acquire(const Value* values, uint32_t count);
    void AddRef(uint32_t base); ///< base 0 is ignored
    void Release(uint32_t base);

    const Value* Data() const { return m_values.data(); }
    /// Vec4s a GPU copy needs to hold every live block (at least 1: the zero block).
    uint32_t Capacity() const { return static_cast<uint32_t>(m_values.size()); }
    /// Vec4s of the live block at base; 0 when none.
    uint32_t BlockSize(uint32_t base) const;
    uint32_t RefCount(uint32_t base) const;
    uint32_t LiveBlocks() const { return static_cast<uint32_t>(m_blocks.size()); }
    uint32_t LiveValues() const { return m_liveValues; }
    const Stats& GetStats() const { return m_stats; }
    size_t MemoryBytes() const;

    uint64_t ChangeCursor() const { return m_logBase + m_log.size(); }
    /// Bases of blocks given values after cursor, possibly repeated or since freed; false when the log no longer
    /// reaches back that far.
    bool ChangedSince(uint64_t cursor, const uint32_t*& first, size_t& count) const;
    void TrimChanges(uint64_t cursor);

private:
    struct Block {
        uint32_t count = 0;
        uint32_t refs = 0;
        uint64_t hash = 0;
    };
    std::vector<Value> m_values = std::vector<Value>(1); ///< vec4 0: the zero block
    std::unordered_map<uint32_t, Block> m_blocks;         ///< live blocks by base
    std::unordered_multimap<uint64_t, uint32_t> m_lookup; ///< values hash -> live base
    std::unordered_map<uint32_t, std::vector<uint32_t>> m_free; ///< freed bases by block size
    uint32_t m_liveValues = 0;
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
 * generation or content (RenderObject::contentSync) changes, after Invalidate (a change that can affect every
 * material), after InvalidateMaterial of a material it uses or InvalidateRecord of it, or after Retry when its data
 * was incomplete. Materials with an identity other than a record's own copy (assets, built-ins) are built once per
 * invalidation and revision, and shared by MaterialId; each remembers the records using it, so invalidating it
 * reaches only them. A record's own copy, and values without an identity, are built with the record. Destroyed
 * records give back their entries at the next BeginFrame. Visibility and other view-dependent state are never cached
 * here.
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
    /// Since construction (invalidations happen between frames).
    struct Totals {
        uint64_t invalidations = 0;         ///< Invalidate calls: every record stale
        uint64_t materialInvalidations = 0; ///< InvalidateMaterial and InvalidateRecord calls
        uint64_t recordsInvalidated = 0;    ///< records they made stale
    };

    RenderMaterialCache(RenderMaterialRegistry& registry, const MaterialStore& store)
        : m_registry(registry), m_store(store) {}
    RenderMaterialCache(const RenderMaterialCache&) = delete;
    RenderMaterialCache& operator=(const RenderMaterialCache&) = delete;

    /// Every cache is stale: rebuilt when next used. For changes that can affect any material (project root, a
    /// material path resolving to a file it did not resolve to before, model defaults, the diagnostic switch).
    void Invalidate()
    {
        ++m_epoch;
        ++m_totals.invalidations;
    }
    /// The material changed (values, compiled program or bindings): its shared entry and only the records using it
    /// are rebuilt when next used. Unknown or unused materials cost nothing.
    void InvalidateMaterial(MaterialId id);
    /// The record (RenderObjectId::index) is rebuilt when next used: a change to what its own copy draws with.
    void InvalidateRecord(uint32_t index);
    /// Gives back the entries of shared materials no record uses any more (they are built again when next used), so
    /// what they hold can be reused. Only between frames, before anything resolves: built-ins have no records.
    void ReleaseUnused();
    /// Caches built from incomplete data are rebuilt when next used.
    void Retry()
    {
        ++m_retry;
        if (std::exchange(m_incomplete, false)) ++m_incompleteRetries;
    }
    /// Changes whenever a record may draw with other material data although its contentSync is the same: what was
    /// derived from Record() before is then outdated.
    uint64_t Stamp() const { return m_epoch + m_totals.materialInvalidations + m_incompleteRetries; }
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
    const Totals& GetTotals() const { return m_totals; }
    /// Records known to use the material (for tests and diagnostics; may include records no longer using it until
    /// the list is next compacted).
    size_t DependentCount(MaterialId id) const;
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
        bool stale = false;    ///< InvalidateMaterial: rebuilt when next acquired
        /// Records whose slots used this material when rebuilt; possibly repeated or outdated, compacted when the
        /// list outgrows twice its last compacted size, so it stays proportional to the records really using it.
        std::vector<uint32_t> dependents;
        size_t compacted = 0;
    };
    void release(RecordCache& cache);
    bool uses(uint32_t record, MaterialId id) const;
    /// Drops outdated and repeated dependents; marks the rest stale when invalidate is set. Returns those kept.
    size_t compact(SharedEntry& shared, MaterialId id, bool invalidate);

    uint32_t acquireBuilt(const MaterialRef& material, RenderMaterialSource& source, bool& incomplete);

    RenderMaterialRegistry& m_registry;
    const MaterialStore& m_store;
    uint64_t m_epoch = 1;
    uint64_t m_retry = 1;
    bool m_incomplete = false;       ///< a record was built from incomplete data since the last Retry
    uint64_t m_incompleteRetries = 0;
    std::vector<RecordCache> m_records; ///< by RenderObjectId::index
    size_t m_slotCapacity = 0;
    std::unordered_map<MaterialId, SharedEntry, MaterialIdHash> m_shared;
    std::vector<uint8_t> m_scratch;
    std::vector<uint64_t> m_visited; ///< per record: the compaction pass that last kept it
    uint64_t m_visit = 0;
    const RenderScene* m_scene = nullptr;
    uint64_t m_sceneDestroyed = 0;
    FrameStats m_frame;
    Totals m_totals;
};

} // namespace Hephaestus
