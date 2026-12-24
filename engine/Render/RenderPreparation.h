#pragma once

#include <cstdint>
#include <vector>

namespace Hephaestus {

class RenderScene;
struct RenderObject;

/**
 * Which records a renderer has not prepared yet: records created, or whose content changed (RenderObject::contentSync:
 * mesh parts, material paths, flags, the material copy), since the last Collect for this scene. The renderer prepares
 * what those records need (materials, compiled programs, their pipelines) before it records a frame, so nothing it
 * could know about in advance is first built while drawing. Content stamps only grow within one RenderScene, so the
 * newest stamp prepared is all it keeps, and an unchanged scene costs one comparison.
 */
class RenderPreparationTracker {
public:
    enum class Scope : uint8_t {
        None,        ///< nothing new since the last Collect
        Scene,       ///< every record: first look at this scene, another scene, or one rebuilt from empty
        Incremental, ///< only records created or changed since the last Collect (spawns, edits, streamed content)
    };
    /// Appends the records to prepare to out, in the scene's record order.
    Scope Collect(const RenderScene& scene, std::vector<const RenderObject*>& out);
    /// Forget what was prepared: the next Collect is a whole scene.
    void Reset();

private:
    const RenderScene* m_scene = nullptr;
    uint64_t m_stamp = 0;
};

} // namespace Hephaestus
