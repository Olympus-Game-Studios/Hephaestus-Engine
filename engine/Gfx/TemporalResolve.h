#pragma once

#include "../Core/Math.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <utility>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

// One view's temporal history: two images that take turns, the camera they were drawn with and the scene they show.
// Every camera view owns its own; it only exists while temporal accumulation or screen-space reflections run.
class TemporalHistory {
public:
    bool Exists() const { return m_pool != VK_NULL_HANDLE; }

    // The newest result: rgb = HDR colour, a = linear depth, GENERAL layout. Meaningful once HasLastResult().
    uint32_t LastResultIndex() const { return 1 - m_parity; }
    VkImageView ResultView(uint32_t index) const { return m_images[index].view; }
    VkImageView LastResultView() const { return m_images[LastResultIndex()].view; }
    const Mat4& LastViewProj() const { return m_previousViewProj; }
    /// The part of the image the newest result covers (a render scale below 1 draws less than all of it).
    float LastScaleX() const;
    float LastScaleY() const;

    using SceneKey = std::pair<uint64_t, uint64_t>;  // the scene's identity and generation
    bool HasLastResult() const { return m_valid; }
    bool HasLastResult(const SceneKey& scene) const { return m_valid && m_scene == scene; }

private:
    friend class TemporalResolve;
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_sets[2] = {};  // [parity]: writes image[parity], reads image[1 - parity]
    Image m_images[2];
    VkExtent2D m_extent{};
    VkExtent2D m_previousSceneExtent{};
    uint32_t m_parity = 0;
    bool m_layoutReady = false;
    bool m_valid = false;
    SceneKey m_scene{};
    Mat4 m_previousViewProj = Mat4::Identity();
};

// Temporal accumulation of the HDR scene between the scene pass and tone mapping (shaders/temporal_resolve.comp):
// the pipeline every view's history is resolved with.
class TemporalResolve {
public:
    bool Init(VulkanDevice* device);
    void Shutdown();
    bool Ready() const { return m_pipeline != VK_NULL_HANDLE; }

    bool CreateHistory(const VulkanSwapchain& target, TemporalHistory& history);
    /// The GPU must be done with it.
    void DestroyHistory(TemporalHistory& history);

    struct View {
        Mat4 viewProj;
        Vec4 cameraDepth;  // near, far, 1 = perspective (0 = orthographic)
        VkExtent2D sceneExtent{};
        TemporalHistory::SceneKey scene{};
        bool accumulate = true;  // false only keeps this frame's colour and depth, for the next frame's reflections
    };
    /// After the scene pass, outside a render pass: HDR in SHADER_READ_ONLY, depth in DEPTH_STENCIL_READ_ONLY.
    void Record(VkCommandBuffer cmd, TemporalHistory& history, const View& view);

    VkSampler LinearSampler() const { return m_linearSampler; }

private:
    VulkanDevice* m_device = nullptr;
    VkSampler m_pointSampler = VK_NULL_HANDLE;
    VkSampler m_linearSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
};

} // namespace Hephaestus
