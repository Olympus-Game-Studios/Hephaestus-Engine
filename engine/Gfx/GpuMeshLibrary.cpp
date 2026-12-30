#include "GpuMeshLibrary.h"

#include "RenderProfiling.h"
#include "VulkanDevice.h"
#include "VulkanTexture.h"
#include "../Assets/MeshLod.h"
#include "../Assets/MeshSettings.h"
#include "../Assets/ModelImporter.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>

namespace Hephaestus {

namespace {

// generic_string() makes builtin:/cube of builtin://cube on Linux, and built-in meshes are found by their name.
std::string SourceKey(const std::filesystem::path& path)
{
    std::string key = path.string();
    return key.rfind("builtin://", 0) == 0 ? key : path.generic_string();
}

// Merges vertices that are the same in every bit. Importers write one per triangle corner, several times what a mesh
// needs; every pass and ray-traced pose then shades and stores the copies. Triangles keep their order.
template <typename Vertex>
void WeldVertices(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices)
{
    std::vector<uint32_t> remap(vertices.size());
    const size_t unique = meshopt_generateVertexRemap(remap.data(), indices.data(), indices.size(), vertices.data(),
                                                      vertices.size(), sizeof(Vertex));
    if (unique == vertices.size()) return;
    std::vector<Vertex> kept(unique);
    meshopt_remapVertexBuffer(kept.data(), vertices.data(), vertices.size(), sizeof(Vertex), remap.data());
    meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
    vertices = std::move(kept);
}

// `indices` starts with the mesh's own, which `data` keeps; its levels' follow.
void Weld(MeshData& data, std::vector<uint32_t>& indices)
{
    const size_t own = data.indices.size();
    WeldVertices(data.vertices, indices);
    data.indices.assign(indices.begin(), indices.begin() + own);
}

// Culling relies on it, whoever built the MeshData.
AABB VertexBounds(const std::vector<Vertex>& vertices)
{
    AABB box = EmptyAabb();
    for (const Vertex& v : vertices) ExpandAabb(box, Vec3(v.pos[0], v.pos[1], v.pos[2]));
    return box;
}

void LogLevels(const std::string& name, size_t indexCount, const std::vector<MeshLodLevel>& lods, bool cached,
               std::chrono::steady_clock::time_point start)
{
    if (lods.empty()) return;
    std::cout << "[MeshLod] " << name << ": " << indexCount / 3 << " triangles, levels";
    for (const MeshLodLevel& lod : lods) std::cout << ' ' << lod.indexCount / 3;
    std::cout << (cached ? " (cached, " : " (built, ")
              << std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count() << " ms)\n";
}

} // namespace

void GpuMeshLibrary::Init(VulkanDevice* device, bool keepCpuCopies, Hooks hooks, BackgroundJobs& jobs)
{
    m_jobs = &jobs;
    m_device = device;
    m_keepCpuCopies = keepCpuCopies;
    m_hooks = std::move(hooks);
}

void GpuMeshLibrary::Shutdown()
{
    cancelPreparations();
    m_loaded.clear();
    if (m_device) {
        for (MeshGPU& mesh : m_meshes) {
            mesh.Destroy(m_device->allocator);
        }
        for (auto& retired : m_retired) {
            retired.second.mesh.Destroy(m_device->allocator);
        }
    }
    m_meshes.clear();
    ++m_boundsRevision;
    m_lookup.clear();
    m_retired.clear();
    m_freeDynamicSlots.clear();
    m_hooks = {};
    m_device = nullptr;
}

void GpuMeshLibrary::copyCpuTriangles(MeshGPU& mesh, const MeshData& data) const
{
    if (!m_keepCpuCopies) {
        return;
    }
    mesh.cpuPositions.reserve(data.vertices.size());
    for (const Vertex& v : data.vertices) {
        mesh.cpuPositions.emplace_back(v.pos[0], v.pos[1], v.pos[2]);
    }
    mesh.cpuIndices = data.indices;
}

size_t GpuMeshLibrary::AddMesh(MeshGPU mesh)
{
    ++m_boundsRevision;
    m_meshes.push_back(std::move(mesh));
    const size_t handle = m_meshes.size() - 1;
    if (m_hooks.added) {
        m_hooks.added(m_meshes[handle]);
    }
    if (!m_meshes[handle].sourceKey.empty()) {
        m_lookup[m_meshes[handle].sourceKey] = handle;
    }
    return handle;
}

size_t GpuMeshLibrary::AddStaticMesh(const std::string& name, const MeshData& data,
                                     const std::filesystem::path& sourcePath, bool imported)
{
    ScopedRenderCost uploadCost(Costs().meshUploads);
    if (!m_device || data.vertices.empty() || data.indices.empty()) {
        return RenderMesh::InvalidMesh;
    }

    const std::filesystem::path model = modelPath(sourcePath);
    if (m_makeLevels && m_background && m_derivedDataWritable && !model.empty()) {
        // The original at once; its levels and detail follow from the worker.
        const size_t handle = AddMesh(uploadStatic(name, unprepared(data), sourcePath, imported));
        queueLevels(handle, name, data, model);
        return handle;
    }
    return AddMesh(uploadStatic(name,
                                m_makeLevels ? prepare(name, data, model, m_derivedData, m_derivedDataWritable) : unprepared(data),
                                sourcePath, imported));
}

void GpuMeshLibrary::ReplaceStaticMesh(size_t handle, const MeshData& data)
{
    if (!m_device || !m_makeLevels || handle >= m_meshes.size() || data.vertices.empty() || data.indices.empty()) return;
    const MeshGPU& slot = m_meshes[handle];
    if (slot.skinned) return;
    const std::filesystem::path model = modelPath(slot.sourcePath);
    if (m_background && m_derivedDataWritable && !model.empty()) {
        queueLevels(handle, slot.name, data, model); // the current geometry stays until it is ready
        return;
    }
    replace(handle, prepare(slot.name, data, model, m_derivedData, m_derivedDataWritable));
}

void GpuMeshLibrary::replace(size_t handle, PreparedMesh prepared)
{
    ScopedRenderCost uploadCost(Costs().meshUploads);
    MeshGPU& slot = m_meshes[handle];
    MeshGPU fresh = uploadStatic(slot.name, std::move(prepared), slot.sourcePath, slot.imported);
    fresh.sourceKey = slot.sourceKey;
    fresh.previewLod = slot.previewLod;
    retire(std::move(slot));
    m_meshes[handle] = std::move(fresh);
    if (m_hooks.added) m_hooks.added(m_meshes[handle]);
    ++m_boundsRevision;
}

void GpuMeshLibrary::SetDerivedDataRoot(const std::filesystem::path& root, bool writable)
{
    if (root == m_derivedRoot && writable == m_derivedDataWritable) return;
    m_derivedRoot = root;
    m_derivedDataWritable = writable;
    m_derivedData.SetRoot(root);
}

std::filesystem::path GpuMeshLibrary::modelPath(const std::filesystem::path& sourcePath) const
{
    if (sourcePath.empty() || SourceKey(sourcePath).rfind("builtin://", 0) == 0) return {};
    return sourcePath.is_relative() && !m_derivedRoot.empty() ? m_derivedRoot / sourcePath : sourcePath;
}

GpuMeshLibrary::PreparedMesh GpuMeshLibrary::prepare(const std::string& name, const MeshData& input,
                                                     const std::filesystem::path& model, DerivedDataCache& cache,
                                                     bool writable, const std::atomic<bool>* cancelled)
{
    PreparedMesh out;
    out.data = input;
    // The model's Optimise settings (.hpmesh): its automatic levels and whether they keep its surface detail.
    MeshLodSettings settings = model.empty() ? MeshLodSettings{} : MeshSettings::LoadLodSettings(model);
    // Surface detail (automatic unless the model says otherwise) may give the mesh its own second UV set (derived
    // data, the same every time); it is uploaded so.
    if (!model.empty() && settings.enabled && settings.detail != MeshLodSettings::SurfaceDetail::Off &&
        input.indices.size() / 3 >= settings.minTriangles) {
        std::string error;
        out.hasDetail = PrepareSurfaceDetail(out.data, settings, &cache, writable, out.detail, error, &out.choice);
        if (!out.hasDetail) {
            out.data = input;
            if (!error.empty()) std::cout << "[SurfaceDetail] " << name << ": " << error << "; drawn without it\n";
        }
    }
    // Coarser levels follow the original's indices in the same buffer: the original stays at offset 0.
    out.indices = out.data.indices;
    if (cancelled && cancelled->load()) return out; // never used
    const auto start = std::chrono::steady_clock::now();
    MeshLodSource source = MeshLodSource::None;
    out.lods = GetMeshLods(out.data, out.indices, settings, &cache, writable, &source);
    out.lodsFromCache = source == MeshLodSource::Cache;
    LogLevels(name, out.data.indices.size(), out.lods, out.lodsFromCache, start);
    if (source == MeshLodSource::Built && cache.HasRoot() && !writable) {
        std::cout << "[MeshLod] " << name << ": levels were not prepared when the game was built; built them now\n";
    }
    Weld(out.data, out.indices);
    return out;
}

GpuMeshLibrary::PreparedMesh GpuMeshLibrary::unprepared(const MeshData& input)
{
    PreparedMesh out;
    out.data = input;
    out.indices = input.indices;
    Weld(out.data, out.indices);
    return out;
}

void GpuMeshLibrary::queuePreparation(size_t handle, bool requested,
                                      std::function<PreparedMesh(const std::atomic<bool>& cancelled)> make)
{
    cancelPreparation(handle);
    auto prepared = std::make_shared<Prepared>();
    prepared->handle = handle;
    prepared->token = m_nextJobToken++;
    prepared->requested = requested;
    // What a scene waits for goes before improvements to what is already drawn.
    m_jobTokens[handle] = {prepared->token,
                           m_jobs->Submit(
                               requested ? 2 : 0,
                               [prepared, make = std::move(make)](const std::atomic<bool>& cancelled) { prepared->mesh = make(cancelled); },
                               [this, prepared] { m_prepared.push_back(std::move(*prepared)); })};
}

void GpuMeshLibrary::queueLevels(size_t handle, const std::string& name, const MeshData& input,
                                 const std::filesystem::path& model)
{
    // Jobs keep their own copy of the cache's settings: SetDerivedDataRoot may change it meanwhile.
    queuePreparation(handle, false, [name, input, model, cache = m_derivedData](const std::atomic<bool>& cancelled) mutable {
        return prepare(name, input, model, cache, true, &cancelled);
    });
}

size_t GpuMeshLibrary::RequestStaticMesh(const std::string& key, const std::filesystem::path& file)
{
    if (const size_t existing = GetMeshHandle(key); existing != SIZE_MAX) return existing;
    if (!m_device || key.empty()) return RenderMesh::InvalidMesh;
    MeshGPU empty{};
    empty.name = empty.sourceKey = key;
    empty.sourcePath = key;
    const size_t handle = AddMesh(std::move(empty));
    AddMeshAlias(file.lexically_normal().generic_string(), handle);
    queuePreparation(handle, true, [key, file, model = modelPath(key), levels = m_makeLevels, cache = m_derivedData,
                                    writable = m_derivedDataWritable](const std::atomic<bool>& cancelled) mutable {
        MeshData data;
        std::string error;
        if (!ModelImporter::LoadModel(file, data, error) || data.vertices.empty() || data.indices.empty()) {
            std::cerr << "[GpuMeshLibrary] Could not load mesh " << key << ": " << (error.empty() ? "no geometry" : error) << "\n";
            return PreparedMesh{};
        }
        return levels ? prepare(key, data, model, cache, writable, &cancelled) : unprepared(data);
    });
    return handle;
}

void GpuMeshLibrary::cancelPreparation(size_t handle)
{
    const auto it = m_jobTokens.find(handle);
    if (it == m_jobTokens.end()) return;
    it->second.second->store(true);
    m_jobTokens.erase(it);
}

void GpuMeshLibrary::cancelPreparations()
{
    for (auto& [handle, job] : m_jobTokens) job.second->store(true);
    m_jobTokens.clear();
    m_prepared.clear();
}

void GpuMeshLibrary::UploadPrepared(const std::function<bool()>& more)
{
    for (bool first = true; !m_prepared.empty() && (first || more()); first = false) {
        Prepared prepared = std::move(m_prepared.front());
        m_prepared.pop_front();
        const auto it = m_jobTokens.find(prepared.handle);
        if (it == m_jobTokens.end() || it->second.first != prepared.token) continue; // replaced or invalidated meanwhile
        m_jobTokens.erase(it);
        if (prepared.mesh.data.vertices.empty()) continue;
        replace(prepared.handle, std::move(prepared.mesh));
        if (prepared.requested) m_loaded.push_back(prepared.handle);
    }
}

MeshGPU GpuMeshLibrary::uploadStatic(const std::string& name, PreparedMesh prepared, const std::filesystem::path& sourcePath,
                                     bool imported)
{
    const MeshData& data = prepared.data;
    VmaAllocator allocator = m_device->allocator;
    VkDevice device = m_device->device;

    MeshGPU mesh{};
    mesh.name = name;
    mesh.sourcePath = sourcePath;
    mesh.sourceKey = SourceKey(sourcePath);
    mesh.indexCount = static_cast<uint32_t>(data.indices.size());
    mesh.submeshes = data.submeshes;
    mesh.bounds = VertexBounds(data.vertices);
    mesh.imported = imported;
    if (prepared.hasDetail) {
        mesh.detailNormals = prepared.detail.normals.string();
        m_surfaceDetail = true;
        mesh.detailMapBytes = prepared.choice.mapBytes;
    }
    mesh.detailResolution = prepared.choice.resolution;
    mesh.detailShadingShare = prepared.choice.shadingShare;
    mesh.detailReason = std::move(prepared.choice.reason);
    mesh.lods = std::move(prepared.lods);
    mesh.lodsFromCache = prepared.lodsFromCache;
    copyCpuTriangles(mesh, data);
    std::vector<uint32_t>& indices = prepared.indices;
    std::vector<Vertex>& vertices = prepared.data.vertices;
    mesh.vertexCount = static_cast<uint32_t>(vertices.size());

    // Ray-traced probes build acceleration structures from these buffers and read triangles by address.
    const VkBufferUsageFlags rayTracingUsage = m_device->SupportsRayQuery()
        ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
        : 0;
    const VkDeviceSize vbSize = vertices.size() * sizeof(Vertex);
    mesh.vertexBuffer.Create(allocator, vbSize,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | rayTracingUsage,
        VMA_MEMORY_USAGE_GPU_ONLY);
    const VkDeviceSize ibSize = indices.size() * sizeof(uint32_t);
    mesh.indexBuffer.Create(allocator, ibSize,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | rayTracingUsage,
        VMA_MEMORY_USAGE_GPU_ONLY);

    VulkanBuffer stagingVB;
    stagingVB.Create(allocator, vbSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_CPU_ONLY);
    void* mapped = nullptr;
    vmaMapMemory(allocator, stagingVB.allocation, &mapped);
    std::memcpy(mapped, vertices.data(), static_cast<size_t>(vbSize));
    vmaUnmapMemory(allocator, stagingVB.allocation);
    Costs().resourceBytes += vbSize + ibSize;

    VulkanBuffer stagingIB;
    stagingIB.Create(allocator, ibSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_CPU_ONLY);
    vmaMapMemory(allocator, stagingIB.allocation, &mapped);
    std::memcpy(mapped, indices.data(), static_cast<size_t>(ibSize));
    vmaUnmapMemory(allocator, stagingIB.allocation);

    if (TextureUploadBatch* batch = GetTextureUploadBatch()) {
        // Copied before the frame runs; the staging buffers go once the copies are done.
        VkBufferCopy region{};
        region.size = vbSize;
        vkCmdCopyBuffer(batch->cmd, stagingVB.buffer, mesh.vertexBuffer.buffer, 1, &region);
        region.size = ibSize;
        vkCmdCopyBuffer(batch->cmd, stagingIB.buffer, mesh.indexBuffer.buffer, 1, &region);
        batch->staging.push_back(stagingVB);
        batch->staging.push_back(stagingIB);
        return mesh;
    }

    VkCommandBufferAllocateInfo cmdAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cmdAlloc.commandPool = m_device->commandPool;
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device, &cmdAlloc, &cmd);

    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);
    VkBufferCopy copyRegion{};
    copyRegion.size = vbSize;
    vkCmdCopyBuffer(cmd, stagingVB.buffer, mesh.vertexBuffer.buffer, 1, &copyRegion);
    copyRegion.size = ibSize;
    vkCmdCopyBuffer(cmd, stagingIB.buffer, mesh.indexBuffer.buffer, 1, &copyRegion);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmd;
    vkQueueSubmit(m_device->graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(m_device->graphicsQueue);

    vkFreeCommandBuffers(device, m_device->commandPool, 1, &cmd);
    stagingVB.Destroy(allocator);
    stagingIB.Destroy(allocator);

    return mesh;
}

void GpuMeshLibrary::retire(MeshGPU&& mesh)
{
    if (!mesh.vertexBuffer.buffer && !mesh.indexBuffer.buffer) {
        return;
    }
    RetiredMesh retired;
    retired.mesh = std::move(mesh);
    retired.lastUsedFrame = m_frameSerial;
    m_retired.emplace(m_nextRetired++, std::move(retired));
    mesh = MeshGPU{};
}

size_t GpuMeshLibrary::UploadDynamicMesh(size_t handle, const std::string& name, const MeshData& data)
{
    ScopedRenderCost uploadCost(Costs().meshUploads);
    if (!m_device || data.vertices.empty() || data.indices.empty()) {
        ReleaseDynamicMesh(handle);
        return RenderMesh::InvalidMesh;
    }
    VmaAllocator allocator = m_device->allocator;
    MeshGPU mesh{};
    mesh.name = name;
    mesh.vertexCount = static_cast<uint32_t>(data.vertices.size());
    mesh.indexCount = static_cast<uint32_t>(data.indices.size());
    mesh.submeshes = data.submeshes;
    mesh.bounds = data.bounds;
    copyCpuTriangles(mesh, data);
    const VkBufferUsageFlags rayTracingUsage = m_device->SupportsRayQuery()
        ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
        : 0;
    // Host-visible, written directly: no staging copy and no queue wait.
    mesh.vertexBuffer.Create(allocator, data.vertices.size() * sizeof(Vertex),
                             VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | rayTracingUsage, VMA_MEMORY_USAGE_CPU_TO_GPU,
                             const_cast<Vertex*>(data.vertices.data()));
    mesh.indexBuffer.Create(allocator, data.indices.size() * sizeof(uint32_t),
                            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | rayTracingUsage, VMA_MEMORY_USAGE_CPU_TO_GPU,
                            const_cast<uint32_t*>(data.indices.data()));

    Costs().resourceBytes += data.vertices.size() * sizeof(Vertex) + data.indices.size() * sizeof(uint32_t);
    ++m_boundsRevision;
    if (handle < m_meshes.size()) {
        retire(std::move(m_meshes[handle]));
        m_meshes[handle] = std::move(mesh);
        return handle;
    }
    if (!m_freeDynamicSlots.empty()) {
        const size_t slot = m_freeDynamicSlots.back();
        m_freeDynamicSlots.pop_back();
        m_meshes[slot] = std::move(mesh);
        return slot;
    }
    m_meshes.push_back(std::move(mesh));
    return m_meshes.size() - 1;
}

void GpuMeshLibrary::ReleaseDynamicMesh(size_t handle)
{
    if (handle >= m_meshes.size()) {
        return;
    }
    retire(std::move(m_meshes[handle]));
    m_meshes[handle] = MeshGPU{};
    ++m_boundsRevision;
    m_freeDynamicSlots.push_back(handle);
}

size_t GpuMeshLibrary::AddSkinnedMesh(const std::string& name, const std::vector<SkinnedVertex>& sourceVertices,
                                      const std::vector<uint32_t>& sourceIndices,
                                      const std::vector<MeshData::Submesh>& submeshes, const AABB& bounds,
                                      const std::vector<Mat4>& bonePalette, const std::filesystem::path& sourcePath,
                                      bool imported)
{
    ScopedRenderCost uploadCost(Costs().meshUploads);
    if (!m_device || sourceVertices.empty() || sourceIndices.empty()) {
        return SIZE_MAX;
    }
    std::vector<SkinnedVertex> vertices = sourceVertices;
    std::vector<uint32_t> indices = sourceIndices;
    MeshGPU mesh{};
    // Characters get levels too, simplified where they stay rigid; joints keep their geometry.
    if (m_makeLevels && imported && !modelPath(sourcePath).empty()) {
        const auto start = std::chrono::steady_clock::now();
        MeshLodSettings settings;
        settings.skinned = true;
        MeshLodSource source = MeshLodSource::None;
        mesh.lods = GetMeshLods(SkinnedLodInput(sourceVertices, sourceIndices, submeshes), indices, settings,
                                &m_derivedData, m_derivedDataWritable, &source);
        mesh.lodsFromCache = source == MeshLodSource::Cache;
        LogLevels(name + " (skinned)", sourceIndices.size(), mesh.lods, mesh.lodsFromCache, start);
    }
    WeldVertices(vertices, indices);

    mesh.name = name;
    mesh.sourcePath = sourcePath;
    mesh.sourceKey = SourceKey(sourcePath);
    mesh.vertexCount = static_cast<uint32_t>(vertices.size());
    mesh.indexCount = static_cast<uint32_t>(sourceIndices.size());
    mesh.submeshes = submeshes;
    mesh.bounds = bounds;
    mesh.imported = imported;
    mesh.skinned = true;
    mesh.boneCount = static_cast<uint32_t>(std::min(bonePalette.size(), static_cast<size_t>(128)));

    // Ray tracing poses the vertices in a compute pass and shares the indices.
    const VkBufferUsageFlags rayTracingUsage = m_device->SupportsRayQuery()
        ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
        : 0;
    const VkDeviceSize vbSize = sizeof(SkinnedVertex) * vertices.size();
    mesh.vertexBuffer.Create(m_device->allocator, vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | rayTracingUsage,
                             VMA_MEMORY_USAGE_CPU_TO_GPU);
    void* mapped = nullptr;
    if (vmaMapMemory(m_device->allocator, mesh.vertexBuffer.allocation, &mapped) == VK_SUCCESS) {
        std::memcpy(mapped, vertices.data(), static_cast<size_t>(vbSize));
        vmaFlushAllocation(m_device->allocator, mesh.vertexBuffer.allocation, 0, VK_WHOLE_SIZE);
        vmaUnmapMemory(m_device->allocator, mesh.vertexBuffer.allocation);
    }

    const VkDeviceSize ibSize = sizeof(uint32_t) * indices.size();
    mesh.indexBuffer.Create(m_device->allocator, ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | rayTracingUsage,
                            VMA_MEMORY_USAGE_CPU_TO_GPU);
    if (vmaMapMemory(m_device->allocator, mesh.indexBuffer.allocation, &mapped) == VK_SUCCESS) {
        std::memcpy(mapped, indices.data(), static_cast<size_t>(ibSize));
        vmaFlushAllocation(m_device->allocator, mesh.indexBuffer.allocation, 0, VK_WHOLE_SIZE);
        vmaUnmapMemory(m_device->allocator, mesh.indexBuffer.allocation);
    }

    std::vector<Mat4> palette(128, Mat4::Identity());
    const size_t copyCount = std::min(bonePalette.size(), palette.size());
    for (size_t i = 0; i < copyCount; ++i) {
        palette[i] = bonePalette[i];
    }
    mesh.skinBounds = BuildSkinBounds(vertices, palette.size());
    if (mesh.skinBounds.valid) {
        mesh.restPoseBounds = PosedSkinBounds(mesh.skinBounds, palette.data(), palette.size());
    }
    mesh.boneBuffer.Create(m_device->allocator, kSkinBoneUboSize,
                           VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                               (m_device->SupportsRayQuery() ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u),
                           VMA_MEMORY_USAGE_CPU_TO_GPU);
    if (vmaMapMemory(m_device->allocator, mesh.boneBuffer.allocation, &mapped) == VK_SUCCESS) {
        std::memcpy(mapped, palette.data(), static_cast<size_t>(kSkinBoneUboSize));
        Costs().resourceBytes += vbSize + ibSize + kSkinBoneUboSize;
        vmaFlushAllocation(m_device->allocator, mesh.boneBuffer.allocation, 0, VK_WHOLE_SIZE);
        vmaUnmapMemory(m_device->allocator, mesh.boneBuffer.allocation);
    }

    return AddMesh(std::move(mesh));
}

MeshGPU* GpuMeshLibrary::GetMesh(size_t handle)
{
    return handle < m_meshes.size() ? &m_meshes[handle] : nullptr;
}

const MeshGPU* GpuMeshLibrary::GetMesh(size_t handle) const
{
    return handle < m_meshes.size() ? &m_meshes[handle] : nullptr;
}

size_t GpuMeshLibrary::GetMeshHandle(const std::string& sourceKey) const
{
    const auto it = m_lookup.find(sourceKey);
    return it != m_lookup.end() ? it->second : SIZE_MAX;
}

void GpuMeshLibrary::AddMeshAlias(const std::string& aliasKey, size_t handle)
{
    if (aliasKey.empty() || handle >= m_meshes.size()) return;
    m_lookup.emplace(aliasKey, handle);
}

void GpuMeshLibrary::WaitGpuIdle()
{
    if (m_device && m_device->device) {
        vkDeviceWaitIdle(m_device->device);
    }
}

void GpuMeshLibrary::InvalidateMesh(const std::string& sourceKey)
{
    if (sourceKey.empty()) {
        return;
    }
    const auto it = m_lookup.find(sourceKey);
    if (it == m_lookup.end()) {
        return;
    }
    const size_t handle = it->second;
    cancelPreparation(handle);
    for (auto lookup = m_lookup.begin(); lookup != m_lookup.end();) {
        if (lookup->second == handle) {
            lookup = m_lookup.erase(lookup);
        } else {
            ++lookup;
        }
    }
    if (handle < m_meshes.size() && m_device) {
        MeshGPU& mesh = m_meshes[handle];
        if (m_hooks.destroying) {
            m_hooks.destroying(mesh);
        }
        mesh.Destroy(m_device->allocator);
        ++m_boundsRevision;
    }
}

void GpuMeshLibrary::BeginFrame(uint64_t frameSerial, uint64_t framesInFlight)
{
    m_frameSerial = frameSerial;
    RetireIdleEntries(m_retired, frameSerial, framesInFlight, [this](RetiredMesh& retired) {
        if (m_hooks.destroying) {
            m_hooks.destroying(retired.mesh);
        }
        retired.mesh.Destroy(m_device->allocator);
    });
}

bool GpuMeshLibrary::MeshBounds(size_t meshHandle, RenderMeshBounds& out) const
{
    if (meshHandle >= m_meshes.size()) return false;
    const MeshGPU& mesh = m_meshes[meshHandle];
    // Same test the passes use to skip a part.
    if (mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE ||
        mesh.indexBuffer.buffer == VK_NULL_HANDLE) {
        return false;
    }
    out.bounds = mesh.bounds;
    out.skinned = mesh.skinned;
    out.skin = mesh.skinned ? &mesh.skinBounds : nullptr;
    out.restPoseBounds = mesh.restPoseBounds;
    return true;
}

} // namespace Hephaestus
