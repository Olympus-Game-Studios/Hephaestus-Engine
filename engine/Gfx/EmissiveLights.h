#pragma once

#include "../Render/RenderScene.h"
#include "LightGrid.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace Hephaestus {

/**
 * The soft lights of meshes whose material glows and lights its surroundings (RenderMaterial::emissiveLight): one at
 * the middle of each such mesh, coloured by the glow and reaching four times the mesh's radius. No shadow: the glow is
 * spread over the mesh, so its light is soft anyway. Kept from frame to frame and brought up to date from the render
 * scene's change lists; the whole scene is read again only when a material changed for every record at once.
 */
class EmissiveLights {
public:
    /// What a record glows with; no intensity: it does not light anything.
    struct Glow {
        Vec3 color{0.0f, 0.0f, 0.0f};
        float intensity = 0.0f;
        AABB bounds = EmptyAabb(); ///< of its mesh, object space; empty while the mesh is not there
    };
    /// Everything that can change a record's glow without the render scene listing it.
    struct Sources {
        uint64_t scene = 0, generation = 0, materials = 0;
        bool playing = false; ///< records hidden in game glow only in the editor
        bool operator==(const Sources&) const = default;
    };

    /// meshes: revision of the mesh bounds. resolve reads one record; it is called only for records that changed.
    void Update(const RenderScene& scene, const Sources& sources, uint64_t meshes,
                const std::function<Glow(const RenderObject&)>& resolve);
    /// One light per glowing record, in no particular order; range 0 while its mesh is not there.
    const std::vector<GridLight>& Lights() const { return m_lights; }
    /// The records of Lights(), in the same order.
    const std::vector<RenderObjectId>& Owners() const { return m_owners; }
    /// Records the last Update read again.
    uint32_t LastRead() const { return m_read; }

private:
    static constexpr uint32_t kNone = UINT32_MAX;
    struct Record {
        uint32_t generation = 0; ///< of the record this is about; 0: none
        uint32_t place = kNone;  ///< in m_lights
        uint64_t contentSync = 0;
    };
    void read(const RenderObject& object, const std::function<Glow(const RenderObject&)>& resolve);
    void place(uint32_t place, const RenderObject& object);
    void drop(uint32_t index);

    std::vector<Record> m_records; ///< by RenderObjectId::index
    std::vector<GridLight> m_lights;
    std::vector<RenderObjectId> m_owners; ///< of m_lights, in the same order
    std::vector<Glow> m_glows;
    Sources m_sources;
    uint64_t m_meshes = 0;
    uint64_t m_sync = 0; ///< RenderScene::SyncSerial the lights are of; 0: none
    uint32_t m_read = 0;
};

} // namespace Hephaestus
