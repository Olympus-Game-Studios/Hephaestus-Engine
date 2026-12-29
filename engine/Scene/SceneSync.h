#pragma once

/**
 * @file SceneSync.h
 * @brief The RenderScene of an ECS Scene (editor, Play and games).
 *
 * The ECS stays authoritative. A host synchronizes once per frame, after simulation, animation and camera updates and
 * before any rendering consumer runs; the renderer then draws it as any other RenderScene. Synchronize and every
 * accessor run on the thread that owns the Scene.
 */

#include "../Render/RenderScene.h"
#include "Components.h"

#include <entt/entt.hpp>

#include <string>
#include <vector>

class Scene;

namespace Hephaestus {

class SceneSync final : public RenderScene {
public:
    /// Bring the records up to date with the scene. Every entity with a transform is compared against its record
    /// (polling: any writer, including scripts and plugins with registry access, is seen); only changed records are
    /// written. Removal scans run only when an entity left the views. A different scene, or a scene reconstructed from
    /// its source, resets first, so ids from the previous scene become stale.
    void Synchronize(Scene& scene, const RenderSceneSyncOptions& options = {});
    void Reset() override;

    const RenderObject* FindByEntity(entt::entity entity) const { return FindByHostId(static_cast<RenderId>(entity)); }
    /// The entity's transform parent at the last Synchronize; none for a root or an entity it did not see.
    RenderId ParentOf(RenderId entity) const override;

    /// Development check: compare against a fresh full extraction of the same scene. Returns an empty
    /// string when every record matches, otherwise a description of the first differences.
    std::string CompareWithFreshExtraction(Scene& scene, const RenderSceneSyncOptions& options = {}) const;

protected:
    uint32_t findSlot(RenderId id) const override;
    void bindSlot(RenderId id, uint32_t slot) override;
    size_t fillerMemory() const override;

private:
    struct TransformNode {
        entt::entity entity = entt::null;
        Vec3 position;
        Vec3 rotation;
        Vec3 scale;
        entt::entity parent = entt::null;
        uint64_t resolvedSync = 0;       ///< memo for parented nodes; roots never need it
        uint64_t worldVersion = 0;       ///< advances on every recompute (globally unique, 0 = never computed)
        uint64_t parentVersionUsed = 0;  ///< parent's worldVersion when world was computed (0 = no parent world)
        bool dirty = true;               ///< local values changed since world was computed
        Mat4 world;                      ///< last: the compare pass reads only the fields above
    };

    void syncTransforms(Scene& scene);
    const TransformNode* resolveWorld(uint32_t index, int depth);
    void syncObjects(Scene& scene);
    void syncDetails(Scene& scene, const RenderSceneSyncOptions& options);

    const Scene* m_source = nullptr;
    uint64_t m_worldVersionCounter = 0;
    uint32_t m_liveNodes = 0;
    std::vector<uint32_t> m_entitySlot;          ///< by entt::to_entity(entity); kNoSlot when none
    std::vector<TransformNode> m_transforms;     ///< by entt::to_entity(entity)
    std::vector<entt::entity> m_scratchEntities; ///< per sync: the view being synchronized, in order
    std::vector<uint8_t> m_scratchState;         ///< per view entity: comparison result
    std::vector<uint32_t> m_scratchSlots;        ///< per view entity: its record slot when classified
};

} // namespace Hephaestus
