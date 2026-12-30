#pragma once

#include "../Core/Math.h"
#include "VulkanBuffer.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <vector>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

/// One mesh drawn into the motion vectors: something that moved since last frame, a skinned mesh whose pose changed, or
/// a surface the temporal resolve must not trust its history for (reactive). Its rows hold where each copy is and was.
struct MotionDraw {
    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint32_t firstRow = 0;
    uint32_t rowCount = 1;
    VkDescriptorSet bones = VK_NULL_HANDLE;         ///< this frame's and last frame's pose; null: rigid
    VkDescriptorSet previousBones = VK_NULL_HANDLE;
    bool reactive = false; ///< marks the pixel reactive without changing its motion
    int viewport = 0;      ///< index into the viewports given to Record (depth slices of view models)
};

/// shaders/motion_vectors_common.glsl MotionRow
struct MotionRow {
    Mat4 model;
    Mat4 previousModel;
};

/// View-projections; `drawn` is jittered, so the depth test matches the scene.
struct MotionCamera {
    Mat4 drawn;
    Mat4 current;
    Mat4 previous;
};

// shortcut: cut-out materials' holes take the object's motion too (no material is read here); test their alpha when
// foliage in front of a moving background trails.
/// Draws the motion vectors of what moves by itself after the scene pass, depth-tested against the scene's depth.
/// Everything else moves only with the camera, which the readers work out from depth. The pass owns its image, which
/// only exists while something reads it (temporal accumulation, FSR 3.1, motion blur).
class MotionVectorPass {
public:
    /// rg = uv now - uv last frame, b = reactive, a = 1 where drawn. Null until Create.
    VkImageView View() const { return m_view; }

    /// The image and its framebuffer; the pipelines are made the first time. boneSetLayout: null without skinning.
    bool Create(VulkanDevice* device, const VulkanSwapchain& swapchain, VkDescriptorSetLayout boneSetLayout);
    /// Releases the image, keeping the pipelines. The GPU must be done with it.
    void Release();
    void Shutdown();

    /// Clears the motion image and draws `draws` at the drawn size (`viewports`, scissor). Leaves it readable. False
    /// when nothing was drawn (the image then holds an older frame).
    bool Record(VkCommandBuffer cmd, uint32_t imageIndex, const MotionCamera& camera, const std::vector<MotionRow>& rows,
                const std::vector<MotionDraw>& draws, const VkViewport* viewports, int viewportCount, VkRect2D scissor);

private:
    struct RowBuffer {
        VulkanBuffer buffer;
        void* mapped = nullptr;
        size_t capacity = 0; // rows
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    bool createPipelines(VkFormat depthFormat, VkDescriptorSetLayout boneSetLayout);
    VkPipeline makePipeline(bool skinned, bool reactive);
    bool writeRows(RowBuffer& target, const MotionCamera& camera, const std::vector<MotionRow>& rows);

    VulkanDevice* m_device = nullptr;
    VkRenderPass m_pass = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_rowLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_rigidLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_skinnedLayout = VK_NULL_HANDLE;
    VkPipeline m_rigid = VK_NULL_HANDLE;
    VkPipeline m_skinned = VK_NULL_HANDLE;
    VkPipeline m_reactive = VK_NULL_HANDLE;

    VkExtent2D m_extent{};
    VkImage m_image = VK_NULL_HANDLE;
    VmaAllocation m_allocation = VK_NULL_HANDLE;
    VkImageView m_view = VK_NULL_HANDLE;
    VkFramebuffer m_framebuffer = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    std::vector<RowBuffer> m_rows; // per swapchain image
};

} // namespace Hephaestus
