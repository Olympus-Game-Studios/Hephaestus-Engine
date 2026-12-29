#include "SceneSync.h"

#include "ActiveCameraSync.h"
#include "EditorIcons.h"
#include "Entity.h"
#include "Scene.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <thread>

namespace Hephaestus {

namespace {

constexpr int kMaxHierarchyDepth = 1024;

bool SameVec3(const Vec3& a, const Vec3& b) { return std::memcmp(&a, &b, sizeof(Vec3)) == 0; }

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

Vec3 LightAxis(const TransformComponent& transform, const Vec3& local)
{
    Mat4 rotation = Mat4::RotationZ(transform.rotation.z);
    rotation = Mat4::Multiply(Mat4::RotationY(transform.rotation.y), rotation);
    rotation = Mat4::Multiply(Mat4::RotationX(transform.rotation.x), rotation);
    return vnorm(Mat4::TransformDirection(rotation, local));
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

uint32_t HostFlags(const entt::registry& registry, entt::entity entity)
{
    uint32_t flags = 0;
    if (registry.all_of<CharacterComponent>(entity)) flags |= kRenderCharacter;
    if (registry.all_of<CharacterControllerComponent>(entity)) flags |= kRenderCharacterController;
    const auto* body = registry.try_get<RigidBodyComponent>(entity);
    if (body && !body->IsStatic()) flags |= kRenderDynamicBody;
    return flags;
}

// What the registry says about an entity's mesh, without its transform.
RenderObjectInput ReadObject(const entt::registry& registry, entt::entity entity, const MeshRendererComponent& mesh)
{
    RenderObjectInput input;
    input.id = static_cast<RenderId>(entity);
    input.mesh = &mesh;
    input.material = registry.try_get<MaterialComponent>(entity);
    input.hostFlags = HostFlags(registry, entity);
    if (input.hostFlags & kRenderCharacter) {
        const CharacterComponent& character = registry.get<CharacterComponent>(entity);
        if (character.runtimeReady) {
            input.bonePalette = character.bonePalette;
            input.joints = character.worldPose;
        }
    }
    return input;
}

RenderLens LensOf(const CameraComponent& camera)
{
    return {camera.depthOfField, camera.motionBlur,    camera.focalLengthMm, camera.focusDistance,
            camera.sensorHeightMm, camera.aperture, camera.shutterAngle};
}

} // namespace

void SceneSync::Reset()
{
    RenderScene::Reset();
    std::vector<uint32_t>().swap(m_entitySlot);
    std::vector<TransformNode>().swap(m_transforms);
    m_liveNodes = 0;
    m_source = nullptr;
}

void SceneSync::Synchronize(Scene& scene, const RenderSceneSyncOptions& options)
{
    if (m_source != &scene) Reset();
    Begin(scene.GetIdentity(), scene.GetRuntimeGeneration(), scene.GetName(), options);
    m_source = &scene;
    syncTransforms(scene);
    syncObjects(scene);
    syncDetails(scene, options);
    finish();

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

uint32_t SceneSync::findSlot(RenderId id) const
{
    const auto entity = static_cast<entt::entity>(id);
    const auto index = static_cast<size_t>(entt::to_entity(entity));
    if (entity == entt::null || index >= m_entitySlot.size()) return kNoSlot;
    return m_entitySlot[index];
}

void SceneSync::bindSlot(RenderId id, uint32_t slot)
{
    const auto index = static_cast<size_t>(entt::to_entity(static_cast<entt::entity>(id)));
    if (index >= m_entitySlot.size()) m_entitySlot.resize(index + 1, kNoSlot);
    m_entitySlot[index] = slot;
}

size_t SceneSync::fillerMemory() const
{
    return m_entitySlot.capacity() * sizeof(uint32_t) + m_transforms.capacity() * sizeof(TransformNode);
}

void SceneSync::syncTransforms(Scene& scene)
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
}

RenderId SceneSync::ParentOf(RenderId id) const
{
    const auto entity = static_cast<entt::entity>(id);
    const auto index = static_cast<size_t>(entt::to_entity(entity));
    return index < m_transforms.size() && m_transforms[index].entity == entity
               ? static_cast<RenderId>(m_transforms[index].parent)
               : kNoRenderId;
}

const SceneSync::TransformNode* SceneSync::resolveWorld(uint32_t index, int depth)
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

void SceneSync::syncObjects(Scene& scene)
{
    auto& registry = scene.GetRegistry();
    auto view = registry.view<TransformComponent, MeshRendererComponent>();
    m_scratchEntities.assign(view.begin(), view.end());
    const auto visited = static_cast<uint32_t>(m_scratchEntities.size());
    m_scratchState.resize(visited);
    m_scratchSlots.resize(visited);
    // Classify on worker threads, reading only. kContentSame records match their entity in everything applyObject
    // compares except the transform; kClean ones also kept their world; kCheckWorld ones have a parent, whose world is
    // resolved in order below. Everything else (new, changed, unsure) takes the full path, which compares and applies.
    enum : uint8_t { kClean, kCheckWorld, kContentSame, kFullPath };
    const bool full = FullScan() || m_boundsStale;
    const entt::registry& reader = registry; // const access never creates pools, so workers can share it
    ParallelFor(visited, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const entt::entity entity = m_scratchEntities[i];
            const auto entityIndex = static_cast<size_t>(entt::to_entity(entity));
            const uint32_t slot = entityIndex < m_entitySlot.size() ? m_entitySlot[entityIndex] : kNoSlot;
            m_scratchSlots[i] = slot;
            m_scratchState[i] = kFullPath;
            if (full || slot == kNoSlot) continue;
            const RenderObject& object = m_slots[slot];
            const MeshRendererComponent& mesh = reader.get<MeshRendererComponent>(entity);
            if (object.entityId != static_cast<RenderId>(entity) || mesh.runtimeGenerated ||
                !contentMatches(ReadObject(reader, entity, mesh), object)) {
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

    std::vector<uint32_t> order;
    order.reserve(m_ordered.size());
    for (uint32_t i = 0; i < visited; ++i) {
        const entt::entity entity = m_scratchEntities[i];
        const auto entityIndex = static_cast<uint32_t>(entt::to_entity(entity));
        uint8_t state = m_scratchState[i];
        if (state == kCheckWorld) {
            const uint64_t version = resolveWorld(entityIndex, 0)->worldVersion;
            state = version == m_slots[m_scratchSlots[i]].worldVersion ? kClean : kContentSame;
        }
        if (state == kClean) {
            order.push_back(m_scratchSlots[i]);
            continue;
        }
        const MeshRendererComponent& mesh = view.get<MeshRendererComponent>(entity);
        uint32_t slot = findSlot(static_cast<RenderId>(entity));
        if (slot != kNoSlot && m_slots[slot].entityId != static_cast<RenderId>(entity)) {
            destroyObject(slot); // the ECS slot was reused by a new entity: never inherit its record
            slot = kNoSlot;
        }
        RenderObjectInput input = ReadObject(registry, entity, mesh);
        const TransformNode* node = resolveWorld(entityIndex, 0);
        input.world = &node->world;
        input.worldVersion = node->worldVersion;
        // Runtime-generated character meshes sit with their feet on the entity origin, using the current pose because
        // bind-pose bounds miss planted feet.
        Mat4 lifted;
        if (mesh.runtimeGenerated) {
            float minY = mesh.localBounds.min.y;
            for (const Mat4& pose : input.joints) minY = std::min(minY, pose.m[13]);
            if (minY < -1.0e-3f) {
                lifted = Mat4::Multiply(node->world, Mat4::Translation(Vec3(0.0f, -minY, 0.0f)));
                input.model = &lifted;
            }
        }
        order.push_back(applyObject(slot, input, state == kContentSame));
    }

    // Each visit matched one live record, so more live records than visits means some entity left the view.
    if (m_liveObjects != visited || FullScan()) {
        m_stats.removalScan = true;
        for (uint32_t slot = 0; slot < m_slots.size(); ++slot) {
            const auto entity = static_cast<entt::entity>(m_slots[slot].entityId);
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

void SceneSync::syncDetails(Scene& scene, const RenderSceneSyncOptions& options)
{
    auto& registry = scene.GetRegistry();

    m_details.editorIcons.clear();
    if (options.editorData) {
        for (entt::entity entity : registry.view<TransformComponent>()) {
            const std::optional<EditorIcon> icon = EditorIconFor(registry, entity);
            if (!icon) continue;
            RenderEditorIcon& out = m_details.editorIcons.emplace_back();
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

    m_details.lights.clear();
    for (entt::entity entity : registry.view<LightComponent>()) {
        RenderLightRecord& out = m_details.lights.emplace_back();
        out.entityId = static_cast<RenderId>(entity);
        out.light = registry.get<LightComponent>(entity);
        if (const auto* transform = registry.try_get<TransformComponent>(entity)) {
            out.hasTransform = true;
            out.position = transform->position;
            if (out.light.type != LightType::Point) out.direction = LightAxis(*transform, Vec3(0, 0, -1));
            if (out.light.type == LightType::Area) out.right = LightAxis(*transform, Vec3(1, 0, 0));
            out.world = resolveWorld(static_cast<uint32_t>(entt::to_entity(entity)), 0)->world;
        } else {
            out.world = Mat4::Identity();
        }
    }

    m_details.environments.clear();
    for (entt::entity entity : registry.view<EnvironmentComponent>()) {
        const auto* tag = registry.try_get<TagComponent>(entity);
        m_details.environments.push_back({static_cast<RenderId>(entity), tag && tag->tag == "Environment",
                                          registry.get<EnvironmentComponent>(entity)});
    }

    m_details.cameras.clear();
    auto cameraView = registry.view<TransformComponent, CameraComponent>();
    for (entt::entity entity : cameraView) {
        const CameraComponent& camera = cameraView.get<CameraComponent>(entity);
        RenderCameraRecord& out = m_details.cameras.emplace_back();
        out.entityId = static_cast<RenderId>(entity);
        out.lens = LensOf(camera);
        if (!options.editorData || !camera.showEditorMesh) continue;
        // Older cameras carry Camera.glb as their own MeshRenderer and draw it themselves.
        const auto* own = registry.try_get<MeshRendererComponent>(entity);
        ActiveCameraView view;
        if ((own && own->meshAssetPath == kEditorCameraMeshKey) || !TryMakeCameraView(scene, Entity(entity, &scene), view)) {
            continue;
        }
        out.editorMesh = true;
        out.editorMeshModel =
            Mat4::Multiply(MakeCameraViewFrame(view.position, view.yawRadians, view.pitchRadians, view.rollRadians),
                           Mat4::Scale(Vec3(kEditorCameraMeshScale, kEditorCameraMeshScale, kEditorCameraMeshScale)));
    }
    m_details.viewCamera.reset();
    if (const std::optional<ActiveCameraView> active = TryReadActiveCameraView(scene)) {
        FrameViewCamera& out = m_details.viewCamera.emplace();
        out.id = static_cast<RenderId>(active->entity);
        out.position = active->position;
        out.world = scene.GetWorldTransform(Entity(active->entity, &scene));
        out.fovDegrees = active->fovDegrees;
        out.viewModelFovDegrees = active->viewModelFovDegrees;
        if (const auto* camera = registry.try_get<CameraComponent>(active->entity)) out.lens = LensOf(*camera);
    }
    m_details.cinematicView = m_details.viewCamera && GetCinematicCamera(scene);

    m_details.probeVolumes.clear();
    for (entt::entity entity : registry.view<ProbeVolumeComponent>()) {
        m_details.probeVolumes.push_back({static_cast<RenderId>(entity), registry.get<ProbeVolumeComponent>(entity),
                                          scene.GetWorldTransform(Entity(entity, &scene))});
    }

    size_t particleCount = 0;
    for (entt::entity entity : registry.view<ParticleEmitterComponent>()) {
        const auto& emitter = registry.get<ParticleEmitterComponent>(entity);
        if (emitter.particles.empty() || emitter.materialPath.empty()) continue;
        if (particleCount >= m_details.particleEmitters.size()) m_details.particleEmitters.emplace_back();
        RenderParticleEmitter& out = m_details.particleEmitters[particleCount++];
        out.entityId = static_cast<RenderId>(entity);
        out.materialPath = Intern(emitter.materialPath);
        out.colorStart = emitter.colorStart;
        out.colorEnd = emitter.colorEnd;
        out.sizeStart = emitter.sizeStart;
        out.sizeEnd = emitter.sizeEnd;
        out.particles = emitter.particles;
    }
    m_details.particleEmitters.resize(particleCount);
}

std::string SceneSync::CompareWithFreshExtraction(Scene& scene, const RenderSceneSyncOptions& options) const
{
    SceneSync fresh;
    RenderSceneSyncOptions freshOptions = options;
    freshOptions.materials = nullptr; // the comparison needs no identities, and must not add any to the store
    fresh.Synchronize(scene, freshOptions);
    return DescribeDifferences(fresh);
}

} // namespace Hephaestus
