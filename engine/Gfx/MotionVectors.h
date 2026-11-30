#pragma once

#include "../Core/Math.h"

#include <vulkan/vulkan.h>

#include <vector>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

/// One mesh drawn into the motion vectors this frame: something that moved since last frame, a skinned mesh, or a
/// transparent surface (reactive). Matrices are full clip transforms: `drawn` jittered (so the depth test matches
/// the scene), `current` and `previous` not.
struct MotionDraw {
    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
    Mat4 drawn;
    Mat4 current;
    Mat4 previous;
    bool skinned = false;
    VkDescriptorSet bones = VK_NULL_HANDLE;
    VkDescriptorSet previousBones = VK_NULL_HANDLE;
    bool reactive = false; ///< transparent: marks the pixel reactive without changing its motion
    int viewport = 0;      ///< index into the viewports given to Record (depth slices of view models)
};

/// Draws the motion vectors of moving, skinned and transparent meshes after the scene pass, depth-tested against the
/// scene's depth (read only), into the temporal resolve's motion image. Everything else moves only with the camera,
/// which the resolve works out from depth.
class MotionVectorPass {
public:
    bool Init(VulkanDevice* device, VkFormat depthFormat, VkDescriptorSetLayout boneSetLayout);
    void Shutdown();
    bool CreateSwapchainResources(const VulkanSwapchain& swapchain, VkImageView motionView);
    void DestroySwapchainResources();
    bool Ready() const { return m_rigid != VK_NULL_HANDLE; }

    /// Clears the motion image and draws `draws` at the internal size (`viewports`, scissor). Leaves it readable.
    void Record(VkCommandBuffer cmd, const std::vector<MotionDraw>& draws, const VkViewport* viewports, int viewportCount,
                VkRect2D scissor);

private:
    VkPipeline MakePipeline(bool skinned, bool reactive);

    VulkanDevice* m_device = nullptr;
    VkFormat m_depthFormat = VK_FORMAT_UNDEFINED;
    VkDescriptorSetLayout m_boneLayout = VK_NULL_HANDLE;
    VkRenderPass m_pass = VK_NULL_HANDLE;
    VkPipelineLayout m_rigidLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_skinnedLayout = VK_NULL_HANDLE;
    VkPipeline m_rigid = VK_NULL_HANDLE;
    VkPipeline m_skinned = VK_NULL_HANDLE;
    VkPipeline m_reactive = VK_NULL_HANDLE;
    VkFramebuffer m_framebuffer = VK_NULL_HANDLE;
    VkExtent2D m_extent{};
};

} // namespace Hephaestus
