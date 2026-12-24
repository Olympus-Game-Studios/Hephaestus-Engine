#include "RenderScene.h"

#include "../Scene/Scene.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <sstream>
#include <thread>

namespace Hephaestus {

namespace {

constexpr const char* kEditorCameraMeshKey = ".engine/meshes/Camera.glb";
constexpr int kMaxHierarchyDepth = 1024;

bool SameBits(const void* a, const void* b, size_t size) { return std::memcmp(a, b, size) == 0; }
bool SameVec3(const Vec3& a, const Vec3& b) { return SameBits(&a, &b, sizeof(Vec3)); }
bool SameVec4(const Vec4& a, const Vec4& b) { return SameBits(&a, &b, sizeof(Vec4)); }
bool SameMat4(const Mat4& a, const Mat4& b) { return SameBits(a.m, b.m, sizeof(a.m)); }
bool SameAabb(const AABB& a, const AABB& b) { return SameVec3(a.min, b.min) && SameVec3(a.max, b.max); }

bool SameMaterial(const MaterialComponent& a, const MaterialComponent& b)
{
    return SameVec3(a.albedo, b.albedo) && a.metallic == b.metallic && a.roughness == b.roughness && a.ao == b.ao &&
           SameVec3(a.emissive, b.emissive) && a.emissiveStrength == b.emissiveStrength &&
           a.reflectionStrength == b.reflectionStrength && a.specular == b.specular && a.opacity == b.opacity &&
           a.opacityMask == b.opacityMask && a.refraction == b.refraction && a.blendMode == b.blendMode &&
           a.useAlbedoTexture == b.useAlbedoTexture && a.albedoTexturePath == b.albedoTexturePath &&
           a.useNormalTexture == b.useNormalTexture && a.normalTexturePath == b.normalTexturePath &&
           a.useRoughnessTexture == b.useRoughnessTexture && a.roughnessTexturePath == b.roughnessTexturePath &&
           a.useMetallicTexture == b.useMetallicTexture && a.metallicTexturePath == b.metallicTexturePath &&
           a.useAoTexture == b.useAoTexture && a.aoTexturePath == b.aoTexturePath &&
           a.roughnessChannel == b.roughnessChannel && a.metallicChannel == b.metallicChannel &&
           a.aoChannel == b.aoChannel && a.useWorldAlignedTexture == b.useWorldAlignedTexture &&
           a.worldTextureScale == b.worldTextureScale;
}

// Same order of operations as TransformComponent::GetLocalMatrix, so world matrices match
// Scene::GetWorldTransform bit for bit.
Mat4 LocalMatrix(const Vec3& position, const Vec3& rotation, const Vec3& scale)
{
    TransformComponent local;
    local.position = position;
    local.rotation = rotation;
    local.scale = scale;
    return local.GetLocalMatrix();
}

Vec3 LightDirection(const TransformComponent& transform)
{
    Mat4 rotation = Mat4::RotationZ(transform.rotation.z);
    rotation = Mat4::Multiply(Mat4::RotationY(transform.rotation.y), rotation);
    rotation = Mat4::Multiply(Mat4::RotationX(transform.rotation.x), rotation);
    return vnorm(Mat4::TransformDirection(rotation, Vec3(0, 0, -1)));
}

bool SameParts(const std::vector<size_t>& parts, const MeshRendererComponent& mesh)
{
    if (!mesh.meshPartHandles.empty()) {
        return parts == mesh.meshPartHandles;
    }
    if (mesh.HasValidMesh()) {
        return parts.size() == 1 && parts[0] == mesh.meshHandle;
    }
    return parts.empty();
}

// HEPHAESTUS_RENDER_SCENE_FULL_SCAN=1: removal scans, model recomputation and the memory estimate every sync, as
// before A5.2. For comparisons; the results are identical.
bool FullScan()
{
    static const bool full = [] {
        const char* value = std::getenv("HEPHAESTUS_RENDER_SCENE_FULL_SCAN");
        return value && *value && *value != '0';
    }();
    return full;
}

// Runs fn(begin, end) over [0, count) in chunks on worker threads when count is large enough to pay for them. fn must
// only read shared state and write its own index range.
// shortcut: std::async per chunk (pooled threads on MSVC, new threads elsewhere); use a shared job system once the
// engine has one.
template <typename Fn>
void ParallelFor(size_t count, const Fn& fn)
{
    constexpr size_t kMinChunk = 4096;
    static const size_t maxChunks = [] {
        if (const char* value = std::getenv("HEPHAESTUS_RENDER_SCENE_THREADS")) {
            return static_cast<size_t>(std::max(1L, std::strtol(value, nullptr, 10)));
        }
        return std::clamp<size_t>(std::thread::hardware_concurrency() / 2, 1, 8);
    }();
    const size_t chunks = std::min(maxChunks, count / kMinChunk);
    if (chunks < 2) {
        fn(size_t{0}, count);
        return;
    }
    const size_t step = (count + chunks - 1) / chunks;
    std::vector<std::future<void>> jobs;
    jobs.reserve(chunks - 1);
    for (size_t c = 1; c < chunks; ++c) {
        jobs.push_back(std::async(std::launch::async, [&fn, c, step, count] {
            fn(c * step, std::min(count, (c + 1) * step));
        }));
    }
    fn(size_t{0}, step);
    for (std::future<void>& job : jobs) job.get();
}

uint32_t ObjectFlags(const entt::registry& registry, entt::entity entity, const MeshRendererComponent& mesh)
{
    uint32_t flags = 0;
    auto set = [&](bool on, uint32_t flag) {
        if (on) flags |= flag;
    };
    set(mesh.visible, kRenderVisible);
    set(mesh.hideInGame, kRenderHideInGame);
    set(mesh.viewModel, kRenderViewModel);
    set(mesh.drawOverWorld, kRenderDrawOverWorld);
    set(mesh.castShadows, kRenderCastShadows);
    set(mesh.showHiddenOutline, kRenderShowHiddenOutline);
    set(mesh.backfaceCulling, kRenderBackfaceCulling);
    set(mesh.previewGhost, kRenderPreviewGhost);
    set(mesh.runtimeGenerated, kRenderRuntimeGenerated);
    set(mesh.HasValidMesh(), kRenderHasMesh);
    set(registry.all_of<CharacterComponent>(entity), kRenderCharacter);
    set(registry.all_of<CharacterControllerComponent>(entity), kRenderCharacterController);
    const auto* body = registry.try_get<RigidBodyComponent>(entity);
    set(body && !body->IsStatic(), kRenderDynamicBody);
    return flags;
}

bool SamePose(const RenderObject& object, const CharacterComponent* character)
{
    const bool poseReady = character && character->runtimeReady && !character->bonePalette.empty();
    if (!poseReady) return !object.pose;
    return object.pose && object.pose->bonePalette.size() == character->bonePalette.size() &&
           SameBits(object.pose->bonePalette.data(), character->bonePalette.data(),
                    character->bonePalette.size() * sizeof(Mat4));
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────────

const RenderObject* RenderScene::Find(RenderObjectId id) const
{
    if (id.index >= m_slots.size()) return nullptr;
    const RenderObject& object = m_slots[id.index];
    return object.id == id ? &object : nullptr;
}

const RenderObject* RenderScene::FindByEntity(entt::entity entity) const
{
    if (entity == entt::null) return nullptr;
    const auto index = static_cast<size_t>(entt::to_entity(entity));
    if (index >= m_entitySlot.size() || m_entitySlot[index] == UINT32_MAX) return nullptr;
    const RenderObject& object = m_slots[m_entitySlot[index]];
    return object.entity == entity ? &object : nullptr;
}

const EnvironmentComponent* RenderScene::Environment() const
{
    for (const RenderEnvironment& env : m_environments) {
        if (env.namedEnvironment) return &env.environment;
    }
    return FirstEnvironment();
}

const EnvironmentComponent* RenderScene::FirstEnvironment() const
{
    return m_environments.empty() ? nullptr : &m_environments.front().environment;
}

uint32_t RenderScene::intern(const std::string& path)
{
    if (path.empty()) return 0;
    const auto [it, inserted] = m_pathIds.try_emplace(path, static_cast<uint32_t>(m_paths.size()));
    if (inserted) m_paths.push_back(path);
    return it->second;
}

RenderScene::~RenderScene() { releaseMaterialIds(); }

void RenderScene::releaseMaterialIds()
{
    if (!m_materialStore) return;
    for (RenderObject& object : m_slots) {
        m_materialStore->Destroy(object.materialId);
        object.materialId = {};
    }
}

bool RenderScene::syncMaterial(RenderObject& object, const MaterialComponent* material)
{
    if (!material) {
        if (!object.material) return false;
        if (m_materialStore) m_materialStore->Destroy(object.materialId);
        object.materialId = {};
        object.material.reset();
        return true;
    }
    if (!object.material) {
        object.material = std::make_unique<MaterialComponent>(*material); // identity on request (RequestMaterialId)
        return true;
    }
    if (SameMaterial(*object.material, *material)) return false;
    *object.material = *material; // in place: same identity (if any), new revision
    if (m_materialStore) m_materialStore->Changed(object.materialId, object.material.get());
    return true;
}

MaterialId RenderScene::RequestMaterialId(RenderObjectId id) const
{
    const RenderObject* object = Find(id);
    if (!object || !object->material || !m_materialStore) return {};
    if (!object->materialId) {
        object->materialId = m_materialStore->Create(MaterialKind::ObjectOverride, object->material.get());
        object->contentSync = ++m_contentStamp; // slots resolved without the id are stale now
    }
    return object->materialId;
}

void RenderScene::Reset()
{
    releaseMaterialIds();
    m_stats.totalDestroyed += m_ordered.size();
    // Release capacity too: a reset is a scene switch or unload, and the next scene may be far smaller.
    const auto release = [](auto& items) { std::decay_t<decltype(items)>().swap(items); };
    release(m_slots);
    release(m_freeSlots);
    release(m_entitySlot);
    release(m_ordered);
    release(m_movedLastSync);
    release(m_changed);
    release(m_destroyed);
    release(m_transforms);
    m_liveObjects = 0;
    m_liveNodes = 0;
    m_recordHeapBytes = 0;
    m_recordHeapDirty = true;
    m_spatial.Clear();
    m_meshBoundsSource = nullptr;
    m_meshBoundsRevision = 0;
    m_paths.assign(1, std::string());
    m_pathIds.clear();
    m_lights.clear();
    m_environments.clear();
    m_cameras.clear();
    m_activeCamera.reset();
    m_probeVolumes.clear();
    m_particles.clear();
    m_icons.clear();
    m_sceneName.clear();
    m_source = nullptr;
    m_sourceIdentity = 0;
    m_sourceGeneration = 0;
    m_stats.objects = 0;
    m_stats.lights = 0;
    m_stats.transformsTracked = 0;
    m_stats.memoryBytes = 0;
}

void RenderScene::beginScene(Scene& scene)
{
    if (m_source == &scene && m_sourceIdentity == scene.GetIdentity() &&
        m_sourceGeneration == scene.GetRuntimeGeneration()) {
        return;
    }
    Reset();
    m_source = &scene;
    m_sourceIdentity = scene.GetIdentity();
    m_sourceGeneration = scene.GetRuntimeGeneration();
}

void RenderScene::Synchronize(Scene& scene, const RenderSceneSyncOptions& options)
{
    const auto start = std::chrono::steady_clock::now();
    beginScene(scene);
    ++m_syncSerial;
    if (m_sceneName != scene.GetName()) m_sceneName = scene.GetName();
    const bool fullRebuild = m_slots.empty() && m_transforms.empty();
    m_stats.created = m_stats.destroyed = m_stats.transformChanged = m_stats.contentChanged = 0;
    m_stats.posesChanged = m_stats.worldMatricesEvaluated = 0;
    m_stats.entitiesVisited = 0;
    m_stats.removalScan = false;
    m_changed.clear();
    m_destroyed.clear();
    const size_t pathsBefore = m_paths.size();

    syncTransforms(scene, options);
    m_spatial.BeginSync();
    syncObjects(scene, options);
    m_spatial.EndSync(m_syncSerial);
    syncOthers(scene);

    m_stats.syncs = m_syncSerial;
    m_stats.fullRebuild = fullRebuild;
    m_stats.objects = static_cast<uint32_t>(m_ordered.size());
    m_stats.lights = static_cast<uint32_t>(m_lights.size());
    m_stats.recordsUpdated = static_cast<uint32_t>(m_changed.size());
    if (m_stats.created || m_stats.destroyed || m_stats.contentChanged || m_stats.posesChanged ||
        m_paths.size() != pathsBefore || FullScan()) {
        m_recordHeapDirty = true;
    }
    m_stats.memoryBytes = estimateMemory();
    m_stats.syncMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (fullRebuild) {
        m_stats.lastFullRebuildMs = m_stats.syncMs;
        m_stats.lastFullRebuildObjects = m_stats.objects;
    }

    // Development check for writes the incremental path missed: HEPHAESTUS_RENDER_SCENE_VERIFY=<every N syncs>.
    static const long verifyEvery = [] {
        const char* value = std::getenv("HEPHAESTUS_RENDER_SCENE_VERIFY");
        return value ? std::strtol(value, nullptr, 10) : 0L;
    }();
    // Full rebuilds are fresh extractions already; skipping them also keeps the comparison's own sync from recursing.
    if (verifyEvery > 0 && !m_stats.fullRebuild && m_syncSerial % static_cast<uint64_t>(verifyEvery) == 0) {
        const std::string difference = CompareWithFreshExtraction(scene, options);
        if (!difference.empty()) {
            std::cerr << "[RenderScene] Incremental state differs from a fresh extraction: " << difference << "\n";
        }
    }
}

void RenderScene::syncTransforms(Scene& scene, const RenderSceneSyncOptions& options)
{
    auto& registry = scene.GetRegistry();
    auto view = registry.view<TransformComponent>();
    m_scratchEntities.assign(view.begin(), view.end());
    const auto visited = static_cast<uint32_t>(m_scratchEntities.size());
    m_scratchState.resize(visited);
    // Compare every transform with its node on worker threads (reads only), then apply the differences in order.
    // Unchanged nodes are never written, so a static scene costs the comparison alone.
    const bool full = FullScan();
    ParallelFor(visited, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const entt::entity entity = m_scratchEntities[i];
            const auto index = static_cast<size_t>(entt::to_entity(entity));
            const TransformComponent& transform = view.get<TransformComponent>(entity);
            const TransformNode* node = index < m_transforms.size() ? &m_transforms[index] : nullptr;
            m_scratchState[i] = full || !node || node->entity != entity || node->worldVersion == 0 ||
                                !SameVec3(node->position, transform.position) ||
                                !SameVec3(node->rotation, transform.rotation) ||
                                !SameVec3(node->scale, transform.scale) || node->parent != transform.parent;
        }
    });
    for (uint32_t i = 0; i < visited; ++i) {
        if (!m_scratchState[i]) continue;
        const entt::entity entity = m_scratchEntities[i];
        const TransformComponent& transform = view.get<TransformComponent>(entity);
        const auto index = static_cast<size_t>(entt::to_entity(entity));
        if (index >= m_transforms.size()) {
            m_transforms.resize(index + 1);
        }
        TransformNode& node = m_transforms[index];
        if (node.entity != entity) {
            if (node.entity == entt::null) ++m_liveNodes; // otherwise a stale node of a reused index is replaced
            node = TransformNode{};
            node.entity = entity;
        }
        if (node.worldVersion == 0 || !SameVec3(node.position, transform.position) ||
            !SameVec3(node.rotation, transform.rotation) || !SameVec3(node.scale, transform.scale) ||
            node.parent != transform.parent) {
            node.position = transform.position;
            node.rotation = transform.rotation;
            node.scale = transform.scale;
            node.parent = transform.parent;
            node.dirty = true;
        }
    }
    // Every live node whose entity is in the view was visited, so more live nodes than visits means some left it.
    if (m_liveNodes != visited || FullScan()) {
        m_stats.removalScan = true;
        for (TransformNode& node : m_transforms) {
            if (node.entity != entt::null &&
                !(registry.valid(node.entity) && registry.all_of<TransformComponent>(node.entity))) {
                node = TransformNode{};
                --m_liveNodes;
            }
        }
    }
    m_stats.transformsTracked = m_liveNodes;
    m_stats.entitiesVisited += visited;

    m_icons.clear();
    if (options.editorData) {
        for (entt::entity entity : view) {
            const std::optional<EditorIcon> icon = EditorIconFor(registry, entity);
            if (!icon) continue;
            RenderEditorIcon& out = m_icons.emplace_back();
            out.entityId = static_cast<uint32_t>(entity);
            out.icon = *icon;
            const Mat4& world = resolveWorld(static_cast<uint32_t>(entt::to_entity(entity)), 0)->world;
            out.position = Vec3(world.m[12], world.m[13], world.m[14]);
            if (const auto* light = registry.try_get<LightComponent>(entity)) {
                out.hasLight = true;
                out.lightColor = light->color;
            }
        }
    }
}

const RenderScene::TransformNode* RenderScene::resolveWorld(uint32_t index, int depth)
{
    TransformNode& node = m_transforms[index];
    if (node.parent == entt::null) {
        // A root needs no memo: its world depends on its own values only, and the check is a read.
        if (node.dirty || node.worldVersion == 0 || node.parentVersionUsed != 0) {
            node.world = LocalMatrix(node.position, node.rotation, node.scale);
            node.worldVersion = ++m_worldVersionCounter;
            node.parentVersionUsed = 0;
            node.dirty = false;
            ++m_stats.worldMatricesEvaluated;
        }
        return &node;
    }
    if (node.resolvedSync == m_syncSerial || depth > kMaxHierarchyDepth) {
        return &node;
    }
    node.resolvedSync = m_syncSerial;
    const TransformNode* parent = nullptr;
    if (node.parent != entt::null) {
        const auto parentIndex = static_cast<size_t>(entt::to_entity(node.parent));
        if (parentIndex < m_transforms.size() && m_transforms[parentIndex].entity == node.parent) {
            parent = resolveWorld(static_cast<uint32_t>(parentIndex), depth + 1);
        }
    }
    // Versions rather than "changed this sync", so a node first needed several syncs after it changed (or
    // whose parent changed meanwhile) is still recomputed.
    const uint64_t parentVersion = parent ? parent->worldVersion : 0;
    if (node.dirty || node.worldVersion == 0 || node.parentVersionUsed != parentVersion) {
        const Mat4 local = LocalMatrix(node.position, node.rotation, node.scale);
        // Scene::GetWorldTransform multiplies by Identity when the parent handle has no transform.
        node.world = node.parent != entt::null ? Mat4::Multiply(parent ? parent->world : Mat4::Identity(), local)
                                               : local;
        node.worldVersion = ++m_worldVersionCounter;
        node.parentVersionUsed = parentVersion;
        node.dirty = false;
        ++m_stats.worldMatricesEvaluated;
    }
    return &node;
}

void RenderScene::destroyObject(uint32_t slot)
{
    RenderObject& object = m_slots[slot];
    if (object.entity != entt::null) {
        const auto index = static_cast<size_t>(entt::to_entity(object.entity));
        if (index < m_entitySlot.size() && m_entitySlot[index] == slot) {
            m_entitySlot[index] = UINT32_MAX;
        }
    }
    if (m_materialStore) m_materialStore->Destroy(object.materialId);
    m_destroyed.push_back(object.id);
    object = RenderObject{};
    --m_liveObjects;
    m_spatial.Remove(slot);
    m_freeSlots.push_back(slot);
    ++m_stats.destroyed;
    ++m_stats.totalDestroyed;
}

void RenderScene::computeBounds(RenderObject& object, const CharacterComponent* character,
                                const RenderMeshBoundsSource* source, AABB& bounds, bool& unknown) const
{
    if (!source || !object.Has(kRenderHasMesh)) {
        // Authored bounds: not trusted for culling (stale after re-import, default for handles set without bounds).
        bounds = TransformAabb(object.localBounds, object.model);
        if (character && character->runtimeReady) {
            for (const Mat4& joint : character->worldPose) {
                ExpandAabb(bounds, Mat4::TransformPoint(object.model, Vec3(joint.m[12], joint.m[13], joint.m[14])));
            }
        }
        unknown = true;
        return;
    }
    AABB local = EmptyAabb();
    unknown = false;
    for (size_t handle : object.meshParts) {
        RenderMeshBounds mesh;
        if (!source->MeshBounds(handle, mesh)) continue; // nothing is drawn for this handle
        AABB part = mesh.bounds;
        if (mesh.skinned) {
            // The renderer draws with the pose palette, or the palette uploaded with the mesh when no pose (or no
            // pose bone set) is available, or unskinned when the mesh has no bone set: cover all three.
            if (!mesh.skin || !mesh.skin->valid || IsEmptyAabb(mesh.restPoseBounds)) {
                unknown = true;
                break;
            }
            ExpandAabb(part, mesh.restPoseBounds);
            if (object.pose) {
                ExpandAabb(part, PosedSkinBounds(*mesh.skin, object.pose->bonePalette.data(),
                                                 object.pose->bonePalette.size()));
            }
        }
        if (!IsUsableAabb(part)) {
            unknown = true;
            break;
        }
        ExpandAabb(local, part);
    }
    if (unknown || IsEmptyAabb(local)) {
        // Nothing drawable yet (unknown stays false: no draw to protect) or unusable bounds.
        bounds = TransformAabb(IsEmptyAabb(local) ? object.localBounds : local, object.model);
        return;
    }
    bounds = TransformAabb(local, object.model);
    unknown = !IsUsableAabb(bounds);
}

bool RenderScene::contentMatches(const entt::registry& registry, entt::entity entity, const MeshRendererComponent& mesh,
                                 const RenderObject& object) const
{
    const uint32_t flags = ObjectFlags(registry, entity, mesh);
    if (object.flags != flags || object.meshHandle != mesh.meshHandle || object.submeshCount != mesh.submeshCount ||
        !SameAabb(object.localBounds, mesh.localBounds) || !SameParts(object.meshParts, mesh) ||
        Path(object.meshAsset) != mesh.meshAssetPath ||
        object.materialPaths.size() != mesh.appliedMaterialPaths.size()) {
        return false;
    }
    for (size_t i = 0; i < object.materialPaths.size(); ++i) {
        if (Path(object.materialPaths[i]) != mesh.appliedMaterialPaths[i]) return false;
    }
    const auto* tag = registry.try_get<TagComponent>(entity);
    if (object.name != (tag ? tag->tag : m_paths[0])) return false;
    const auto* material = registry.try_get<MaterialComponent>(entity);
    if (static_cast<bool>(material) != static_cast<bool>(object.material) ||
        (material && !SameMaterial(*material, *object.material))) {
        return false;
    }
    return SamePose(object, (flags & kRenderCharacter) ? registry.try_get<CharacterComponent>(entity) : nullptr);
}

void RenderScene::syncObjects(Scene& scene, const RenderSceneSyncOptions& options)
{
    auto& registry = scene.GetRegistry();
    // New geometry behind any handle (upload, hot reload, release) can change bounds without a record change.
    const uint64_t revision = options.meshBounds ? options.meshBounds->MeshBoundsRevision() : 0;
    const bool boundsSourceChanged = options.meshBounds != m_meshBoundsSource || revision != m_meshBoundsRevision;
    m_meshBoundsSource = options.meshBounds;
    m_meshBoundsRevision = revision;
    if (options.materials != m_materialStore) {
        // Another store (or none): ids in the old one are gone; consumers request new ones in the new store.
        for (RenderObject& object : m_slots) {
            if (object.materialId) object.contentSync = ++m_contentStamp;
        }
        releaseMaterialIds();
        m_materialStore = options.materials;
    }
    auto view = registry.view<TransformComponent, MeshRendererComponent>();

    std::vector<uint32_t> order;
    order.reserve(m_ordered.size());
    const std::vector<uint32_t> movedLastSync = std::move(m_movedLastSync);
    m_movedLastSync.clear();

    m_scratchEntities.assign(view.begin(), view.end());
    const auto visited = static_cast<uint32_t>(m_scratchEntities.size());
    m_scratchState.resize(visited);
    m_scratchSlots.resize(visited);
    // Classify on worker threads, reading only. kContentSame records match their entity in everything the full path
    // below compares except the transform; kClean ones also kept their world; kCheckWorld ones have a parent, whose
    // world is resolved in order below. Everything else (new, changed, unsure) takes the full path, which compares
    // and applies.
    enum : uint8_t { kClean, kCheckWorld, kContentSame, kFullPath };
    const bool full = FullScan() || boundsSourceChanged;
    const entt::registry& reader = registry; // const access never creates pools, so workers can share it
    ParallelFor(visited, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const entt::entity entity = m_scratchEntities[i];
            const auto entityIndex = static_cast<size_t>(entt::to_entity(entity));
            const uint32_t slot = entityIndex < m_entitySlot.size() ? m_entitySlot[entityIndex] : UINT32_MAX;
            m_scratchSlots[i] = slot;
            m_scratchState[i] = kFullPath;
            if (full || slot == UINT32_MAX) continue;
            const RenderObject& object = m_slots[slot];
            const MeshRendererComponent& mesh = reader.get<MeshRendererComponent>(entity);
            // historyValid false: created last sync, the full path validates its history now.
            if (object.entity != entity || !object.historyValid || mesh.runtimeGenerated ||
                !contentMatches(reader, entity, mesh, object)) {
                continue;
            }
            const TransformNode& node = m_transforms[entityIndex];
            if (node.parent != entt::null) {
                m_scratchState[i] = kCheckWorld;
            } else {
                const bool sameWorld = !node.dirty && node.parentVersionUsed == 0 && node.worldVersion == object.worldVersion;
                m_scratchState[i] = sameWorld ? kClean : kContentSame;
            }
        }
    });

    for (uint32_t i = 0; i < visited; ++i) {
        const entt::entity entity = m_scratchEntities[i];
        uint8_t state = m_scratchState[i];
        if (state == kCheckWorld) {
            const uint64_t version = resolveWorld(static_cast<uint32_t>(entt::to_entity(entity)), 0)->worldVersion;
            state = version == m_slots[m_scratchSlots[i]].worldVersion ? kClean : kContentSame;
        }
        if (state == kClean) {
            order.push_back(m_scratchSlots[i]);
            continue;
        }
        const bool contentSame = state == kContentSame; // compared already: only the transform changed
        const MeshRendererComponent& mesh = view.get<MeshRendererComponent>(entity);
        const auto entityIndex = static_cast<size_t>(entt::to_entity(entity));
        if (entityIndex >= m_entitySlot.size()) {
            m_entitySlot.resize(entityIndex + 1, UINT32_MAX);
        }
        uint32_t slot = m_entitySlot[entityIndex];
        if (slot != UINT32_MAX && m_slots[slot].entity != entity) {
            destroyObject(slot); // the ECS slot was reused by a new entity: never inherit its record
            slot = UINT32_MAX;
        }
        const bool created = slot == UINT32_MAX;
        if (created) {
            if (!m_freeSlots.empty()) {
                slot = m_freeSlots.back();
                m_freeSlots.pop_back();
            } else {
                slot = static_cast<uint32_t>(m_slots.size());
                m_slots.emplace_back();
            }
            m_entitySlot[entityIndex] = slot;
            RenderObject& fresh = m_slots[slot];
            fresh.id = RenderObjectId{slot, ++m_generationCounter};
            fresh.entity = entity;
            fresh.entityId = static_cast<uint32_t>(entity);
            ++m_liveObjects;
            ++m_stats.created;
            ++m_stats.totalCreated;
        }
        RenderObject& object = m_slots[slot];
        order.push_back(slot); // unchanged records are only read below

        // Content: flags, mesh, materials, bounds, name.
        const uint32_t flags = contentSame ? object.flags : ObjectFlags(registry, entity, mesh);
        const auto* tag = contentSame ? nullptr : registry.try_get<TagComponent>(entity);
        const std::string& name = tag ? tag->tag : m_paths[0];
        bool contentChanged = !contentSame && (created || object.flags != flags || object.meshHandle != mesh.meshHandle ||
                              object.submeshCount != mesh.submeshCount || !SameAabb(object.localBounds, mesh.localBounds) ||
                              !SameParts(object.meshParts, mesh) || Path(object.meshAsset) != mesh.meshAssetPath ||
                              object.materialPaths.size() != mesh.appliedMaterialPaths.size() || object.name != name);
        if (!contentChanged && !contentSame) {
            for (size_t i = 0; i < object.materialPaths.size(); ++i) {
                if (Path(object.materialPaths[i]) != mesh.appliedMaterialPaths[i]) {
                    contentChanged = true;
                    break;
                }
            }
        }
        if (contentChanged) {
            object.flags = flags;
            object.meshHandle = mesh.meshHandle;
            object.submeshCount = mesh.submeshCount;
            object.localBounds = mesh.localBounds;
            object.meshParts = RuntimeMeshPartHandles(mesh);
            object.meshAsset = intern(mesh.meshAssetPath);
            object.materialPaths.resize(mesh.appliedMaterialPaths.size());
            for (size_t i = 0; i < mesh.appliedMaterialPaths.size(); ++i) {
                object.materialPaths[i] = intern(mesh.appliedMaterialPaths[i]);
            }
            object.name = name;
        }
        if (!contentSame) contentChanged |= syncMaterial(object, registry.try_get<MaterialComponent>(entity));

        // Deformation input: the character's bone palette.
        const CharacterComponent* character =
            (flags & kRenderCharacter) ? registry.try_get<CharacterComponent>(entity) : nullptr;
        const bool poseReady = character && character->runtimeReady && !character->bonePalette.empty();
        bool poseChanged = false;
        if (contentSame) {
            // the pose matched too
        } else if (poseReady) {
            if (!object.pose) {
                object.pose = std::make_unique<RenderPose>();
            }
            std::vector<Mat4>& palette = object.pose->bonePalette;
            if (palette.size() != character->bonePalette.size() ||
                !SameBits(palette.data(), character->bonePalette.data(), palette.size() * sizeof(Mat4))) {
                palette = character->bonePalette;
                ++object.pose->version;
                poseChanged = true;
            }
        } else if (object.pose) {
            object.pose.reset();
            poseChanged = true;
        }

        // Transforms. Runtime-generated character meshes sit with their feet on the entity origin, using
        // the current pose because bind-pose bounds miss planted feet.
        const TransformNode* node = resolveWorld(static_cast<uint32_t>(entityIndex), 0);
        const bool worldChanged = created || node->worldVersion != object.worldVersion;
        if (worldChanged) object.worldVersion = node->worldVersion;
        // The draw matrix depends on world, the runtime-generated flag and bounds (content), and the pose: with none
        // of them changed it is the one already stored.
        Mat4 model;
        bool modelChanged = false;
        if (worldChanged || contentChanged || mesh.runtimeGenerated || FullScan()) {
            model = node->world;
            if (mesh.runtimeGenerated) {
                float minY = mesh.localBounds.min.y;
                if (character && character->runtimeReady) {
                    for (const Mat4& pose : character->worldPose) {
                        minY = std::min(minY, pose.m[13]);
                    }
                }
                if (minY < -1.0e-3f) {
                    model = Mat4::Multiply(model, Mat4::Translation(Vec3(0.0f, -minY, 0.0f)));
                }
            }
            modelChanged = created || !SameMat4(model, object.model);
        }
        if (object.historyValid == created) object.historyValid = !created;
        if (worldChanged || modelChanged) {
            object.previousWorld = created ? node->world : object.world;
            object.world = node->world;
            object.model = model;
            m_movedLastSync.push_back(slot);
            ++m_stats.transformChanged;
        }
        const bool recordChanged = worldChanged || modelChanged || contentChanged || poseChanged;
        bool changed = recordChanged;
        if (recordChanged || boundsSourceChanged) {
            AABB bounds;
            bool unknown = true;
            computeBounds(object, character, options.meshBounds, bounds, unknown);
            const bool boundsChanged = !SameAabb(bounds, object.worldBounds) || unknown != object.boundsUnknown;
            object.worldBounds = bounds;
            object.boundsUnknown = unknown;
            changed |= boundsChanged;
            if (changed) object.changedSync = m_syncSerial;
            if (created || boundsChanged) {
                m_spatial.Upsert(slot, object.id.generation, bounds, unknown, m_syncSerial);
            }
        }
        if (changed) m_changed.push_back(object.id);
        if (contentChanged) object.contentSync = ++m_contentStamp;
        if (contentChanged && !created) ++m_stats.contentChanged;
        if (poseChanged) ++m_stats.posesChanged;
    }

    // Motion ended: previous catches up with current.
    for (uint32_t slot : movedLastSync) {
        RenderObject& object = m_slots[slot];
        if (object.id && object.changedSync != m_syncSerial) {
            object.previousWorld = object.world;
        }
    }

    // Each visit matched one live record, so more live records than visits means some entity left the view.
    if (m_liveObjects != visited || FullScan()) {
        m_stats.removalScan = true;
        for (uint32_t slot = 0; slot < m_slots.size(); ++slot) {
            const entt::entity entity = m_slots[slot].entity;
            if (m_slots[slot].id && !(registry.valid(entity) &&
                                      registry.all_of<TransformComponent, MeshRendererComponent>(entity))) {
                destroyObject(slot);
            }
        }
    }
    m_stats.entitiesVisited += visited;

    m_ordered.clear();
    m_ordered.reserve(order.size());
    for (uint32_t slot : order) {
        m_ordered.push_back(&m_slots[slot]);
    }
}

void RenderScene::syncOthers(Scene& scene)
{
    auto& registry = scene.GetRegistry();

    m_lights.clear();
    for (entt::entity entity : registry.view<LightComponent>()) {
        RenderLight& out = m_lights.emplace_back();
        out.entity = entity;
        out.entityId = static_cast<uint32_t>(entity);
        out.light = registry.get<LightComponent>(entity);
        if (const auto* transform = registry.try_get<TransformComponent>(entity)) {
            out.hasTransform = true;
            out.position = transform->position;
            if (out.light.type == LightType::Directional || out.light.type == LightType::Spot) {
                out.direction = LightDirection(*transform);
            }
            out.world = resolveWorld(static_cast<uint32_t>(entt::to_entity(entity)), 0)->world;
        } else {
            out.world = Mat4::Identity();
        }
    }

    m_environments.clear();
    for (entt::entity entity : registry.view<EnvironmentComponent>()) {
        RenderEnvironment& out = m_environments.emplace_back();
        out.entity = entity;
        const auto* tag = registry.try_get<TagComponent>(entity);
        out.namedEnvironment = tag && tag->tag == "Environment";
        out.environment = registry.get<EnvironmentComponent>(entity);
    }

    m_cameras.clear();
    auto cameraView = registry.view<TransformComponent, CameraComponent>();
    for (entt::entity entity : cameraView) {
        RenderCameraEntity& out = m_cameras.emplace_back();
        out.entity = entity;
        out.entityId = static_cast<uint32_t>(entity);
        out.camera = cameraView.get<CameraComponent>(entity);
        const auto* own = registry.try_get<MeshRendererComponent>(entity);
        out.hasOwnEditorMesh = own && own->meshAssetPath == kEditorCameraMeshKey;
        out.viewValid = TryMakeCameraView(scene, Entity(entity, &scene), out.view);
    }
    m_activeCamera.reset();
    if (const std::optional<ActiveCameraView> active = TryReadActiveCameraView(scene)) {
        m_activeCamera = RenderActiveCamera{*active, scene.GetWorldTransform(Entity(active->entity, &scene))};
    }

    m_probeVolumes.clear();
    for (entt::entity entity : registry.view<ProbeVolumeComponent>()) {
        RenderProbeVolume& out = m_probeVolumes.emplace_back();
        out.entity = entity;
        out.entityId = static_cast<uint32_t>(entity);
        out.volume = registry.get<ProbeVolumeComponent>(entity);
        out.world = scene.GetWorldTransform(Entity(entity, &scene));
    }

    size_t particleCount = 0;
    for (entt::entity entity : registry.view<ParticleEmitterComponent>()) {
        const auto& emitter = registry.get<ParticleEmitterComponent>(entity);
        if (emitter.particles.empty() || emitter.materialPath.empty()) continue;
        if (particleCount >= m_particles.size()) m_particles.emplace_back();
        RenderParticleEmitter& out = m_particles[particleCount++];
        out.entityId = static_cast<uint32_t>(entity);
        out.materialPath = intern(emitter.materialPath);
        out.colorStart = emitter.colorStart;
        out.colorEnd = emitter.colorEnd;
        out.sizeStart = emitter.sizeStart;
        out.sizeEnd = emitter.sizeEnd;
        out.particles = emitter.particles;
    }
    m_particles.resize(particleCount);
}

size_t RenderScene::estimateMemory()
{
    size_t bytes = m_slots.capacity() * sizeof(RenderObject) + m_freeSlots.capacity() * sizeof(uint32_t) +
                   m_entitySlot.capacity() * sizeof(uint32_t) + m_ordered.capacity() * sizeof(void*) +
                   m_movedLastSync.capacity() * sizeof(uint32_t) + m_transforms.capacity() * sizeof(TransformNode) +
                   m_lights.capacity() * sizeof(RenderLight) + m_environments.capacity() * sizeof(RenderEnvironment) +
                   m_cameras.capacity() * sizeof(RenderCameraEntity) +
                   m_probeVolumes.capacity() * sizeof(RenderProbeVolume) +
                   m_particles.capacity() * sizeof(RenderParticleEmitter) + m_icons.capacity() * sizeof(RenderEditorIcon);
    // Record heap data changes only with records and paths: walk them only then.
    if (m_recordHeapDirty) {
        m_recordHeapBytes = 0;
        for (const RenderObject& object : m_slots) {
            m_recordHeapBytes +=
                object.meshParts.capacity() * sizeof(size_t) + object.materialPaths.capacity() * sizeof(uint32_t);
            if (object.name.capacity() > 15) m_recordHeapBytes += object.name.capacity();
            if (object.material) m_recordHeapBytes += sizeof(MaterialComponent);
            if (object.pose) m_recordHeapBytes += sizeof(RenderPose) + object.pose->bonePalette.capacity() * sizeof(Mat4);
        }
        for (const std::string& path : m_paths) {
            m_recordHeapBytes += sizeof(std::string) + path.capacity() + 2 * sizeof(void*) + sizeof(uint32_t); // map node
        }
        m_recordHeapDirty = false;
    }
    bytes += m_recordHeapBytes;
    for (const RenderParticleEmitter& emitter : m_particles) {
        bytes += emitter.particles.capacity() * sizeof(Particle);
    }
    return bytes;
}

std::string RenderScene::CompareWithFreshExtraction(Scene& scene, const RenderSceneSyncOptions& options) const
{
    RenderScene fresh;
    RenderSceneSyncOptions freshOptions = options;
    freshOptions.materials = nullptr; // the comparison needs no identities, and must not add any to the store
    fresh.Synchronize(scene, freshOptions);
    std::ostringstream out;
    int reported = 0;
    auto report = [&](const std::string& what, uint32_t entityId) {
        if (reported++ < 8) out << what << " (entity " << entityId << "); ";
    };
    if (fresh.m_ordered.size() != m_ordered.size()) {
        out << "object count " << m_ordered.size() << " vs " << fresh.m_ordered.size() << "; ";
        return out.str();
    }
    for (size_t i = 0; i < m_ordered.size(); ++i) {
        const RenderObject& a = *m_ordered[i];
        const RenderObject& b = *fresh.m_ordered[i];
        if (a.entity != b.entity) {
            report("order", a.entityId);
            continue;
        }
        if (a.flags != b.flags) report("flags", a.entityId);
        if (a.name != b.name) report("name", a.entityId);
        if (!SameMat4(a.world, b.world)) report("world", a.entityId);
        if (!SameMat4(a.model, b.model)) report("model", a.entityId);
        if (!SameAabb(a.localBounds, b.localBounds) || !SameAabb(a.worldBounds, b.worldBounds) ||
            a.boundsUnknown != b.boundsUnknown) {
            report("bounds", a.entityId);
        }
        if (a.meshHandle != b.meshHandle || a.meshParts != b.meshParts || a.submeshCount != b.submeshCount ||
            Path(a.meshAsset) != fresh.Path(b.meshAsset)) {
            report("mesh", a.entityId);
        }
        bool materialsMatch = a.materialPaths.size() == b.materialPaths.size() &&
                              static_cast<bool>(a.material) == static_cast<bool>(b.material) &&
                              (!a.material || SameMaterial(*a.material, *b.material));
        for (size_t s = 0; materialsMatch && s < a.materialPaths.size(); ++s) {
            materialsMatch = Path(a.materialPaths[s]) == fresh.Path(b.materialPaths[s]);
        }
        if (!materialsMatch) report("materials", a.entityId);
        const bool posesMatch = static_cast<bool>(a.pose) == static_cast<bool>(b.pose) &&
                                (!a.pose || (a.pose->bonePalette.size() == b.pose->bonePalette.size() &&
                                             SameBits(a.pose->bonePalette.data(), b.pose->bonePalette.data(),
                                                      a.pose->bonePalette.size() * sizeof(Mat4))));
        if (!posesMatch) report("pose", a.entityId);
    }
    if (fresh.m_lights.size() != m_lights.size()) {
        out << "light count " << m_lights.size() << " vs " << fresh.m_lights.size() << "; ";
    } else {
        for (size_t i = 0; i < m_lights.size(); ++i) {
            const RenderLight& a = m_lights[i];
            const RenderLight& b = fresh.m_lights[i];
            if (a.entity != b.entity || !SameVec3(a.position, b.position) || !SameVec3(a.direction, b.direction) ||
                !SameMat4(a.world, b.world)) {
                report("light", a.entityId);
            }
        }
    }
    if (fresh.m_icons.size() != m_icons.size()) {
        out << "icon count " << m_icons.size() << " vs " << fresh.m_icons.size() << "; ";
    } else {
        for (size_t i = 0; i < m_icons.size(); ++i) {
            if (m_icons[i].entityId != fresh.m_icons[i].entityId || m_icons[i].icon != fresh.m_icons[i].icon ||
                !SameVec3(m_icons[i].position, fresh.m_icons[i].position)) {
                report("icon", m_icons[i].entityId);
            }
        }
    }
    if (fresh.m_particles.size() != m_particles.size()) {
        out << "particle emitter count differs; ";
    } else {
        for (size_t i = 0; i < m_particles.size(); ++i) {
            if (m_particles[i].particles.size() != fresh.m_particles[i].particles.size() ||
                !SameVec4(m_particles[i].colorStart, fresh.m_particles[i].colorStart)) {
                report("particles", m_particles[i].entityId);
            }
        }
    }
    return out.str();
}

} // namespace Hephaestus
