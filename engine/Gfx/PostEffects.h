#pragma once

#include "../Core/Math.h"
#include "FsrUpscaler.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

/// Depth of field and motion blur from the active camera's lens, before tone mapping (shaders/post_effects.comp). Two
/// compute steps: depth of field into a middle image, then motion blur into the output the tone map reads. The images
/// only exist while a camera asks for either.
class PostEffects {
public:
    struct Settings {
        bool depthOfField = false;
        float cocScale = 0.0f;      ///< blur circle in output pixels at infinity
        float focusDistance = 10.0f;
        float maxRadius = 12.0f;    ///< output pixels
        bool motionBlur = false;
        float shutter = 0.5f;       ///< fraction of a frame the shutter is open (shutter angle / 360)
        float maxBlur = 32.0f;      ///< output pixels
    };

    static constexpr uint32_t kInputs = 4;

    /// inputs: the pictures Record can be given (views may be null). motionVectors: MotionVectorPass::View(), or null.
    bool Create(VulkanDevice* device, const VulkanSwapchain& swapchain, const PictureView (&inputs)[kInputs],
                VkImageView motionVectors);
    /// Releases the images, keeping the pipeline. The GPU must be done with them.
    void Release();
    void Shutdown();
    bool Exists() const { return m_blurSet != VK_NULL_HANDLE; }

    struct Frame {
        Mat4 currentToPrevious;  // unjittered previous view-projection * inverse(current)
        Vec4 cameraDepth;        // near, far, 1 = perspective
        VkExtent2D picture{};    // the part of the input that holds the picture; the output covers the same
        VkExtent2D drawn{};      // the size the depth and the motion vectors were drawn at
        bool withMotion = false; // the motion vector pass drew this frame
    };
    /// Reads inputs[input], writes OutputView (GENERAL).
    void Record(VkCommandBuffer cmd, uint32_t input, const Settings& settings, const Frame& frame);
    VkImageView OutputView() const { return m_output.view; }

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    bool createPipeline();
    bool MakeImage(Image& image);

    VulkanDevice* m_device = nullptr;
    VkSampler m_sampler = VK_NULL_HANDLE;
    VkSampler m_pointSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_dofSets[kInputs] = {};    // an input -> middle
    VkDescriptorSet m_blurSet = VK_NULL_HANDLE; // middle -> output
    VkExtent2D m_extent{};
    Image m_middle;
    Image m_output;
};

} // namespace Hephaestus
