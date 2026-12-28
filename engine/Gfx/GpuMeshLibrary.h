#pragma once

#include "../Assets/DerivedDataCache.h"
#include "../Assets/DetailBake.h"
#include "../Assets/MeshAsset.h"
#include "../Render/RenderScene.h"
#include "Vertex.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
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
    ~GpuMeshLibrary() override { stopPreparations(); }

    /// keepCpuCopies keeps triangle positions for CPU picking and probe baking (editor hosts).
    void Init(VulkanDevice* device, bool keepCpuCopies, Hooks hooks);
    /// Whether static meshes uploaded from now on also get coarser levels (MeshLod.h), which take time to make and memory.
    void SetMakeLevels(bool make) { m_makeLevels = make; }
    bool MakesLevels() const { return m_makeLevels; }
    /// Where levels and surface detail are cached (derived data) and relative model paths resolve: the project in the
    /// editor (writable), the package in a game (read only; a build prepares every model's).
    void SetDerivedDataRoot(const std::filesystem::path& root, bool writable);
    /// Editor: model files appear at once with their original geometry, and their levels and surface detail are
    /// prepared on a worker thread and swapped in when ready. Replacing or invalidating a mesh cancels its preparation.
    void SetBackgroundPreparation(bool enabled) { m_background = enabled; }
    size_t PendingPreparations() const { return m_jobTokens.size(); }
    bool IsPreparing(size_t handle) const { return m_jobTokens.count(handle) != 0; }
    /// Destroys every mesh, retired ones included, without calling hooks. The device must be idle.
    void Shutdown();

    size_t AddMesh(MeshGPU mesh);
    /// Uploads to device-local buffers. InvalidMesh when there is no geometry.
    size_t AddStaticMesh(const std::string& name, const MeshData& data, const std::filesystem::path& sourcePath,
                         bool imported);
    /// Uploads `data` again into an existing static mesh's slot (its Optimise settings changed); the old buffers are
    /// released after the frames in flight.
    void ReplaceStaticMesh(size_t handle, const MeshData& data);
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

    /// Some mesh has had surface detail (MeshGPU::detailNormals) since the start.
    bool HasSurfaceDetail() const { return m_surfaceDetail; }
    bool MeshBounds(size_t meshHandle, RenderMeshBounds& out) const override;
    uint64_t MeshBoundsRevision() const override { return m_boundsRevision; }

private:
    struct RetiredMesh {
        MeshGPU mesh;
        uint64_t lastUsedFrame = 0;
    };
    /// A static mesh made ready on the CPU: its geometry (with its own second UV set when surface detail needed one),
    /// the indices of the original and its levels, and what surface detail decided.
    struct PreparedMesh {
        MeshData data;
        std::vector<uint32_t> indices;
        std::vector<MeshLodLevel> lods;
        bool lodsFromCache = false;
        bool hasDetail = false;
        SurfaceDetailFiles detail;
        SurfaceDetailChoice choice;
    };
    struct Job {
        size_t handle = 0;
        uint64_t token = 0;
        std::string name;
        MeshData input;
        std::filesystem::path model;
        std::shared_ptr<std::atomic<bool>> cancelled;
    };
    /// Thread safe. `model` is empty for meshes that are not files.
    static PreparedMesh prepare(const std::string& name, const MeshData& input, const std::filesystem::path& model,
                                DerivedDataCache& cache, bool writable, const std::atomic<bool>* cancelled = nullptr);
    std::filesystem::path modelPath(const std::filesystem::path& sourcePath) const;
    MeshGPU uploadStatic(const std::string& name, PreparedMesh prepared, const std::filesystem::path& sourcePath,
                         bool imported);
    void replace(size_t handle, PreparedMesh prepared);
    void queuePreparation(size_t handle, const std::string& name, const MeshData& input, const std::filesystem::path& model);
    void cancelPreparation(size_t handle);
    void pollPreparations();
    void stopPreparations(); ///< drops every pending one and ends the worker; the next one starts it again
    void retire(MeshGPU&& mesh);
    void copyCpuTriangles(MeshGPU& mesh, const MeshData& data) const;

    VulkanDevice* m_device = nullptr;
    bool m_keepCpuCopies = false;
    bool m_surfaceDetail = false;
    bool m_makeLevels = false;
    Hooks m_hooks;
    std::vector<MeshGPU> m_meshes;
    std::unordered_map<std::string, size_t> m_lookup;
    std::vector<size_t> m_freeDynamicSlots;
    std::unordered_map<uint64_t, RetiredMesh> m_retired;
    uint64_t m_nextRetired = 0;
    uint64_t m_frameSerial = 0;
    uint64_t m_boundsRevision = 1;

    DerivedDataCache m_derivedData;
    std::filesystem::path m_derivedRoot;
    bool m_derivedDataWritable = false;
    bool m_background = false;
    std::unordered_map<size_t, std::pair<uint64_t, std::shared_ptr<std::atomic<bool>>>> m_jobTokens;
    uint64_t m_nextJobToken = 1;
    std::thread m_worker;
    std::condition_variable m_jobWake;
    std::mutex m_jobMutex; // guards the three below
    std::deque<Job> m_jobs;
    std::vector<std::pair<Job, PreparedMesh>> m_results;
    bool m_stopWorker = false;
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
