#pragma once

#include "../Assets/MeshAsset.h"
#include "../Render/RenderScene.h"
#include "Vertex.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

class VulkanDevice;

namespace Hephaestus {

/// Bytes of a skinned mesh's rest-pose bone uniform buffer (128 matrices).
inline constexpr VkDeviceSize kSkinBoneUboSize = 128 * sizeof(Mat4);

/**
 * @brief GPU meshes records refer to by handle: upload (static, skinned, dynamic), lookup by source key and alias,
 * invalidation, frame-delayed release and the bounds the render scene culls with.
 *
 * Renderer-independent: any renderer drawing from the shared render scene uses it as is. One instance belongs to one
 * renderer (Renderer::Meshes), which drives retirement from its frame timeline and attaches its own per-mesh
 * resources through Hooks (Standard: skinned bone descriptor sets, probe acceleration structures).
 */
class GpuMeshLibrary final : public RenderMeshBoundsSource {
public:
    struct Hooks {
        std::function<void(MeshGPU&)> added;      ///< after a mesh enters the library through AddMesh
        std::function<void(MeshGPU&)> destroying; ///< before an invalidated or retired mesh's buffers are destroyed
    };

    GpuMeshLibrary() = default;
    GpuMeshLibrary(const GpuMeshLibrary&) = delete;
    GpuMeshLibrary& operator=(const GpuMeshLibrary&) = delete;
    ~GpuMeshLibrary() override = default;

    /// keepCpuCopies keeps triangle positions for CPU picking and probe baking (editor hosts).
    void Init(VulkanDevice* device, bool keepCpuCopies, Hooks hooks);
    /// Whether static meshes uploaded from now on also get coarser levels (MeshLod.h), which take time to make and memory.
    void SetMakeLevels(bool make) { m_makeLevels = make; }
    /// Destroys every mesh, retired ones included, without calling hooks. The device must be idle.
    void Shutdown();

    size_t AddMesh(MeshGPU mesh);
    /// Uploads to device-local buffers. InvalidMesh when there is no geometry.
    size_t AddStaticMesh(const std::string& name, const MeshData& data, const std::filesystem::path& sourcePath,
                         bool imported);
    /// Uploads a skinned mesh with its rest-pose bone uniform buffer. SIZE_MAX when there is no geometry.
    size_t AddSkinnedMesh(const std::string& name, const std::vector<SkinnedVertex>& vertices,
                          const std::vector<uint32_t>& indices, const std::vector<MeshData::Submesh>& submeshes,
                          const AABB& bounds, const std::vector<Mat4>& bonePalette,
                          const std::filesystem::path& sourcePath, bool imported = false);
    /// Uploads a mesh that is replaced often into host-visible buffers, replacing handle's (InvalidMesh: a new slot).
    /// Never waits on the GPU: replaced buffers are released once no frame in flight reads them.
    size_t UploadDynamicMesh(size_t handle, const std::string& name, const MeshData& data);
    void ReleaseDynamicMesh(size_t handle);

    MeshGPU* GetMesh(size_t handle);
    const MeshGPU* GetMesh(size_t handle) const;
    /// SIZE_MAX when no mesh has this source key or alias.
    size_t GetMeshHandle(const std::string& sourceKey) const;
    /// Another key for an existing mesh (e.g. a project-relative path); an existing mapping is kept.
    void AddMeshAlias(const std::string& aliasKey, size_t handle);
    /// Destroys the mesh behind a key and forgets every key for it, so the next upload recreates it. Callers wait for
    /// the GPU first (WaitGpuIdle).
    void InvalidateMesh(const std::string& sourceKey);
    void WaitGpuIdle();

    size_t GetMeshCount() const { return m_meshes.size(); }
    std::vector<MeshGPU>& Entries() { return m_meshes; }
    const std::vector<MeshGPU>& Entries() const { return m_meshes; }

    /// The owning renderer's frame timeline: frameSerial is the frame about to be recorded. Releases retired meshes no
    /// frame in flight can still read.
    void BeginFrame(uint64_t frameSerial, uint64_t framesInFlight);

    bool MeshBounds(size_t meshHandle, RenderMeshBounds& out) const override;
    uint64_t MeshBoundsRevision() const override { return m_boundsRevision; }

private:
    struct RetiredMesh {
        MeshGPU mesh;
        uint64_t lastUsedFrame = 0;
    };
    void retire(MeshGPU&& mesh);
    void copyCpuTriangles(MeshGPU& mesh, const MeshData& data) const;

    VulkanDevice* m_device = nullptr;
    bool m_keepCpuCopies = false;
    bool m_makeLevels = false;
    Hooks m_hooks;
    std::vector<MeshGPU> m_meshes;
    std::unordered_map<std::string, size_t> m_lookup;
    std::vector<size_t> m_freeDynamicSlots;
    std::unordered_map<uint64_t, RetiredMesh> m_retired;
    uint64_t m_nextRetired = 0;
    uint64_t m_frameSerial = 0;
    uint64_t m_boundsRevision = 1;
};

/// Releases and erases the entries (with a lastUsedFrame) that no frame still in flight can be reading.
template <typename Map, typename Release>
void RetireIdleEntries(Map& entries, uint64_t frame, uint64_t framesInFlight, Release&& release)
{
    for (auto it = entries.begin(); it != entries.end();) {
        if (frame - it->second.lastUsedFrame >= framesInFlight) {
            release(it->second);
            it = entries.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace Hephaestus
