#pragma once

// Renderer-independent material identity (A4.2). A MaterialId names one authored material for as long as its owner
// keeps it, independent of where its values live in memory, of GPU resources and of render scene storage. Content
// equality is a separate question: two identities with equal values stay two materials, and a renderer may still
// share one GPU entry between them (RenderMaterialRegistry deduplicates by value).
// docs/universal-rendering/UNIVERSAL_MATERIALS_A4.md describes the rules.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

struct MaterialComponent;

namespace Hephaestus {

struct UniversalMaterial;

enum class MaterialKind : uint8_t {
    Asset,          ///< a `.hematerial` file (MaterialAssetLibrary); keeps its id when the file is reloaded
    Instance,       ///< derived from a parent material; no producer yet (A4.3 adds parent plus typed overrides)
    Runtime,        ///< created by engine or game code (the renderer's built-in materials)
    ObjectOverride, ///< an entity's own MaterialComponent, as copied into a render scene record
    Preview,        ///< transient editor preview; no producer yet (previews draw an entity in a preview scene)
};

const char* MaterialKindName(MaterialKind kind);

struct MaterialId {
    uint32_t index = 0;
    uint32_t generation = 0; ///< 0: no material
    explicit operator bool() const { return generation != 0; }
    bool operator==(const MaterialId&) const = default;
};

struct MaterialIdHash {
    size_t operator()(const MaterialId& id) const
    {
        return std::hash<uint64_t>{}((uint64_t(id.generation) << 32) | id.index);
    }
};

/// A material as a renderer resolves it: its identity (none for transient per-draw values) and its current values.
struct MaterialRef {
    MaterialId id;
    const MaterialComponent* values = nullptr; ///< null: the default material
    /// Its universal semantics when the owner keeps them (assets, built-ins); null: lowered from values when a
    /// renderer compiles it (a record's own copy, transient values).
    const UniversalMaterial* universal = nullptr;
};

/**
 * Identities of materials whose values live with their owner: the asset library, a render scene record, the
 * renderer. Create returns a new id; the owner keeps the values at the given address (or reports a new one through
 * Changed) until it calls Destroy. Changed also advances the id's revision, so anything derived from the values (GPU
 * entries, compiled programs) can tell it is out of date. An index is reused after Destroy with a new generation, so
 * a stale id never names another material. Revisions come from one counter: never 0, never repeated.
 */
class MaterialStore {
public:
    MaterialId Create(MaterialKind kind, const MaterialComponent* values, MaterialId parent = {});
    /// The id and every copy of it become invalid. Unknown or already destroyed ids are ignored.
    void Destroy(MaterialId id);
    /// The values changed (or moved to values): advances the revision.
    void Changed(MaterialId id, const MaterialComponent* values);

    bool IsValid(MaterialId id) const;
    const MaterialComponent* Values(MaterialId id) const; ///< null when the id is invalid
    uint64_t Revision(MaterialId id) const;                ///< 0 when the id is invalid
    MaterialKind Kind(MaterialId id) const;                ///< MaterialKind::Runtime when the id is invalid
    MaterialId Parent(MaterialId id) const;
    uint32_t LiveCount() const { return m_live; }
    size_t MemoryBytes() const;

private:
    struct Entry {
        const MaterialComponent* values = nullptr;
        uint64_t revision = 0;
        MaterialId parent;
        uint32_t generation = 0; ///< current generation; the entry is live while live is set
        MaterialKind kind = MaterialKind::Runtime;
        bool live = false;
    };
    const Entry* find(MaterialId id) const;

    std::vector<Entry> m_entries;
    std::vector<uint32_t> m_free;
    uint64_t m_revision = 0;
    uint32_t m_live = 0;
};

} // namespace Hephaestus
