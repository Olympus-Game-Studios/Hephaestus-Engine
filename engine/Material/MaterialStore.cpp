#include "MaterialStore.h"

namespace Hephaestus {

const char* MaterialKindName(MaterialKind kind)
{
    switch (kind) {
    case MaterialKind::Asset: return "asset";
    case MaterialKind::Instance: return "instance";
    case MaterialKind::Runtime: return "runtime";
    case MaterialKind::ObjectOverride: return "objectOverride";
    case MaterialKind::Preview: return "preview";
    }
    return "runtime";
}

MaterialId MaterialStore::Create(MaterialKind kind, const MaterialComponent* values, MaterialId parent)
{
    uint32_t index;
    if (!m_free.empty()) {
        index = m_free.back();
        m_free.pop_back();
    } else {
        index = static_cast<uint32_t>(m_entries.size());
        m_entries.emplace_back();
    }
    Entry& entry = m_entries[index];
    if (++entry.generation == 0) entry.generation = 1; // 0 means "no material"
    entry.values = values;
    entry.revision = ++m_revision;
    entry.parent = parent;
    entry.kind = kind;
    entry.live = true;
    ++m_live;
    return MaterialId{index, entry.generation};
}

void MaterialStore::Destroy(MaterialId id)
{
    if (!find(id)) return;
    Entry& entry = m_entries[id.index];
    entry = Entry{nullptr, 0, {}, entry.generation, MaterialKind::Runtime, false};
    m_free.push_back(id.index);
    --m_live;
}

void MaterialStore::Changed(MaterialId id, const MaterialComponent* values)
{
    if (!find(id)) return;
    Entry& entry = m_entries[id.index];
    entry.values = values;
    entry.revision = ++m_revision;
}

const MaterialStore::Entry* MaterialStore::find(MaterialId id) const
{
    if (!id || id.index >= m_entries.size()) return nullptr;
    const Entry& entry = m_entries[id.index];
    return entry.live && entry.generation == id.generation ? &entry : nullptr;
}

bool MaterialStore::IsValid(MaterialId id) const { return find(id) != nullptr; }

const MaterialComponent* MaterialStore::Values(MaterialId id) const
{
    const Entry* entry = find(id);
    return entry ? entry->values : nullptr;
}

uint64_t MaterialStore::Revision(MaterialId id) const
{
    const Entry* entry = find(id);
    return entry ? entry->revision : 0;
}

MaterialKind MaterialStore::Kind(MaterialId id) const
{
    const Entry* entry = find(id);
    return entry ? entry->kind : MaterialKind::Runtime;
}

MaterialId MaterialStore::Parent(MaterialId id) const
{
    const Entry* entry = find(id);
    return entry ? entry->parent : MaterialId{};
}

size_t MaterialStore::MemoryBytes() const
{
    return m_entries.capacity() * sizeof(Entry) + m_free.capacity() * sizeof(uint32_t);
}

} // namespace Hephaestus
