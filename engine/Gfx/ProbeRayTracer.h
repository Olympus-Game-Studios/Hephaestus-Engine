#pragma once

#include "../Core/Math.h"
#include "VulkanBuffer.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

class VulkanDevice;
struct MeshGPU;

namespace Hephaestus {

struct ProbeTraceInstance {
    const MeshGPU* mesh = nullptr;  // null: an unused place in the list
    Mat4 world;
    Vec3 albedo{1.0f, 1.0f, 1.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    // Skinned meshes: the bone palette (128 matrices), its version (a pose already on the GPU is not posed again) and a
    // key that stays the same for one entity and mesh, so its posed copy and acceleration structure are kept.
    VkBuffer bones = VK_NULL_HANDLE;
    uint64_t poseVersion = 0;
    uint64_t poseKey = 0;
};

// The scene's instances, kept by the renderer from frame to frame. PrepareScene takes what changed.
struct ProbeTraceScene {
    std::vector<ProbeTraceInstance> instances;
    std::vector<uint32_t> skinned;  // places of skinned meshes; their bones are read every frame
    std::vector<uint32_t> changed;  // places written since the last PrepareScene, possibly repeated
    bool rebuilt = true;            // every place may have changed
};

// What ray tracing holds on the GPU, in bytes.
struct RayTracingMemory {
    uint64_t meshStructures = 0;   // one per mesh, shared by its instances
    uint64_t posedStructures = 0;  // one per skinned mesh of each character
    uint64_t posedVertices = 0;
    uint64_t sceneStructures = 0;  // one per swapchain image
    uint64_t instances = 0;        // per swapchain image
    uint64_t scratch = 0;
    uint32_t meshes = 0, posed = 0, places = 0;
    uint64_t Total() const {
        return meshStructures + posedStructures + posedVertices + sceneStructures + instances + scratch;
    }
};

// Keeps the scene acceleration structure up to date and fills probe ray hits from it with VK_KHR_ray_query
// (shaders/probe_trace.comp). The same structure serves ray-traced shadows in shaders/triangle.frag. Owned by ProbeGI.
class ProbeRayTracer {
public:
    bool Init(VulkanDevice* device);
    void Shutdown();
    // Destroys the acceleration structure built for a mesh vertex buffer, once no frame in flight can use it.
    void ForgetMesh(VkBuffer vertexBuffer);
    bool Ready() const { return m_pipeline != VK_NULL_HANDLE; }

    bool CreateSwapchainResources(uint32_t imageCount);
    void DestroySwapchainResources();

    // Before recording: builds missing per-mesh acceleration structures and uploads what changed since this image last
    // held the scene. May replace SceneStructure(imageIndex), so descriptors naming it are written after this.
    bool PrepareScene(uint32_t imageIndex, ProbeTraceScene& scene);
    // Instead of PrepareScene on a frame that traces nothing: once no frame in flight can use it, everything
    // PrepareScene made is released. The next PrepareScene makes it again.
    void SkipScene(uint32_t imageIndex);
    // Valid from CreateSwapchainResources on; holds geometry only on frames that ran PrepareScene and RecordScene.
    VkAccelerationStructureKHR SceneStructure(uint32_t imageIndex) const { return m_frames[imageIndex].tlas.handle; }
    // Colour, emission and vertex and index addresses per instance, for the same frames.
    VkBuffer InstanceData(uint32_t imageIndex) const { return m_frames[imageIndex].instanceData.buffer; }

    // Before recording a probe trace: writes this image's trace set.
    void WriteTraceSet(uint32_t imageIndex, VkBuffer params, VkBuffer lighting, VkBuffer offsets, VkBuffer hits);
    // Poses what moved and builds this image's scene acceleration structure, for compute and fragment ray queries.
    // Records nothing when the image already holds this scene.
    void RecordScene(VkCommandBuffer cmd, uint32_t imageIndex);
    // Traces 128 rays per probe into the hits buffer, one workgroup per atlas tile (ProbeGI::createAtlases);
    // RecordScene must come first in the same frame.
    void Record(VkCommandBuffer cmd, uint32_t imageIndex, uint32_t tilesX, uint32_t tilesY);

    RayTracingMemory Memory() const;

private:
    struct AccelerationStructure {
        VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
        VulkanBuffer buffer;
        VkDeviceAddress address = 0;
        VkDeviceSize size = 0;
        VkDeviceSize updateScratch = 0;  // skinned meshes: what refitting a copy needs
    };
    struct FrameResources {
        AccelerationStructure tlas;
        VulkanBuffer instanceBuffer;  // VkAccelerationStructureInstanceKHR[]
        VulkanBuffer instanceData;    // shader TraceInstance[]
        VkDeviceSize buildScratch = 0;
        uint32_t capacity = 0;
        uint32_t count = 0;
        uint64_t uploaded = 0;  // the m_version its instances are of; 0: none
        uint64_t built = 0;     // the m_version its structure is of
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    struct GpuInstance {
        Vec4 albedo;  // w = floats from one vertex to the next
        Vec4 emissive;
        VkDeviceAddress vertices = 0;
        VkDeviceAddress indices = 0;
    };
    // A skinned mesh in one character's pose: positions written on the GPU (shaders/skin_vertices.comp) and a copy of
    // the mesh's structure, refitted to them. Nothing is built per character.
    struct PosedMesh {
        const MeshGPU* mesh = nullptr;
        VkBuffer source = VK_NULL_HANDLE;  // the mesh's vertices
        VulkanBuffer vertices;  // vec3[]
        VkDeviceSize vertexBytes = 0;
        AccelerationStructure blas;
        VkBuffer bones = VK_NULL_HANDLE;
        uint64_t wantedPose = 0;
        uint64_t poseVersion = 0;
        uint32_t lastFrame = 0;
        bool posed = false;
    };
    struct Retired {  // destroyed once no frame in flight can use it
        uint32_t frame = 0;
        AccelerationStructure structure;
        VulkanBuffer buffer;
    };

    void buildMeshStructures(const std::vector<const MeshGPU*>& meshes);
    bool createStructure(AccelerationStructure& as, VkAccelerationStructureTypeKHR type, VkDeviceSize size);
    void destroyStructure(AccelerationStructure& as);
    bool ensureCapacity(FrameResources& frame, uint32_t instanceCount);
    void destroyFrame(FrameResources& frame);
    bool ensureScratch(VkDeviceSize bytes);
    void releaseScene();
    bool initSkinning();
    PosedMesh* posedMesh(const ProbeTraceInstance& instance);
    void retire(PosedMesh& posed);
    void destroyRetired(bool all);
    bool writePlace(uint32_t place, const ProbeTraceInstance& instance, uint64_t version);
    void recordPosing(VkCommandBuffer cmd);
    VkDeviceAddress bufferAddress(VkBuffer buffer) const;

    VkPipelineLayout m_skinPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_skinPipeline = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, PosedMesh> m_posed;
    std::vector<uint64_t> m_posedThisFrame;  // keys whose pose changed
    std::vector<Retired> m_retired;
    uint32_t m_sceneFrame = 0;
    uint32_t m_skippedFrames = 0;

    VulkanDevice* m_device = nullptr;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDeviceSize m_scratchAlignment = 1;
    std::vector<FrameResources> m_frames;
    std::unordered_map<VkBuffer, AccelerationStructure> m_meshStructures;  // keyed by the mesh vertex buffer
    // One for every build of every frame: builds that share a part of it are kept apart by barriers.
    VulkanBuffer m_scratch;
    VkDeviceSize m_scratchBytes = 0;

    // The scene as the GPU reads it, and for each run of kChunk places the version that last changed it: an image's
    // buffers get only the runs newer than what they hold.
    static constexpr uint32_t kChunk = 64;
    std::vector<VkAccelerationStructureInstanceKHR> m_instances;
    std::vector<GpuInstance> m_instanceData;
    std::vector<uint64_t> m_chunkVersions;
    uint64_t m_version = 1;  // of the scene: instances and poses
};

} // namespace Hephaestus
