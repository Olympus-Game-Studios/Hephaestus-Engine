#include "RenderScene.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace Hephaestus {

namespace {

bool SameBits(const void* a, const void* b, size_t size) { return std::memcmp(a, b, size) == 0; }
bool SameVec3(const Vec3& a, const Vec3& b) { return SameBits(&a, &b, sizeof(Vec3)); }
bool SameVec4(const Vec4& a, const Vec4& b) { return SameBits(&a, &b, sizeof(Vec4)); }
bool SameMat4(const Mat4& a, const Mat4& b) { return SameBits(a.m, b.m, sizeof(a.m)); }
bool SameAabb(const AABB& a, const AABB& b) { return SameVec3(a.min, b.min) && SameVec3(a.max, b.max); }

bool SameParts(const std::vector<size_t>& parts, const RenderMesh& mesh)
{
    if (!mesh.meshPartHandles.empty()) {
        return parts == mesh.meshPartHandles;
    }
    if (mesh.HasValidMesh()) {
        return parts.size() == 1 && parts[0] == mesh.meshHandle;
    }
    return parts.empty();
}

uint32_t MeshFlags(const RenderMesh& mesh)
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
    set(!mesh.renderTarget.empty(), kRenderToTarget);
    return flags;
}

uint32_t InputFlags(const RenderObjectInput& input) { return MeshFlags(*input.mesh) | (input.hostFlags & kRenderHostFlags); }

bool SamePalette(const std::vector<Mat4>& palette, std::span<const Mat4> given)
{
    return palette.size() == given.size() && SameBits(palette.data(), given.data(), given.size_bytes());
}

} // namespace

bool RenderScene::FullScan()
{
    static const bool full = [] {
        const char* value = std::getenv("HEPHAESTUS_RENDER_SCENE_FULL_SCAN");
        return value && *value && *value != '0';
    }();
    return full;
}

const RenderObject* RenderScene::Find(RenderObjectId id) const
{
    if (id.index >= m_slots.size()) return nullptr;
    const RenderObject& object = m_slots[id.index];
    return object.id == id ? &object : nullptr;
}

const RenderObject* RenderScene::FindByHostId(RenderId id) const
{
    const uint32_t slot = findSlot(id);
    return slot != kNoSlot && m_slots[slot].entityId == id ? &m_slots[slot] : nullptr;
}

uint32_t RenderScene::findSlot(RenderId id) const
{
    const auto found = m_hostSlots.find(id);
    return found != m_hostSlots.end() ? found->second : kNoSlot;
}

void RenderScene::bindSlot(RenderId id, uint32_t slot)
{
    if (slot == kNoSlot) {
        m_hostSlots.erase(id);
    } else {
        m_hostSlots[id] = slot;
    }
}

const RenderEnvironment* RenderScene::Environment() const
{
    for (const RenderEnvironmentRecord& env : m_details.environments) {
        if (env.namedEnvironment) return &env.environment;
    }
    return FirstEnvironment();
}

const RenderEnvironment* RenderScene::FirstEnvironment() const
{
    return m_details.environments.empty() ? nullptr : &m_details.environments.front().environment;
}

uint32_t RenderScene::Intern(const std::string& path)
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

bool RenderScene::syncMaterial(RenderObject& object, const RenderMaterial* material)
{
    if (!material) {
        if (!object.material) return false;
        if (m_materialStore) m_materialStore->Destroy(object.materialId);
        object.materialId = {};
        object.material.reset();
        return true;
    }
    if (!object.material) {
        object.material = std::make_unique<RenderMaterial>(*material); // identity on request (RequestMaterialId)
        return true;
    }
    if (*object.material == *material) return false;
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
    m_stats.totalDestroyed += m_liveObjects;
    // Release capacity too: a reset is a scene switch or unload, and the next scene may be far smaller.
    const auto release = [](auto& items) { std::decay_t<decltype(items)>().swap(items); };
    release(m_slots);
    release(m_freeSlots);
    release(m_hostSlots);
    release(m_writeOrder);
    release(m_written);
    release(m_ordered);
    release(m_movedLastSync);
    release(m_createdLastSync);
    release(m_changed);
    release(m_destroyed);
    m_liveObjects = 0;
    m_recordHeapBytes = 0;
    m_recordHeapDirty = true;
    m_spatial.Clear();
    m_meshBoundsSource = nullptr;
    m_meshBoundsRevision = 0;
    m_paths.assign(1, std::string());
    m_pathIds.clear();
    m_details = {};
    m_sceneName.clear();
    m_sourceIdentity = 0;
    m_sourceGeneration = 0;
    m_fullRebuild = true;
    m_stats.objects = 0;
    m_stats.lights = 0;
    m_stats.transformsTracked = 0;
    m_stats.memoryBytes = 0;
}

void RenderScene::Begin(uint64_t identity, uint64_t generation, const std::string& name,
                        const RenderSceneSyncOptions& options)
{
    m_syncStart = std::chrono::steady_clock::now();
    if (m_sourceIdentity != identity || m_sourceGeneration != generation) {
        Reset();
        m_sourceIdentity = identity;
        m_sourceGeneration = generation;
    }
    ++m_syncSerial;
    if (m_sceneName != name) m_sceneName = name;
    m_stats.fullRebuild = m_fullRebuild;
    m_fullRebuild = false;
    m_stats.created = m_stats.destroyed = m_stats.transformChanged = m_stats.contentChanged = 0;
    m_stats.posesChanged = m_stats.worldMatricesEvaluated = 0;
    m_stats.entitiesVisited = 0;
    m_stats.removalScan = false;
    m_changed.clear();
    m_destroyed.clear();
    m_pathsBefore = m_paths.size();

    // New geometry behind any handle (upload, hot reload, release) can change bounds without a record change.
    const uint64_t revision = options.meshBounds ? options.meshBounds->MeshBoundsRevision() : 0;
    m_boundsStale = options.meshBounds != m_meshBoundsSource || revision != m_meshBoundsRevision;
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
    // Last sync's motion is over: previous catches up with current before anything moves again, whatever else about
    // the object changes in this sync. An object that moves now takes its previous world from here in applyObject.
    for (uint32_t slot : m_movedLastSync) {
        if (m_slots[slot].id) m_slots[slot].previousWorld = m_slots[slot].world;
    }
    m_movedLastSync.clear();
    for (const RenderObjectId& id : m_createdLastSync) {
        if (Find(id)) m_slots[id.index].historyValid = true;
    }
    m_createdLastSync.clear();
    m_spatial.BeginSync();
}

RenderObjectId RenderScene::Upsert(const RenderObjectInput& input)
{
    const uint32_t known = findSlot(input.id);
    const uint32_t slot = applyObject(known, input, false);
    if (known == kNoSlot) m_writeOrder.push_back(m_slots[slot].id);
    if (slot >= m_written.size()) m_written.resize(m_slots.size());
    if (m_written[slot] != m_syncSerial) ++m_stats.entitiesVisited;
    m_written[slot] = m_syncSerial;
    return m_slots[slot].id;
}

bool RenderScene::Remove(RenderId id)
{
    const uint32_t slot = findSlot(id);
    if (slot == kNoSlot) return false;
    destroyObject(slot);
    return true;
}

void RenderScene::RemoveMissing()
{
    if (m_stats.entitiesVisited == m_liveObjects) return; // every record was upserted
    m_stats.removalScan = true;
    for (uint32_t slot = 0; slot < m_slots.size(); ++slot) {
        if (m_slots[slot].id && m_written[slot] != m_syncSerial) destroyObject(slot);
    }
}

void RenderScene::End()
{
    if (m_boundsStale) {
        for (uint32_t slot = 0; slot < m_slots.size(); ++slot) {
            if (m_slots[slot].id && m_written[slot] != m_syncSerial) updateBounds(m_slots[slot], {}, false, false);
        }
    }
    if (m_stats.created || m_stats.destroyed) {
        std::erase_if(m_writeOrder, [this](const RenderObjectId& id) { return !Find(id); });
        m_ordered.clear();
        for (const RenderObjectId& id : m_writeOrder) m_ordered.push_back(&m_slots[id.index]);
    }
    finish();
}

void RenderScene::finish()
{
    m_spatial.EndSync(m_syncSerial);
    m_stats.syncs = m_syncSerial;
    m_stats.objects = m_liveObjects;
    m_stats.lights = static_cast<uint32_t>(m_details.lights.size());
    m_stats.tracedLights = m_stats.areaLights = 0;
    for (const RenderLightRecord& light : m_details.lights) {
        m_stats.tracedLights += light.light.rayTracedShadows ? 1 : 0;
        m_stats.areaLights += light.light.type == LightType::Area ? 1 : 0;
    }
    m_stats.recordsUpdated = static_cast<uint32_t>(m_changed.size());
    if (m_stats.created || m_stats.destroyed || m_stats.contentChanged || m_stats.posesChanged ||
        m_paths.size() != m_pathsBefore || FullScan()) {
        m_recordHeapDirty = true;
    }
    m_stats.memoryBytes = estimateMemory();
    m_stats.syncMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - m_syncStart).count();
    if (m_stats.fullRebuild) {
        m_stats.lastFullRebuildMs = m_stats.syncMs;
        m_stats.lastFullRebuildObjects = m_stats.objects;
    }
}

void RenderScene::destroyObject(uint32_t slot)
{
    RenderObject& object = m_slots[slot];
    if (findSlot(object.entityId) == slot) bindSlot(object.entityId, kNoSlot);
    if (m_materialStore) m_materialStore->Destroy(object.materialId);
    m_destroyed.push_back(object.id);
    object = RenderObject{};
    --m_liveObjects;
    m_spatial.Remove(slot);
    m_freeSlots.push_back(slot);
    ++m_stats.destroyed;
    ++m_stats.totalDestroyed;
}

void RenderScene::computeBounds(RenderObject& object, std::span<const Mat4> joints, AABB& bounds, bool& unknown) const
{
    if (!m_meshBoundsSource || !object.Has(kRenderHasMesh)) {
        // Authored bounds: not trusted for culling (stale after re-import, default for handles set without bounds).
        bounds = TransformAabb(object.localBounds, object.model);
        for (const Mat4& joint : joints) {
            ExpandAabb(bounds, Mat4::TransformPoint(object.model, Vec3(joint.m[12], joint.m[13], joint.m[14])));
        }
        unknown = true;
        return;
    }
    AABB local = EmptyAabb();
    unknown = false;
    for (size_t handle : object.meshParts) {
        RenderMeshBounds mesh;
        if (!m_meshBoundsSource->MeshBounds(handle, mesh)) continue; // nothing is drawn for this handle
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

void RenderScene::updateBounds(RenderObject& object, std::span<const Mat4> joints, bool created, bool recordChanged)
{
    AABB bounds;
    bool unknown = true;
    computeBounds(object, joints, bounds, unknown);
    const bool boundsChanged = !SameAabb(bounds, object.worldBounds) || unknown != object.boundsUnknown;
    object.worldBounds = bounds;
    object.boundsUnknown = unknown;
    if (recordChanged || boundsChanged) {
        object.changedSync = m_syncSerial;
        m_changed.push_back(object.id);
    }
    if (created || boundsChanged) {
        m_spatial.Upsert(object.id.index, object.id.generation, bounds, unknown, m_syncSerial);
    }
}

bool RenderScene::contentMatches(const RenderObjectInput& input, const RenderObject& object) const
{
    const RenderMesh& mesh = *input.mesh;
    const uint32_t flags = InputFlags(input);
    if (object.flags != flags || object.meshHandle != mesh.meshHandle || object.submeshCount != mesh.submeshCount ||
        !SameAabb(object.localBounds, mesh.localBounds) || !SameParts(object.meshParts, mesh) ||
        Path(object.meshAsset) != mesh.meshAssetPath ||
        ((flags & kRenderToTarget) && Path(object.renderTarget) != mesh.renderTarget) ||
        object.materialPaths.size() != mesh.appliedMaterialPaths.size()) {
        return false;
    }
    for (size_t i = 0; i < object.materialPaths.size(); ++i) {
        if (Path(object.materialPaths[i]) != mesh.appliedMaterialPaths[i]) return false;
    }
    if (static_cast<bool>(input.material) != static_cast<bool>(object.material) ||
        (input.material && *input.material != *object.material)) {
        return false;
    }
    return object.pose ? SamePalette(object.pose->bonePalette, input.bonePalette) : input.bonePalette.empty();
}

uint32_t RenderScene::applyObject(uint32_t slot, const RenderObjectInput& input, bool contentSame)
{
    const RenderMesh& mesh = *input.mesh;
    const bool created = slot == kNoSlot;
    if (created) {
        if (!m_freeSlots.empty()) {
            slot = m_freeSlots.back();
            m_freeSlots.pop_back();
        } else {
            slot = static_cast<uint32_t>(m_slots.size());
            m_slots.emplace_back();
        }
        bindSlot(input.id, slot);
        RenderObject& fresh = m_slots[slot];
        fresh.id = RenderObjectId{slot, ++m_generationCounter};
        fresh.entityId = input.id;
        m_createdLastSync.push_back(fresh.id);
        ++m_liveObjects;
        ++m_stats.created;
        ++m_stats.totalCreated;
    }
    RenderObject& object = m_slots[slot]; // unchanged records are only read below

    // Content: flags, mesh, materials, bounds.
    const uint32_t flags = contentSame ? object.flags : InputFlags(input);
    bool contentChanged = !contentSame && (created || object.flags != flags || object.meshHandle != mesh.meshHandle ||
                          object.submeshCount != mesh.submeshCount || !SameAabb(object.localBounds, mesh.localBounds) ||
                          !SameParts(object.meshParts, mesh) || Path(object.meshAsset) != mesh.meshAssetPath ||
                          Path(object.renderTarget) != mesh.renderTarget ||
                          object.materialPaths.size() != mesh.appliedMaterialPaths.size());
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
        object.meshAsset = Intern(mesh.meshAssetPath);
        object.renderTarget = Intern(mesh.renderTarget);
        object.materialPaths.resize(mesh.appliedMaterialPaths.size());
        for (size_t i = 0; i < mesh.appliedMaterialPaths.size(); ++i) {
            object.materialPaths[i] = Intern(mesh.appliedMaterialPaths[i]);
        }
    }
    if (!contentSame) contentChanged |= syncMaterial(object, input.material);

    // Deformation input: the bone palette.
    bool poseChanged = false;
    if (contentSame) {
        // the pose matched too
    } else if (!input.bonePalette.empty()) {
        if (!object.pose) {
            object.pose = std::make_unique<RenderPose>();
        }
        if (!SamePalette(object.pose->bonePalette, input.bonePalette)) {
            object.pose->bonePalette.assign(input.bonePalette.begin(), input.bonePalette.end());
            object.pose->version = ++m_poseVersion;
            poseChanged = true;
        }
    } else if (object.pose) {
        object.pose.reset();
        poseChanged = true;
    }

    const bool worldChanged = created || (input.worldVersion ? input.worldVersion != object.worldVersion
                                                             : !SameMat4(*input.world, object.world));
    if (worldChanged) object.worldVersion = input.worldVersion;
    const Mat4& model = input.model ? *input.model : *input.world;
    const bool modelChanged = created || ((worldChanged || !contentSame) && !SameMat4(model, object.model));
    if (worldChanged || modelChanged) {
        object.previousWorld = created ? *input.world : object.world;
        object.world = *input.world;
        object.model = model;
        m_movedLastSync.push_back(slot);
        ++m_stats.transformChanged;
    }
    const bool recordChanged = worldChanged || modelChanged || contentChanged || poseChanged;
    if (recordChanged || m_boundsStale) updateBounds(object, input.joints, created, recordChanged);
    if (contentChanged) object.contentSync = ++m_contentStamp;
    if (contentChanged && !created) ++m_stats.contentChanged;
    if (poseChanged) ++m_stats.posesChanged;
    return slot;
}

size_t RenderScene::estimateMemory()
{
    size_t bytes = fillerMemory() + m_slots.capacity() * sizeof(RenderObject) + m_freeSlots.capacity() * sizeof(uint32_t) +
                   m_ordered.capacity() * sizeof(void*) + m_movedLastSync.capacity() * sizeof(uint32_t) +
                   m_hostSlots.size() * 4 * sizeof(void*) + m_writeOrder.capacity() * sizeof(RenderObjectId) +
                   m_written.capacity() * sizeof(uint64_t) +
                   m_details.lights.capacity() * sizeof(RenderLightRecord) +
                   m_details.environments.capacity() * sizeof(RenderEnvironmentRecord) +
                   m_details.cameras.capacity() * sizeof(RenderCameraRecord) +
                   m_details.probeVolumes.capacity() * sizeof(RenderProbeVolumeRecord) +
                   m_details.particleEmitters.capacity() * sizeof(RenderParticleEmitter) +
                   m_details.editorIcons.capacity() * sizeof(RenderEditorIcon);
    // Record heap data changes only with records and paths: walk them only then.
    if (m_recordHeapDirty) {
        m_recordHeapBytes = 0;
        for (const RenderObject& object : m_slots) {
            m_recordHeapBytes +=
                object.meshParts.capacity() * sizeof(size_t) + object.materialPaths.capacity() * sizeof(uint32_t);
            if (object.material) m_recordHeapBytes += sizeof(RenderMaterial);
            if (object.pose) m_recordHeapBytes += sizeof(RenderPose) + object.pose->bonePalette.capacity() * sizeof(Mat4);
        }
        for (const std::string& path : m_paths) {
            m_recordHeapBytes += sizeof(std::string) + path.capacity() + 2 * sizeof(void*) + sizeof(uint32_t); // map node
        }
        m_recordHeapDirty = false;
    }
    bytes += m_recordHeapBytes;
    for (const RenderParticleEmitter& emitter : m_details.particleEmitters) {
        bytes += emitter.particles.capacity() * sizeof(Particle);
    }
    return bytes;
}

std::string RenderScene::DescribeDifferences(const RenderScene& other) const
{
    std::ostringstream out;
    int reported = 0;
    auto report = [&](const std::string& what, uint32_t entityId) {
        if (reported++ < 8) out << what << " (entity " << entityId << "); ";
    };
    if (other.m_ordered.size() != m_ordered.size()) {
        out << "object count " << m_ordered.size() << " vs " << other.m_ordered.size() << "; ";
        return out.str();
    }
    for (size_t i = 0; i < m_ordered.size(); ++i) {
        const RenderObject& a = *m_ordered[i];
        const RenderObject& b = *other.m_ordered[i];
        if (a.entityId != b.entityId) {
            report("order", a.entityId);
            continue;
        }
        if (a.flags != b.flags) report("flags", a.entityId);
        if (!SameMat4(a.world, b.world)) report("world", a.entityId);
        if (!SameMat4(a.model, b.model)) report("model", a.entityId);
        if (!SameAabb(a.localBounds, b.localBounds) || !SameAabb(a.worldBounds, b.worldBounds) ||
            a.boundsUnknown != b.boundsUnknown) {
            report("bounds", a.entityId);
        }
        if (a.meshHandle != b.meshHandle || a.meshParts != b.meshParts || a.submeshCount != b.submeshCount ||
            Path(a.meshAsset) != other.Path(b.meshAsset) || Path(a.renderTarget) != other.Path(b.renderTarget)) {
            report("mesh", a.entityId);
        }
        bool materialsMatch = a.materialPaths.size() == b.materialPaths.size() &&
                              static_cast<bool>(a.material) == static_cast<bool>(b.material) &&
                              (!a.material || *a.material == *b.material);
        for (size_t s = 0; materialsMatch && s < a.materialPaths.size(); ++s) {
            materialsMatch = Path(a.materialPaths[s]) == other.Path(b.materialPaths[s]);
        }
        if (!materialsMatch) report("materials", a.entityId);
        const bool posesMatch = static_cast<bool>(a.pose) == static_cast<bool>(b.pose) &&
                                (!a.pose || (a.pose->bonePalette.size() == b.pose->bonePalette.size() &&
                                             SameBits(a.pose->bonePalette.data(), b.pose->bonePalette.data(),
                                                      a.pose->bonePalette.size() * sizeof(Mat4))));
        if (!posesMatch) report("pose", a.entityId);
    }
    if (other.m_details.lights.size() != m_details.lights.size()) {
        out << "light count " << m_details.lights.size() << " vs " << other.m_details.lights.size() << "; ";
    } else {
        for (size_t i = 0; i < m_details.lights.size(); ++i) {
            const RenderLightRecord& a = m_details.lights[i];
            const RenderLightRecord& b = other.m_details.lights[i];
            if (a.entityId != b.entityId || !SameVec3(a.position, b.position) || !SameVec3(a.direction, b.direction) ||
                !SameMat4(a.world, b.world)) {
                report("light", a.entityId);
            }
        }
    }
    if (other.m_details.editorIcons.size() != m_details.editorIcons.size()) {
        out << "icon count " << m_details.editorIcons.size() << " vs " << other.m_details.editorIcons.size() << "; ";
    } else {
        for (size_t i = 0; i < m_details.editorIcons.size(); ++i) {
            if (m_details.editorIcons[i].entityId != other.m_details.editorIcons[i].entityId || m_details.editorIcons[i].icon != other.m_details.editorIcons[i].icon ||
                !SameVec3(m_details.editorIcons[i].position, other.m_details.editorIcons[i].position)) {
                report("icon", m_details.editorIcons[i].entityId);
            }
        }
    }
    if (other.m_details.particleEmitters.size() != m_details.particleEmitters.size()) {
        out << "particle emitter count differs; ";
    } else {
        for (size_t i = 0; i < m_details.particleEmitters.size(); ++i) {
            if (m_details.particleEmitters[i].particles.size() != other.m_details.particleEmitters[i].particles.size() ||
                !SameVec4(m_details.particleEmitters[i].colorStart, other.m_details.particleEmitters[i].colorStart)) {
                report("particles", m_details.particleEmitters[i].entityId);
            }
        }
    }
    return out.str();
}

} // namespace Hephaestus
