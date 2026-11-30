#pragma once

#include "../Core/Math.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

// Temporal accumulation of the HDR scene between the scene pass and tone mapping (shaders/temporal_resolve.comp).
// Owns two history images; the newest one is what the tone map reads.
class TemporalResolve {
public:
    bool Init(VulkanDevice* device);
    void Shutdown();

    bool CreateSwapchainResources(const VulkanSwapchain& swapchain);
    void DestroySwapchainResources();

    // After the scene pass (HDR in SHADER_READ_ONLY, depth in DEPTH_STENCIL_READ_ONLY). The result stays in its
    // history image (LastResultIndex), which the tone map samples. reset discards history (first frame, scene change,
    // camera cut). cameraDepth: near, far, 1 = perspective (0 = orthographic); history alpha stores linear depth
    // from it. viewProj is unjittered. The scene was drawn at `internal` (at most the output size, at the images'
    // top left) offset by `jitter` internal pixels; the history is at the output size, so this also upscales.
    // withMotion: the motion vector image was drawn this frame (MotionVectorView). fromUpscaled: FSR already made the
    // output-size picture in UpscaledImage (GENERAL layout); it is taken as it is, with the depth added for the next
    // frame's reflections, and the history restarts when the engine's own upscaler is used again.
    void Record(VkCommandBuffer cmd, const Mat4& viewProj, const Vec4& cameraDepth, bool reset, VkExtent2D internal,
                Vec2 jitter, bool withMotion, bool fromUpscaled = false);
    // Where an FSR upscaler writes its picture (rgba16f, output size, GENERAL layout).
    VkImage UpscaledImage() const { return m_upscaled.image; }
    VkImageView UpscaledView() const { return m_upscaled.view; }
    // Motion vectors of moving and skinned surfaces (rgba16f, output size; drawn at the internal size).
    VkImage MotionVectorImage() const { return m_motion.image; }
    VkImageView MotionVectorView() const { return m_motion.view; }
    VkImageView ResultView(uint32_t index) const { return m_history[index].view; }
    uint32_t LastResultIndex() const { return 1 - m_parity; }

    // Last frame's result for screen-space reflections: rgb = HDR colour, a = depth (GENERAL layout), the camera
    // it was drawn with, and whether one exists yet.
    VkImageView LastResultView() const { return m_history[1 - m_parity].view; }
    VkSampler LinearSampler() const { return m_linearSampler; }
    const Mat4& LastViewProj() const { return m_previousViewProj; }
    // This frame's camera reprojection (previous view-projection * inverse current), for the post effects.
    const Mat4& CurrentToPrevious() const { return m_currentToPrevious; }
    // The reprojection Record will use for this unjittered view-projection (for FSR, which runs before it).
    Mat4 ReprojectionFor(const Mat4& viewProj) const;
    bool HasLastResult() const { return m_historyValid; }

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    VulkanDevice* m_device = nullptr;
    VkSampler m_pointSampler = VK_NULL_HANDLE;
    VkSampler m_linearSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_sets[2] = {};  // [parity]: writes history[parity], reads history[1 - parity]

    VkExtent2D m_extent{};
    Image m_history[2];
    Image m_motion;
    Image m_upscaled;
    uint32_t m_parity = 0;
    bool m_historyValid = false;
    bool m_lastFromUpscaled = false;
    Mat4 m_previousViewProj = Mat4::Identity();
    Mat4 m_currentToPrevious = Mat4::Identity();
};

} // namespace Hephaestus
