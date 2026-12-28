#pragma once

/**
 * @file RenderScene.h
 * @brief Renderer-independent, extracted representation of a Scene for rendering consumers.
 *
 * The ECS stays authoritative. A RenderScene is a derived copy of the render-relevant state that a host
 * synchronizes once per frame, after simulation, animation and camera updates and before any rendering
 * consumer runs. Consumers (the Standard frame renderer, probe baking, future renderer families and
 * previews) read it through const access and never walk the registry themselves.
 *
 * It holds no GPU handles and no pointers into the registry. Mesh parts are the mesh-library handles the
 * ECS already stores; materials are referenced by asset path (interned) or by a copy of the entity's own
 * MaterialComponent. Renderer-specific derived data (GPU buffers, resolved pipelines) stays with the
 * renderer, keyed by RenderObjectId.
 *
 * Threading: Synchronize and every accessor run on the thread that owns the Scene. Records are not
 * modified between one Synchronize and the next, so a frame never sees a partially updated scene.
 */

#include "../Core/Math.h"
#include "../Scene/Components.h"
#include "../Scene/EditorIcons.h"
#include "../Scene/ActiveCameraSync.h"
#include "RenderVisibility.h"
#include "../Material/MaterialStore.h"

#include <entt/entt.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Scene;

namespace Hephaestus {

/// Stable identity of a render object. Survives ordinary updates; a destroyed object's id never becomes
/// valid again, because its slot's generation advances (including on scene reset).
struct RenderObjectId {
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;

    explicit operator bool() const { return index != UINT32_MAX; }
    bool operator==(const RenderObjectId&) const = default;
    uint64_t Key() const { return (static_cast<uint64_t>(generation) << 32) | index; }
};

/// Authored and runtime flags copied from MeshRendererComponent and the entity's other components.
/// Eligibility for each consumer is derived from these; view-dependent filters (editor hidden/isolated
/// lists, play-mode hideInGame) are applied by the consumer, because they differ per view.
enum RenderObjectFlags : uint32_t {
    kRenderVisible = 1u << 0,
    kRenderHideInGame = 1u << 1,
    kRenderViewModel = 1u << 2,
    kRenderDrawOverWorld = 1u << 3,
    kRenderCastShadows = 1u << 4,
    kRenderShowHiddenOutline = 1u << 5,
    kRenderBackfaceCulling = 1u << 6,
    kRenderPreviewGhost = 1u << 7,
    kRenderRuntimeGenerated = 1u << 8,
    kRenderCharacter = 1u << 9,           ///< entity has a CharacterComponent
    kRenderCharacterController = 1u << 10,
    kRenderDynamicBody = 1u << 11,        ///< entity has a non-static RigidBodyComponent
    kRenderHasMesh = 1u << 12,            ///< MeshRendererComponent::HasValidMesh
    /// Drawn only into the off-screen image RenderObject::renderTarget names, never in the view, shadows, picking, ray
    /// tracing or probes.
    kRenderToTarget = 1u << 13,
};

/// Copy of a character's bone palette, the deformation input of skinned mesh parts.
struct RenderPose {
    std::vector<Mat4> bonePalette;
    uint64_t version = 0; ///< changes whenever bonePalette does; never repeats within one RenderScene
};

/// One renderable mesh instance (an entity with Transform and MeshRenderer).
struct RenderObject {
    RenderObjectId id;
    entt::entity entity = entt::null;
    uint32_t entityId = UINT32_MAX;     ///< static_cast<uint32_t>(entity): ID buffer value and editor id lists
    uint32_t flags = 0;
    uint32_t renderTarget = 0;          ///< interned MeshRendererComponent::renderTarget (0 = none)
    std::string name;                   ///< TagComponent, for diagnostics only

    Mat4 world;                         ///< entity world transform
    Mat4 previousWorld;                 ///< world at the previous synchronization (== world when not moved)
    Mat4 model;                         ///< draw matrix: world, lifted for runtime-generated character meshes
    bool historyValid = false;          ///< false on the first synchronization after creation
    AABB localBounds;                   ///< authored MeshRendererComponent bounds (change detection only)
    /// Conservative world bounds of the geometry the renderer draws for this record: the union of its mesh parts'
    /// bounds from the RenderMeshBoundsSource under model, skinned parts posed through their per-bone bounds.
    /// Without a source it is the authored bounds, which are then not trusted (boundsUnknown).
    AABB worldBounds;
    /// worldBounds cannot be trusted for culling (no bounds source, a skinned part without usable bone bounds,
    /// non-finite values): every view treats the record as visible.
    bool boundsUnknown = true;

    size_t meshHandle = MeshRendererComponent::InvalidMesh;
    std::vector<size_t> meshParts;      ///< every part to draw (RuntimeMeshPartHandles)
    int submeshCount = 0;
    uint32_t meshAsset = 0;             ///< interned meshAssetPath (0 = none): default materials, grouping key
    std::vector<uint32_t> materialPaths; ///< interned appliedMaterialPaths per slot (0 = empty slot)
    std::unique_ptr<MaterialComponent> material; ///< copy of the entity's MaterialComponent, stable address
    /// The copy's identity (MaterialKind::ObjectOverride) in RenderSceneSyncOptions::materials. Lazy: none until a
    /// consumer asks RenderScene::RequestMaterialId for it, and none without a store. Once created it is kept while
    /// the record keeps a copy, so an edit is a new revision of the same material.
    mutable MaterialId materialId;
    std::unique_ptr<RenderPose> pose;   ///< present while the character's runtime pose is ready

    uint64_t changedSync = 0;           ///< last synchronization that changed this record
    /// Stamp of the last change to its content (flags, mesh parts, material paths, copy or the copy's identity), not
    /// its transform, pose or bounds: what resolved materials depend on. Compare for equality only: stamps come from
    /// one per-scene counter, so a new one never repeats an older one.
    mutable uint64_t contentSync = 0;
    uint64_t worldVersion = 0;          ///< version of the transform node world was copied from

    bool Has(uint32_t flag) const { return (flags & flag) != 0; }
    /// Draws in shadow maps (before view filters): visible, has a mesh, casts shadows, not a view model.
    bool ShadowEligible() const {
        return Has(kRenderVisible) && Has(kRenderHasMesh) && Has(kRenderCastShadows) && !Has(kRenderViewModel) &&
               !Has(kRenderToTarget);
    }
    /// Instances of the ray-traced scene: in-game visible, non-character, non-view-model geometry.
    /// Never camera-culled.
    bool RayTraceEligible() const {
        return Has(kRenderVisible) && Has(kRenderHasMesh) && !Has(kRenderHideInGame) && !Has(kRenderViewModel) &&
               !Has(kRenderToTarget);
    }
    /// Static geometry that probe baking and the probe sun map use.
    bool ProbeStatic() const {
        return RayTraceEligible() && !Has(kRenderCharacter) && !Has(kRenderCharacterController) && !Has(kRenderDynamicBody);
    }
};

struct RenderLight {
    entt::entity entity = entt::null;
    uint32_t entityId = UINT32_MAX;
    LightComponent light;
    bool hasTransform = false;
    /// Local translation and local -Z rotated by local Euler angles: the existing renderer lights use
    /// the entity's own transform without its parents.
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 direction{0.0f, -1.0f, 0.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};       ///< area lights: local X rotated the same way
    Mat4 world;                         ///< full world transform (editor gizmos and icons)
};

struct RenderEnvironment {
    entt::entity entity = entt::null;
    bool namedEnvironment = false;      ///< tag is "Environment"
    EnvironmentComponent environment;
};

struct RenderCameraEntity {
    entt::entity entity = entt::null;
    uint32_t entityId = UINT32_MAX;
    CameraComponent camera;
    bool hasOwnEditorMesh = false;      ///< older cameras carry Camera.glb as their own MeshRenderer
    bool viewValid = false;
    ActiveCameraView view;
};

struct RenderActiveCamera {
    ActiveCameraView view;
    Mat4 world;
    bool cinematic = false; ///< a sequence holds the view: the player's view models are not in its shots
};

struct RenderProbeVolume {
    entt::entity entity = entt::null;
    uint32_t entityId = UINT32_MAX;
    ProbeVolumeComponent volume;
    Mat4 world;
};

struct RenderParticleEmitter {
    uint32_t entityId = UINT32_MAX;
    uint32_t materialPath = 0;          ///< interned
    Vec4 colorStart;
    Vec4 colorEnd;
    float sizeStart = 0.1f;
    float sizeEnd = 0.1f;
    std::vector<Particle> particles;
};

struct RenderEditorIcon {
    uint32_t entityId = UINT32_MAX;
    EditorIcon icon = EditorIcon::Count;
    Vec3 position{0.0f, 0.0f, 0.0f};    ///< world translation
    bool hasLight = false;
    Vec3 lightColor{1.0f, 1.0f, 1.0f};
};

/// Geometry bounds behind one mesh-library handle, as the renderer draws it.
struct RenderMeshBounds {
    AABB bounds;                         ///< object-space bounds of the vertex positions
    bool skinned = false;
    const SkinBounds* skin = nullptr;    ///< skinned: per-bone bind-space bounds (null or invalid: unknown)
    AABB restPoseBounds = EmptyAabb();   ///< skinned: bounds under the palette uploaded with the mesh
};

/// Owner of the mesh library (the renderer). The render scene asks it for the bounds of the geometry behind each
/// record's mesh handles, because authored MeshRenderer bounds can be stale or default.
class RenderMeshBoundsSource {
public:
    virtual ~RenderMeshBoundsSource() = default;
    /// False when the handle has no drawable geometry (nothing is drawn for it).
    virtual bool MeshBounds(size_t meshHandle, RenderMeshBounds& out) const = 0;
    /// Advances whenever geometry behind any handle is added, replaced or released.
    virtual uint64_t MeshBoundsRevision() const = 0;
};

struct RenderSceneSyncOptions {
    /// Extract editor composition inputs (billboard icons). Hosts without editor overlays skip the work.
    bool editorData = false;
    /// Bounds of drawn geometry. Without it every record's bounds are unknown and no view culls it.
    const RenderMeshBoundsSource* meshBounds = nullptr;
    /// Where records' own materials get their identities. Shared: the render scene keeps the store alive while it
    /// holds ids in it, whichever of the scene and the renderer is destroyed first.
    std::shared_ptr<MaterialStore> materials;
};

struct RenderSceneStats {
    uint64_t syncs = 0;
    bool fullRebuild = false;           ///< last sync started from an empty scene (activation, switch, reset)
    float syncMs = 0.0f;
    float lastFullRebuildMs = 0.0f;
    uint32_t lastFullRebuildObjects = 0;
    uint32_t objects = 0;
    uint32_t lights = 0;
    uint32_t tracedLights = 0;          ///< lights set to ray-traced shadows, disabled ones included
    uint32_t areaLights = 0;            ///< disabled ones included
    uint32_t transformsTracked = 0;
    uint32_t created = 0;               ///< this sync
    uint32_t destroyed = 0;
    uint32_t transformChanged = 0;      ///< records whose world or draw matrix changed
    uint32_t contentChanged = 0;        ///< records whose mesh, material, flags or bounds changed
    uint32_t posesChanged = 0;
    uint32_t worldMatricesEvaluated = 0;
    uint32_t entitiesVisited = 0;       ///< transforms plus mesh instances read this sync
    uint32_t recordsUpdated = 0;        ///< records created or changed this sync (ChangedObjects)
    /// Last sync had to walk every slot or node for removals, because something left the views since the sync before.
    bool removalScan = false;
    uint64_t totalCreated = 0;
    uint64_t totalDestroyed = 0;
    size_t memoryBytes = 0;             ///< estimate from container capacities
};

class RenderScene {
public:
    RenderScene() = default;
    ~RenderScene();
    RenderScene(const RenderScene&) = delete;
    RenderScene& operator=(const RenderScene&) = delete;

    /// Bring the records up to date with the scene. Every entity with a transform is compared against its record
    /// (polling: any writer, including scripts and plugins with registry access, is seen); only changed records are
    /// written. Removal scans run only when an entity left the views. A different scene, or a scene reconstructed from
    /// its source, resets first, so ids from the previous scene become stale.
    void Synchronize(Scene& scene, const RenderSceneSyncOptions& options = {});
    /// Destroy every record (scene unloaded, or a host-side lifecycle boundary such as leaving Play).
    void Reset();

    /// Mesh instances in the same order as a Transform+MeshRenderer view of the source registry.
    const std::vector<const RenderObject*>& Objects() const { return m_ordered; }
    const RenderObject* Find(RenderObjectId id) const;
    /// Size of the slot table (an upper bound on RenderObjectId::index); for per-slot arrays such as visibility.
    size_t SlotCount() const { return m_slots.size(); }
    /// Spatial index over the mesh records, current as of the last Synchronize.
    const RenderSpatialIndex& Spatial() const { return m_spatial; }
    /// The synchronized Scene and its load or play generation: views that keep history drop it when either changes.
    uint64_t SceneIdentity() const { return m_sourceIdentity; }
    uint64_t Generation() const { return m_sourceGeneration; }
    /// Mesh-bounds revision the last Synchronize used (0 without a source). A renderer whose mesh library has moved
    /// on since then must not cull with these bounds.
    uint64_t SyncedMeshBoundsRevision() const { return m_meshBoundsRevision; }
    const RenderObject* FindByEntity(entt::entity entity) const;
    /// The entity's transform parent at the last Synchronize; null for a root or an entity it did not see.
    entt::entity ParentOf(entt::entity entity) const;
    bool IsValid(RenderObjectId id) const { return Find(id) != nullptr; }
    /// The identity of the record's own material copy, created in the sync store on first request and stable after
    /// that (RenderObject::materialId). Creating it is a content change of the record (a new contentSync stamp), so
    /// anything resolved from the record before is rebuilt. None when the record has no copy, the id is stale or
    /// there is no store. Records get no identity unless something asks: most are only drawn by value.
    MaterialId RequestMaterialId(RenderObjectId id) const;

    const std::vector<RenderLight>& Lights() const { return m_lights; }
    const std::vector<RenderEnvironment>& Environments() const { return m_environments; }
    /// The entity named "Environment", otherwise the first (background, IBL source, post).
    const EnvironmentComponent* Environment() const;
    /// The first environment in registry order (lighting reflections).
    const EnvironmentComponent* FirstEnvironment() const;
    const std::vector<RenderCameraEntity>& Cameras() const { return m_cameras; }
    const std::optional<RenderActiveCamera>& ActiveCamera() const { return m_activeCamera; }
    const std::vector<RenderProbeVolume>& ProbeVolumes() const { return m_probeVolumes; }
    const std::vector<RenderParticleEmitter>& ParticleEmitters() const { return m_particles; }
    const std::vector<RenderEditorIcon>& EditorIcons() const { return m_icons; }

    /// Interned asset path; 0 is the empty string.
    const std::string& Path(uint32_t id) const { return m_paths[id < m_paths.size() ? id : 0]; }

    const std::string& SceneName() const { return m_sceneName; }
    const RenderSceneStats& Stats() const { return m_stats; }
    uint64_t SyncSerial() const { return m_syncSerial; }
    /// Newest RenderObject::contentSync handed out. It only grows for the life of this RenderScene (Reset included), so
    /// a consumer that remembers it knows in O(1) whether any record was created or changed its content since.
    uint64_t ContentStamp() const { return m_contentStamp; }
    /// Records the last Synchronize created or changed (transform, content, pose or bounds), in view order. Compare
    /// the record's fields to tell what changed: historyValid is false when created, contentSync for content.
    const std::vector<RenderObjectId>& ChangedObjects() const { return m_changed; }
    /// Records the last Synchronize destroyed; their ids are already stale.
    const std::vector<RenderObjectId>& DestroyedObjects() const { return m_destroyed; }

    /// Development check: compare against a fresh full extraction of the same scene. Returns an empty
    /// string when every record matches, otherwise a description of the first differences.
    std::string CompareWithFreshExtraction(Scene& scene, const RenderSceneSyncOptions& options = {}) const;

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

    void beginScene(Scene& scene);
    uint32_t intern(const std::string& path);
    void syncTransforms(Scene& scene, const RenderSceneSyncOptions& options);
    const TransformNode* resolveWorld(uint32_t index, int depth);
    void syncObjects(Scene& scene, const RenderSceneSyncOptions& options);
    /// Everything the full sync path compares besides transforms: true when the record already matches the entity.
    /// Reads only (worker threads call it).
    bool contentMatches(const entt::registry& registry, entt::entity entity, const MeshRendererComponent& mesh,
                        const RenderObject& object) const;
    void computeBounds(RenderObject& object, const CharacterComponent* character,
                       const RenderMeshBoundsSource* source, AABB& bounds, bool& unknown) const;
    void syncOthers(Scene& scene);
    void destroyObject(uint32_t slot);
    /// Gives every record's material id back to the store.
    void releaseMaterialIds();
    /// The record's own material copy and its identity follow the entity's MaterialComponent (or its absence).
    bool syncMaterial(RenderObject& object, const MaterialComponent* material);
    size_t estimateMemory();

    const Scene* m_source = nullptr;
    uint64_t m_sourceIdentity = 0;
    uint64_t m_sourceGeneration = 0;
    uint64_t m_syncSerial = 0;
    uint32_t m_generationCounter = 0;
    uint64_t m_worldVersionCounter = 0;
    uint64_t m_poseVersion = 0;         ///< last RenderPose::version handed out

    std::vector<RenderObject> m_slots;
    std::vector<uint32_t> m_freeSlots;
    std::vector<uint32_t> m_entitySlot; ///< by entt::to_entity(entity); UINT32_MAX when none
    std::vector<const RenderObject*> m_ordered;
    std::vector<uint32_t> m_movedLastSync;
    std::vector<RenderObjectId> m_changed;
    std::vector<entt::entity> m_scratchEntities; ///< per sync: the view being synchronized, in order
    std::vector<uint8_t> m_scratchState;         ///< per view entity: comparison result
    std::vector<uint32_t> m_scratchSlots;        ///< per view entity: its record slot when classified
    std::vector<RenderObjectId> m_destroyed;
    uint32_t m_liveObjects = 0;
    uint32_t m_liveNodes = 0;
    size_t m_recordHeapBytes = 0;       ///< estimateMemory's per-record and path part, refreshed when they change
    bool m_recordHeapDirty = true;

    std::vector<TransformNode> m_transforms; ///< by entt::to_entity(entity)

    std::vector<std::string> m_paths{std::string()};
    std::unordered_map<std::string, uint32_t> m_pathIds;

    std::string m_sceneName;
    std::vector<RenderLight> m_lights;
    std::vector<RenderEnvironment> m_environments;
    std::vector<RenderCameraEntity> m_cameras;
    std::optional<RenderActiveCamera> m_activeCamera;
    std::vector<RenderProbeVolume> m_probeVolumes;
    std::vector<RenderParticleEmitter> m_particles;
    std::vector<RenderEditorIcon> m_icons;

    RenderSpatialIndex m_spatial;
    const RenderMeshBoundsSource* m_meshBoundsSource = nullptr;
    uint64_t m_meshBoundsRevision = 0;
    std::shared_ptr<MaterialStore> m_materialStore;
    mutable uint64_t m_contentStamp = 0; ///< last RenderObject::contentSync handed out

    RenderSceneStats m_stats;
};

} // namespace Hephaestus
