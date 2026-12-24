#include "Render/RenderPreparation.h"

#include "Render/RenderScene.h"

namespace Hephaestus {

RenderPreparationTracker::Scope RenderPreparationTracker::Collect(const RenderScene& scene,
                                                                  std::vector<const RenderObject*>& out)
{
    const uint64_t stamp = scene.ContentStamp();
    if (m_scene == &scene && stamp == m_stamp) return Scope::None;
    // Another scene object, a stamp that went backwards (a new RenderScene at the same address) or a rebuild from
    // empty: everything. Otherwise only records stamped after the last Collect.
    const bool whole = m_scene != &scene || stamp < m_stamp || scene.Stats().fullRebuild;
    const uint64_t after = whole ? 0 : m_stamp;
    for (const RenderObject* object : scene.Objects()) {
        if (object->contentSync > after) out.push_back(object);
    }
    m_scene = &scene;
    m_stamp = stamp;
    return whole ? Scope::Scene : Scope::Incremental;
}

void RenderPreparationTracker::Reset()
{
    m_scene = nullptr;
    m_stamp = 0;
}

} // namespace Hephaestus
