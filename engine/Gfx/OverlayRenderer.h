#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>

class VulkanDevice;

namespace Hephaestus {

class IOverlayRenderer {
public:
    virtual ~IOverlayRenderer() = default;

    virtual bool Init(VulkanDevice* device, VkRenderPass renderPass, uint32_t subpass, VkFormat swapchainFormat,
                      const VkExtent2D& extent, uint32_t swapchainImageCount) = 0;
    virtual void OnSwapchainRecreated(VkRenderPass renderPass, uint32_t subpass, VkFormat swapchainFormat,
                                      const VkExtent2D& extent, uint32_t swapchainImageCount) = 0;
    virtual void OnSwapchainDestroyed() = 0;
    virtual void Shutdown() = 0;
    virtual void SetProjectRoot(const std::string& projectRoot) = 0;

    virtual bool HasDrawCommands() const = 0;
    virtual void PrepareFrame() = 0;
    virtual void RecordUploads(VkCommandBuffer cmd) = 0;
    virtual void RecordDraw(VkCommandBuffer cmd, uint32_t imageIndex) = 0;
    virtual void ClearDrawCommands() = 0;

    virtual void SetExternalImage(const std::string& imageId, VkImage image, VkImageView view, VkSampler sampler,
                                  uint32_t width, uint32_t height) = 0;
    virtual void RemoveExternalImage(const std::string& imageId) = 0;

    /// Draws the new picture of the off-screen UI render target `imageId` (a `ui` RenderTargetRequest) into
    /// `framebuffer`: a pass of `renderPass` (colour cleared to transparent, plus depth) begun and ended here, outside
    /// any other pass. Prepared by PrepareFrame, which runs whenever HasDrawCommands is true (it is while a UI target
    /// exists). Returns false, recording nothing, when the target has nothing new since it was last drawn.
    /// `redraw`: the image was (re)made and lost its picture, so the last one is drawn again from the next frame.
    virtual bool RecordTarget(VkCommandBuffer cmd, uint32_t imageIndex, const std::string& imageId,
                              VkRenderPass renderPass, VkFramebuffer framebuffer, uint32_t width, uint32_t height,
                              bool redraw) = 0;
};

} // namespace Hephaestus
