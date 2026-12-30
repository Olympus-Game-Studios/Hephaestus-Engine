#pragma once

/**
 * @file RenderScene.h
 * @brief The scene as renderers see it: retained records with stable identities, written only where something changed.
 *
 * It knows nothing of the application that fills it. Hosts give every record their own id (RenderId) and write through
 * Begin, Upsert, Remove, Details and End, or through one of the two fillers built on them: SceneSync (Scene/SceneSync.h)
 * reads the ECS of the editor and games, SyncFrameScene (FrameSync.h) reads the FrameScene a standalone application
 * describes each frame. Consumers (the Standard frame renderer, probe baking, future renderer families and previews)
 * read it through const access.
 *
 * It holds no GPU handles and no pointers into the host's data. Mesh parts are mesh-library handles; materials are
 * referenced by asset path (interned) or by a copy of the host's RenderMaterial. Renderer-specific derived data (GPU
 * buffers, resolved pipelines) stays with the renderer, keyed by RenderObjectId.
 *
 * Threading: writing and every accessor run on one thread, the host's. Records are not modified between one End and the
 * next Begin, so a frame never sees a partially updated scene.
 */

#include "../Core/Math.h"
#include "../Gfx/FrameScene.h"
#include "../Gfx/RenderTypes.h"
#include "RenderVisibility.h"
#include "../Material/MaterialStore.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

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

/// Flags copied from RenderMesh, and those only the host knows (kRenderHostFlags).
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
    kRenderCharacter = 1u << 9,           ///< an animated character
    kRenderCharacterController = 1u << 10, ///< moved by a character controller
    kRenderDynamicBody = 1u << 11,        ///< moved by physics, or otherwise not part of what probes are baked from
    kRenderHasMesh = 1u << 12,            ///< RenderMesh::HasValidMesh
    /// Drawn only into the off-screen image RenderObject::renderTarget names, never in the view, shadows, picking, ray
    /// tracing or probes.
    kRenderToTarget = 1u << 13,
    kRenderOutlined = 1u << 14,           ///< the host asks for a selection outline, whatever the frame's selection is
};
inline constexpr uint32_t kRenderHostFlags =
    kRenderCharacter | kRenderCharacterController | kRenderDynamicBody | kRenderOutlined;

/// Copy of a character's bone palette, the deformation input of skinned mesh parts.
struct RenderPose {
    std::vector<Mat4> bonePalette;
    uint64_t version = 0; ///< changes whenever bonePalette does; never repeats within one RenderScene
};

/// One renderable mesh instance.
struct RenderObject {
    RenderObjectId id;
    RenderId entityId = kNoRenderId;    ///< the host's id (an entity in the ECS): ID buffer value and editor id lists
    uint32_t flags = 0;
    uint32_t renderTarget = 0;          ///< interned RenderMesh::renderTarget (0 = none)

    Mat4 world;                         ///< world transform
    Mat4 previousWorld;                 ///< world at the previous synchronization (== world when not moved)
    Mat4 model;                         ///< draw matrix: world, lifted for runtime-generated character meshes
    bool historyValid = false;          ///< false on the first synchronization after creation
    AABB localBounds;                   ///< authored RenderMesh bounds (change detection only)
    /// Conservative world bounds of the geometry the renderer draws for this record: the union of its mesh parts'
    /// bounds from the RenderMeshBoundsSource under model, skinned parts posed through their per-bone bounds.
    /// Without a source it is the authored bounds, which are then not trusted (boundsUnknown).
    AABB worldBounds;
    /// worldBounds cannot be trusted for culling (no bounds source, a skinned part without usable bone bounds,
    /// non-finite values): every view treats the record as visible.
    bool boundsUnknown = true;

    size_t meshHandle = RenderMesh::InvalidMesh;
    std::vector<size_t> meshParts;      ///< every part to draw (RuntimeMeshPartHandles)
    int submeshCount = 0;
    uint32_t meshAsset = 0;             ///< interned meshAssetPath (0 = none): default materials, grouping key
    std::vector<uint32_t> materialPaths; ///< interned appliedMaterialPaths per slot (0 = empty slot)
    std::unique_ptr<RenderMaterial> material; ///< copy of the host's own material for it, stable address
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
    uint64_t worldVersion = 0;          ///< RenderObjectInput::worldVersion world was copied with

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

struct RenderLightRecord {
    RenderId entityId = kNoRenderId;
    RenderLight light;
    bool hasTransform = false;
    /// Local translation and local -Z rotated by local Euler angles: the existing renderer lights use
    /// the entity's own transform without its parents.
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 direction{0.0f, -1.0f, 0.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};       ///< area lights: local X rotated the same way
    Mat4 world;                         ///< full world transform (editor gizmos and icons)
};

struct RenderEnvironmentRecord {
    RenderId entityId = kNoRenderId;
    bool namedEnvironment = false;      ///< the one named "Environment"
    RenderEnvironment environment;
};

struct RenderCameraRecord {
    RenderId entityId = kNoRenderId;
    RenderLens lens;
    bool editorMesh = false;            ///< the editor shows a camera model for it
    Mat4 editorMeshModel;
};

struct RenderProbeVolumeRecord {
    RenderId entityId = kNoRenderId;
    RenderProbeVolume volume;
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

/// Everything of a scene but its meshes. Kept from frame to frame: a host changes what is different (between Begin and
/// End).
struct RenderSceneDetails {
    std::vector<RenderLightRecord> lights;
    std::vector<RenderEnvironmentRecord> environments;
    std::vector<RenderCameraRecord> cameras;
    std::optional<FrameViewCamera> viewCamera; ///< the scene's own camera while it holds the view
    bool cinematicView = false; ///< a sequence holds the view: the player's view models are not in its shots
    std::vector<RenderProbeVolumeRecord> probeVolumes;
    std::vector<RenderParticleEmitter> particleEmitters;
    std::vector<RenderEditorIcon> editorIcons;
};

/// What a host says about one mesh instance. Read during the call only: the scene copies what differs from its record.
struct RenderObjectInput {
    RenderId id = kNoRenderId;            ///< unique among the scene's meshes
    const RenderMesh* mesh = nullptr;     ///< required
    const RenderMaterial* material = nullptr; ///< its own material, used by slots without a material path
    const Mat4* world = nullptr;          ///< required
    const Mat4* model = nullptr;          ///< draw matrix, when it is not world
    std::span<const Mat4> bonePalette;    ///< skinned meshes
    std::span<const Mat4> joints;         ///< in the mesh's space: widens authored bounds when there is no bounds source
    uint32_t hostFlags = 0;               ///< of kRenderHostFlags
    /// Changes whenever world does, for hosts that know; 0: the matrices are compared.
    uint64_t worldVersion = 0;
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
    uint32_t transformsTracked = 0;     ///< SceneSync
    uint32_t created = 0;               ///< this sync
    uint32_t destroyed = 0;
    uint32_t transformChanged = 0;      ///< records whose world or draw matrix changed
    uint32_t contentChanged = 0;        ///< records whose mesh, material, flags or bounds changed
    uint32_t posesChanged = 0;
    uint32_t worldMatricesEvaluated = 0;
    uint32_t entitiesVisited = 0;       ///< read by the filler this sync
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
    virtual ~RenderScene();
    RenderScene(const RenderScene&) = delete;
    RenderScene& operator=(const RenderScene&) = delete;

    // --- Writing: once per frame that changes something, Begin, then any of the others, then End ---
    /// identity and generation name the document: when either differs from the last Begin every record is dropped first,
    /// so ids of the previous document become stale and views drop their history.
    void Begin(uint64_t identity, uint64_t generation, const std::string& name, const RenderSceneSyncOptions& options = {});
    /// Creates the record of input.id or brings it up to date. Only what differs is written, and only that is seen as
    /// changed by consumers. Records that are not mentioned stay as they are.
    RenderObjectId Upsert(const RenderObjectInput& input);
    /// False when there is no such record.
    bool Remove(RenderId id);
    /// Removes every record not upserted since Begin, for hosts that describe the whole scene each time.
    void RemoveMissing();
    RenderSceneDetails& Details() { return m_details; }
    /// Interned id of an asset path (RenderParticleEmitter::materialPath).
    uint32_t Intern(const std::string& path);
    void End();
    /// Destroy every record (scene unloaded, or a host-side lifecycle boundary such as leaving Play).
    virtual void Reset();

    /// Mesh instances: SceneSync keeps the registry's order, other hosts' records are in the order they were created.
    const std::vector<const RenderObject*>& Objects() const { return m_ordered; }
    const RenderObject* Find(RenderObjectId id) const;
    /// Size of the slot table (an upper bound on RenderObjectId::index); for per-slot arrays such as visibility.
    size_t SlotCount() const { return m_slots.size(); }
    /// Spatial index over the mesh records, current as of the last End.
    const RenderSpatialIndex& Spatial() const { return m_spatial; }
    /// The document and its load or play generation: views that keep history drop it when either changes.
    uint64_t SceneIdentity() const { return m_sourceIdentity; }
    uint64_t Generation() const { return m_sourceGeneration; }
    /// Mesh-bounds revision the last synchronization used (0 without a source). A renderer whose mesh library has moved
    /// on since then must not cull with these bounds.
    uint64_t SyncedMeshBoundsRevision() const { return m_meshBoundsRevision; }
    const RenderObject* FindByHostId(RenderId id) const;
    /// The host object this one hangs under (selecting it outlines what is under it); kNoRenderId without a hierarchy.
    virtual RenderId ParentOf(RenderId) const { return kNoRenderId; }
    bool IsValid(RenderObjectId id) const { return Find(id) != nullptr; }
    /// The identity of the record's own material copy, created in the sync store on first request and stable after
    /// that (RenderObject::materialId). Creating it is a content change of the record (a new contentSync stamp), so
    /// anything resolved from the record before is rebuilt. None when the record has no copy, the id is stale or
    /// there is no store. Records get no identity unless something asks: most are only drawn by value.
    MaterialId RequestMaterialId(RenderObjectId id) const;

    const std::vector<RenderLightRecord>& Lights() const { return m_details.lights; }
    const std::vector<RenderEnvironmentRecord>& Environments() const { return m_details.environments; }
    /// The one named "Environment", otherwise the first (background, IBL source, post).
    const RenderEnvironment* Environment() const;
    /// The first environment (lighting reflections).
    const RenderEnvironment* FirstEnvironment() const;
    const std::vector<RenderCameraRecord>& Cameras() const { return m_details.cameras; }
    const std::optional<FrameViewCamera>& ViewCamera() const { return m_details.viewCamera; }
    bool CinematicView() const { return m_details.cinematicView; }
    const std::vector<RenderProbeVolumeRecord>& ProbeVolumes() const { return m_details.probeVolumes; }
    const std::vector<RenderParticleEmitter>& ParticleEmitters() const { return m_details.particleEmitters; }
    const std::vector<RenderEditorIcon>& EditorIcons() const { return m_details.editorIcons; }

    /// Interned asset path; 0 is the empty string.
    const std::string& Path(uint32_t id) const { return m_paths[id < m_paths.size() ? id : 0]; }

    const std::string& SceneName() const { return m_sceneName; }
    const RenderSceneStats& Stats() const { return m_stats; }
    uint64_t SyncSerial() const { return m_syncSerial; }
    /// Newest RenderObject::contentSync handed out. It only grows for the life of this RenderScene (Reset included), so
    /// a consumer that remembers it knows in O(1) whether any record was created or changed its content since.
    uint64_t ContentStamp() const { return m_contentStamp; }
    /// Records the last synchronization created or changed (transform, content, pose or bounds). Compare the record's
    /// fields to tell what changed: historyValid is false when created, contentSync for content.
    const std::vector<RenderObjectId>& ChangedObjects() const { return m_changed; }
    /// Records the last synchronization destroyed; their ids are already stale.
    const std::vector<RenderObjectId>& DestroyedObjects() const { return m_destroyed; }

    /// Empty when both hold the same scene in the same order, otherwise a description of the first differences. Record
    /// ids, change stamps and motion are not compared.
    std::string DescribeDifferences(const RenderScene& other) const;

protected:
    static constexpr uint32_t kNoSlot = UINT32_MAX;
    /// HEPHAESTUS_RENDER_SCENE_FULL_SCAN=1: removal scans, model recomputation and the memory estimate every sync, as
    /// before A5.2. For comparisons; the results are identical.
    static bool FullScan();
    /// Creates the record (slot is kNoSlot) or applies what differs. contentSame: compared already, only the transform
    /// can have changed. Returns its slot.
    uint32_t applyObject(uint32_t slot, const RenderObjectInput& input, bool contentSame);
    /// Everything applyObject compares besides transforms: true when the record already matches. Reads only.
    bool contentMatches(const RenderObjectInput& input, const RenderObject& object) const;
    void destroyObject(uint32_t slot);
    /// The rest of End, once m_ordered is up to date.
    void finish();
    /// Which slot a host id has. SceneSync indexes by entity instead of hashing.
    virtual uint32_t findSlot(RenderId id) const;
    virtual void bindSlot(RenderId id, uint32_t slot); ///< kNoSlot: forget it
    virtual size_t fillerMemory() const { return 0; }

    uint64_t m_sourceIdentity = 0;
    uint64_t m_sourceGeneration = 0;
    uint64_t m_syncSerial = 0;
    std::vector<RenderObject> m_slots;
    std::vector<const RenderObject*> m_ordered;
    uint32_t m_liveObjects = 0;
    bool m_boundsStale = false; ///< this sync: geometry behind any handle may have changed, so every record's bounds
    RenderSceneDetails m_details;
    RenderSceneStats m_stats;

private:
    void updateBounds(RenderObject& object, std::span<const Mat4> joints, bool created, bool recordChanged);
    void computeBounds(RenderObject& object, std::span<const Mat4> joints, AABB& bounds, bool& unknown) const;
    /// Gives every record's material id back to the store.
    void releaseMaterialIds();
    /// The record's own material copy and its identity follow the host's material (or its absence).
    bool syncMaterial(RenderObject& object, const RenderMaterial* material);
    size_t estimateMemory();

    std::chrono::steady_clock::time_point m_syncStart;
    bool m_fullRebuild = false;
    size_t m_pathsBefore = 0;
    uint32_t m_generationCounter = 0;
    uint64_t m_poseVersion = 0;         ///< last RenderPose::version handed out

    std::vector<uint32_t> m_freeSlots;
    std::unordered_map<RenderId, uint32_t> m_hostSlots;
    std::vector<RenderObjectId> m_writeOrder;  ///< Upsert's records, as created (removed ones until End)
    std::vector<uint64_t> m_written;           ///< by slot: the sync that last upserted it
    std::vector<uint32_t> m_movedLastSync;
    std::vector<RenderObjectId> m_createdLastSync;
    std::vector<RenderObjectId> m_changed;
    std::vector<RenderObjectId> m_destroyed;
    size_t m_recordHeapBytes = 0;       ///< estimateMemory's per-record and path part, refreshed when they change
    bool m_recordHeapDirty = true;

    std::vector<std::string> m_paths{std::string()};
    std::unordered_map<std::string, uint32_t> m_pathIds;

    std::string m_sceneName;

    RenderSpatialIndex m_spatial;
    const RenderMeshBoundsSource* m_meshBoundsSource = nullptr;
    uint64_t m_meshBoundsRevision = 0;
    std::shared_ptr<MaterialStore> m_materialStore;
    mutable uint64_t m_contentStamp = 0; ///< last RenderObject::contentSync handed out
};

} // namespace Hephaestus
