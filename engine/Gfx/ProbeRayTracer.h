#pragma once

#include "../Core/Math.h"
#include "VulkanBuffer.h"

#include <array>
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

class VulkanDevice;
struct MeshGPU;

namespace Hephaestus {

struct ProbeTraceInstance {
    const MeshGPU* mesh = nullptr;
    Mat4 world;
    Vec3 albedo{1.0f, 1.0f, 1.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    // Skinned meshes: the bone palette (128 matrices, UBO) and a key that stays the same for one entity and mesh,
    // so its posed copy and acceleration structure are kept and refitted from frame to frame.
    VkBuffer bones = VK_NULL_HANDLE;
    uint64_t poseKey = 0;
};

// Builds the scene acceleration structure each frame and fills probe ray hits from it with VK_KHR_ray_query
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

    // Before recording: builds missing per-mesh acceleration structures and uploads this image's instances.
    // May replace SceneStructure(imageIndex), so descriptors naming it are written after this.
    bool PrepareScene(uint32_t imageIndex, const std::vector<ProbeTraceInstance>& instances);
    // Valid from CreateSwapchainResources on; holds geometry only on frames that ran PrepareScene and RecordScene.
    VkAccelerationStructureKHR SceneStructure(uint32_t imageIndex) const { return m_frames[imageIndex].tlas.handle; }
    // Per-instance material and buffer addresses (TraceInstance in the trace shaders), filled by PrepareScene.
    VkBuffer InstanceData(uint32_t imageIndex) const { return m_frames[imageIndex].instanceData.buffer; }
    // Before recording a probe trace: writes this image's trace set.
    void WriteTraceSet(uint32_t imageIndex, VkBuffer params, VkBuffer lighting, VkBuffer offsets, VkBuffer hits);
    // Builds this frame's scene acceleration structure for compute and fragment ray queries.
    void RecordScene(VkCommandBuffer cmd, uint32_t imageIndex);
    // Traces 128 rays per probe into the hits buffer, one workgroup per atlas tile (ProbeGI::createAtlases);
    // RecordScene must come first in the same frame.
    void Record(VkCommandBuffer cmd, uint32_t imageIndex, uint32_t tilesX, uint32_t tilesY);

private:
    struct AccelerationStructure {
        VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
        VulkanBuffer buffer;
        VkDeviceAddress address = 0;
    };
    struct FrameResources {
        AccelerationStructure tlas;
        VulkanBuffer instanceBuffer;  // VkAccelerationStructureInstanceKHR[]
        VulkanBuffer instanceData;    // shader TraceInstance[]
        VulkanBuffer scratch;
        uint32_t capacity = 0;
        uint32_t count = 0;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };

    bool buildMeshStructure(const MeshGPU& mesh);
    bool ensureCapacity(FrameResources& frame, uint32_t instanceCount);
    void destroyStructure(AccelerationStructure& as);
    VkDeviceAddress bufferAddress(VkBuffer buffer) const;

    // A skinned mesh posed on the GPU each frame (shaders/skin_vertices.comp) with a refittable BLAS.
    static constexpr uint32_t kMaxPosedMeshes = 64;
    static constexpr uint32_t kMaxSkinImages = 8; // sizes the skin descriptor pool with it
    struct PosedMesh {
        const MeshGPU* mesh = nullptr;
        // Per swapchain image: a character's palette has one buffer per frame, and earlier frames may still read theirs.
        struct Skin {
            VkDescriptorSet set = VK_NULL_HANDLE;
            VkBuffer bones = VK_NULL_HANDLE;
        };
        std::array<Skin, kMaxSkinImages> skins;
        VulkanBuffer vertices;  // Vertex[]
        VulkanBuffer scratch;
        AccelerationStructure blas;
        uint32_t lastFrame = 0;
        bool built = false;
    };
    bool initSkinning();
    PosedMesh* posedMesh(uint64_t key, const MeshGPU& mesh, VkBuffer bones, uint32_t imageIndex);
    void destroyPosed(PosedMesh& posed);
    void recordPosing(VkCommandBuffer cmd, uint32_t imageIndex);

    VkDescriptorSetLayout m_skinSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_skinPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_skinPipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_skinPool = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, PosedMesh> m_posed;
    std::vector<uint64_t> m_posedThisFrame;
    uint32_t m_sceneFrame = 0;

    VulkanDevice* m_device = nullptr;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDeviceSize m_scratchAlignment = 1;
    std::vector<FrameResources> m_frames;
    std::unordered_map<VkBuffer, AccelerationStructure> m_meshStructures;  // keyed by the mesh vertex buffer
};

} // namespace Hephaestus
