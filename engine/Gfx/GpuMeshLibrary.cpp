#include "GpuMeshLibrary.h"

#include "RenderProfiling.h"
#include "VulkanDevice.h"
#include "../Assets/MeshLod.h"
#include "../Scene/Components.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cstring>

namespace Hephaestus {

namespace {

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

} // namespace

void GpuMeshLibrary::Init(VulkanDevice* device, bool keepCpuCopies, Hooks hooks)
{
    m_device = device;
    m_keepCpuCopies = keepCpuCopies;
    m_hooks = std::move(hooks);
}

void GpuMeshLibrary::Shutdown()
{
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
        return MeshRendererComponent::InvalidMesh;
    }

    VmaAllocator allocator = m_device->allocator;
    VkDevice device = m_device->device;

    MeshGPU mesh{};
    mesh.name = name;
    mesh.sourcePath = sourcePath;
    mesh.sourceKey = sourcePath.generic_string();
    mesh.indexCount = static_cast<uint32_t>(data.indices.size());
    mesh.submeshes = data.submeshes;
    mesh.bounds = data.bounds;
    mesh.imported = imported;
    copyCpuTriangles(mesh, data);
    // Coarser levels follow the original's indices in the same buffer: the original stays at offset 0.
    std::vector<uint32_t> indices = data.indices;
    if (m_makeLevels) mesh.lods = BuildMeshLods(data, indices);
    std::vector<Vertex> vertices = data.vertices;
    WeldVertices(vertices, indices);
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

    VulkanBuffer stagingIB;
    stagingIB.Create(allocator, ibSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_CPU_ONLY);
    vmaMapMemory(allocator, stagingIB.allocation, &mapped);
    std::memcpy(mapped, indices.data(), static_cast<size_t>(ibSize));
    vmaUnmapMemory(allocator, stagingIB.allocation);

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

    return AddMesh(std::move(mesh));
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
        return MeshRendererComponent::InvalidMesh;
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
    WeldVertices(vertices, indices);

    MeshGPU mesh{};
    mesh.name = name;
    mesh.sourcePath = sourcePath;
    mesh.sourceKey = sourcePath.generic_string();
    mesh.vertexCount = static_cast<uint32_t>(vertices.size());
    mesh.indexCount = static_cast<uint32_t>(indices.size());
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
