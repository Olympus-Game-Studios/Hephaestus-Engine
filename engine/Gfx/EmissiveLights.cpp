#include "EmissiveLights.h"

#include <algorithm>

namespace Hephaestus {

void EmissiveLights::place(uint32_t place, const RenderObject& object)
{
    const Glow& glow = m_glows[place];
    GridLight& light = m_lights[place];
    light = {};
    light.shadow = Vec4(-1.0f, 0.0f, kGridGlow, 0.0f);
    if (!IsUsableAabb(glow.bounds)) return;
    const float* m = object.model.m;
    const Vec3 middle = vscale(vadd(glow.bounds.min, glow.bounds.max), 0.5f);
    const Vec3 at(m[0] * middle.x + m[4] * middle.y + m[8] * middle.z + m[12],
                  m[1] * middle.x + m[5] * middle.y + m[9] * middle.z + m[13],
                  m[2] * middle.x + m[6] * middle.y + m[10] * middle.z + m[14]);
    const float scale =
        std::max({vlen(Vec3(m[0], m[1], m[2])), vlen(Vec3(m[4], m[5], m[6])), vlen(Vec3(m[8], m[9], m[10]))});
    const float radius = std::max(0.5f * vlen(vsub(glow.bounds.max, glow.bounds.min)) * scale, 0.05f);
    light.positionRange = Vec4(at.x, at.y, at.z, std::max(radius * 4.0f, 0.5f));
    light.colorIntensity = Vec4(glow.color.x, glow.color.y, glow.color.z, glow.intensity);
}

void EmissiveLights::drop(uint32_t index)
{
    if (index >= m_records.size()) return;
    Record& record = m_records[index];
    if (record.place != kNone) {
        const size_t last = m_lights.size() - 1;
        if (record.place != last) {
            m_lights[record.place] = m_lights[last];
            m_owners[record.place] = m_owners[last];
            m_glows[record.place] = m_glows[last];
            m_records[m_owners[last].index].place = record.place;
        }
        m_lights.pop_back();
        m_owners.pop_back();
        m_glows.pop_back();
    }
    record = {};
}

void EmissiveLights::read(const RenderObject& object, const std::function<Glow(const RenderObject&)>& resolve)
{
    const uint32_t index = object.id.index;
    if (index >= m_records.size()) m_records.resize(index + 1);
    if (m_records[index].generation == object.id.generation && m_records[index].contentSync == object.contentSync) {
        if (m_records[index].place != kNone) place(m_records[index].place, object); // it only moved
        return;
    }
    ++m_read;
    Glow glow;
    if (object.Has(kRenderVisible) && object.Has(kRenderHasMesh) && !object.Has(kRenderToTarget) &&
        !(m_sources.playing && object.Has(kRenderHideInGame))) {
        glow = resolve(object);
    }
    if (m_records[index].generation != object.id.generation || !(glow.intensity > 0.0f)) drop(index);
    Record& record = m_records[index];
    record.generation = object.id.generation;
    record.contentSync = object.contentSync; // after resolve, which may give the record's material its identity
    if (!(glow.intensity > 0.0f)) return;
    if (record.place == kNone) {
        record.place = static_cast<uint32_t>(m_lights.size());
        m_lights.emplace_back();
        m_owners.push_back(object.id);
        m_glows.emplace_back();
    }
    m_glows[record.place] = glow;
    place(record.place, object);
}

void EmissiveLights::Update(const RenderScene& scene, const Sources& sources, uint64_t meshes,
                            const std::function<Glow(const RenderObject&)>& resolve)
{
    m_read = 0;
    const uint64_t sync = scene.SyncSerial();
    // A synchronization these lights did not see may have changed anything.
    const bool all = m_sync == 0 || sync < m_sync || sync > m_sync + 1 || sources != m_sources ||
                     (sync != m_sync && scene.Stats().fullRebuild);
    m_sources = sources;
    if (all) {
        m_records.assign(scene.SlotCount(), {});
        m_lights.clear();
        m_owners.clear();
        m_glows.clear();
        for (const RenderObject* object : scene.Objects()) read(*object, resolve);
    } else {
        if (sync != m_sync) {
            for (const RenderObjectId id : scene.DestroyedObjects()) drop(id.index);
            for (const RenderObjectId id : scene.ChangedObjects()) {
                if (const RenderObject* object = scene.Find(id)) read(*object, resolve);
            }
        }
        if (meshes != m_meshes) { // a mesh arrived or was replaced: only the glowing ones' sizes matter
            for (uint32_t i = 0; i < m_lights.size(); ++i) {
                const RenderObject* object = scene.Find(m_owners[i]);
                if (!object) continue;
                ++m_read;
                m_glows[i].bounds = resolve(*object).bounds;
                place(i, *object);
            }
        }
    }
    m_meshes = meshes;
    m_sync = sync;
}

} // namespace Hephaestus
