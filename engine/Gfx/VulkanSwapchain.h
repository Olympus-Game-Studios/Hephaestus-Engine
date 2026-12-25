#pragma once
#include <vulkan/vulkan.h>
#include <GLFW/glfw3.h>
#include <vector>
#include "vk_mem_alloc.h"
#include "NativeSurface.h"

VkSurfaceFormatKHR ChooseSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& available);
bool IsSrgbFormat(VkFormat format);

struct VulkanSwapchain {
    static constexpr uint32_t kSceneSubpass = 0;
    static constexpr uint32_t kOverlaySubpass = 1;
    /// The scene colour image's format, set before Init by a renderer that wants another (PrepareRendererTarget).
    VkFormat hdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

    VkDevice device{};
    VkPhysicalDevice physicalDevice{};
    VkSurfaceKHR surface{};
    VkExtent2D extent{};
    VkFormat format{};
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR; ///< chosen at creation, for diagnostics
    bool supportsCapture = false; // Surface permits TRANSFER_SRC on presentable images.
    VkSwapchainKHR swapchain{};
    std::vector<VkImage> images;
    std::vector<VkImageView> imageViews;
    VkRenderPass renderPass{};
    // Compatible with renderPass; used to split a frame around work on the HDR image (bloom).
    VkRenderPass sceneOnlyRenderPass{};
    VkRenderPass resumeRenderPass{};
    std::vector<VkFramebuffer> framebuffers;

    // Depth resources
    VmaAllocator allocator{};
    VkFormat depthFormat{};
    VkImage depthImage{};
    VmaAllocation depthAllocation{};
    VkImageView depthImageView{};

    VkImage hdrImage{};
    VmaAllocation hdrAllocation{};
    VkImageView hdrImageView{};

    // Legacy GLFW-based initialization (runtime/legacy editor path)
    void Init(VkPhysicalDevice phys, VkDevice dev, VkSurfaceKHR surf, GLFWwindow* window,
              VmaAllocator alloc, bool vsync = true);
    void Recreate(GLFWwindow* window);
    
    // Native surface initialization for Qt editor (no GLFW dependency)
    void InitFromNativeSurface(VkPhysicalDevice phys, VkDevice dev, VkSurfaceKHR surf, 
                               uint32_t width, uint32_t height, VmaAllocator alloc);
    /// False when nothing was recreated (zero size, or a surface that reports no extent while its window hides).
    bool RecreateFromNativeSurface(uint32_t width, uint32_t height);
    
    void Cleanup();
    
private:
    // Internal initialization shared by both paths
    void initInternal(uint32_t width, uint32_t height);
    bool m_vsync = true;
};
