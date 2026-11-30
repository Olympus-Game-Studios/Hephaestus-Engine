#pragma once

#include "../Core/Math.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

class VulkanDevice;

namespace Hephaestus {

class TemporalResolve;

/// Depth of field and motion blur on the temporal result, before tone mapping (shaders/post_effects.comp). Two
/// compute steps: depth of field into a middle image, then motion blur into the output the tone map reads.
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

    bool Init(VulkanDevice* device);
    void Shutdown();
    bool CreateSwapchainResources(VkExtent2D extent, const TemporalResolve& temporal);
    void DestroySwapchainResources();

    /// Reads temporal history image `historyIndex`, writes OutputView (GENERAL). currentToPrevious and cameraDepth
    /// as the temporal resolve's; internalScale = internal size / output size.
    void Record(VkCommandBuffer cmd, uint32_t historyIndex, const Settings& settings, const Mat4& currentToPrevious,
                const Vec4& cameraDepth, Vec2 internalScale);
    VkImageView OutputView() const { return m_output.view; }
    VkSampler Sampler() const { return m_sampler; }

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    bool MakeImage(Image& image);

    VulkanDevice* m_device = nullptr;
    VkSampler m_sampler = VK_NULL_HANDLE;
    VkSampler m_pointSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_dofSets[2] = {};   // history image -> middle
    VkDescriptorSet m_blurSet = VK_NULL_HANDLE; // middle -> output
    VkExtent2D m_extent{};
    Image m_middle;
    Image m_output;
};

} // namespace Hephaestus
