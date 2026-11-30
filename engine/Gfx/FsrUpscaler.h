#pragma once

#include "../Core/Math.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

class TemporalResolve;

// AMD FidelityFX Super Resolution as the upscaler between the scene pass and the temporal resolve
// (extern/FidelityFX-SDK). Both write the output-size picture into TemporalResolve::UpscaledImage, which the resolve
// then takes as it is.
// - FSR 1 (spatial): the shaders are compiled into the engine (shaders/fsr1.comp), so it works on every GPU.
// - FSR 3.1 (temporal): AMD's signed FidelityFX API runtime, amd_fidelityfx_vk.dll beside the executable, loaded when
//   present (Windows). Without it FSR 3.1 is unavailable and callers fall back to the engine's upscaler.
class FsrUpscaler {
public:
    bool Init(VulkanDevice* device);
    void Shutdown();

    bool CreateSwapchainResources(const VulkanSwapchain& swapchain, const TemporalResolve& temporal);
    void DestroySwapchainResources();

    // AMD's runtime is loaded and FSR 3.1 has not failed here.
    bool Fsr3Available() const { return m_functions != nullptr && m_inputsSet != VK_NULL_HANDLE && m_fsr3Failures == 0; }

    // The scene (HDR, SHADER_READ_ONLY, drawn at `internal` at its top left) upscaled and sharpened.
    void RecordFsr1(VkCommandBuffer cmd, VkExtent2D internal);
    // The scene drawn at `internal` with `jitter` (internal pixels, as the picture moved). currentToPrevious is the
    // unjittered reprojection (TemporalResolve::ReprojectionFor); withMotion: the motion pass drew this frame.
    // False when FSR 3.1 is unavailable or its dispatch failed (nothing was written).
    bool RecordFsr3(VkCommandBuffer cmd, VkExtent2D internal, Vec2 jitter, const Mat4& currentToPrevious, bool withMotion,
                    bool reset, float frameMs, const Vec4& cameraDepth, float verticalFovRadians);

    // How many jitter positions FSR 3.1 wants for this ratio (Halton 2, 3), at least 8.
    static uint32_t JitterPhaseCount(uint32_t renderWidth, uint32_t displayWidth);

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    bool CreateImage(Image& image, VkFormat format);
    void Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet set,
                  const void* push, uint32_t pushSize, VkExtent2D size);
    bool CreateFsr3Context();

    VulkanDevice* m_device = nullptr;
    VkSampler m_linearSampler = VK_NULL_HANDLE;
    VkSampler m_pointSampler = VK_NULL_HANDLE;

    // FSR 1: one pipeline, three passes (map, upscale, sharpen and map back).
    VkDescriptorSetLayout m_fsr1SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_fsr1Layout = VK_NULL_HANDLE;
    VkPipeline m_fsr1Pipeline = VK_NULL_HANDLE;
    VkDescriptorSet m_fsr1Sets[3] = {};

    // FSR 3.1 inputs pass and the runtime.
    VkDescriptorSetLayout m_inputsSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_inputsLayout = VK_NULL_HANDLE;
    VkPipeline m_inputsPipeline = VK_NULL_HANDLE;
    VkDescriptorSet m_inputsSet = VK_NULL_HANDLE;
    void* m_library = nullptr;  // HMODULE
    void* m_functions = nullptr; // ffxFunctions
    void* m_fsr3Context = nullptr;
    uint32_t m_fsr3Failures = 0;

    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkExtent2D m_extent{};
    VkImage m_scene = VK_NULL_HANDLE;
    VkImage m_upscaled = VK_NULL_HANDLE;
    Image m_mapped;   // FSR 1: the scene through the reversible tone map
    Image m_easu;     // FSR 1: upscaled, before sharpening
    Image m_depth;    // FSR 3.1 inputs
    Image m_motion;
    Image m_reactive;
};

} // namespace Hephaestus
