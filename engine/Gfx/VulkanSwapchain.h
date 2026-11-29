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
    static constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

    VkDevice device{};
    VkPhysicalDevice physicalDevice{};
    VkSurfaceKHR surface{};
    VkExtent2D extent{};
    VkFormat format{};
    bool supportsCapture = false; // Surface permits TRANSFER_SRC on presentable images.
    bool supportsCopyInto = false; // Surface permits TRANSFER_DST on presentable images.
    VkSwapchainKHR swapchain{};
    std::vector<VkImage> images;
    std::vector<VmaAllocation> imageAllocations; // Offscreen only: the colour images are ours.
    std::vector<VkImageView> imageViews;
    VkRenderPass renderPass{};  // loads HDR + depth, tone maps and draws overlays; pipelines are built against it
    VkRenderPass scenePass{};   // same layout (compatible): clears and draws the scene, keeps HDR + depth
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
    void RecreateFromNativeSurface(uint32_t width, uint32_t height);

    // Offscreen frame target with the same attachments and compatible render passes as a swapchain, so the frame
    // renderer's pipelines draw into it. Colour images end each pass as colour attachments; nothing is presented.
    void InitOffscreen(VkPhysicalDevice phys, VkDevice dev, VmaAllocator alloc, VkFormat colorFormat,
                       uint32_t width, uint32_t height, uint32_t imageCount);
    
    void Cleanup();
    
private:
    // Internal initialization shared by both paths
    void initInternal(uint32_t width, uint32_t height);
    // Image views, depth, HDR, render passes and framebuffers for the colour images already in `images`.
    void createFrameResources(VkImageLayout colorFinalLayout);
    bool m_vsync = true;
};
