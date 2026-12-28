#pragma once

#include "../Core/Math.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>

class VulkanDevice;
struct VulkanSwapchain;

namespace Hephaestus {

enum class FsrMode { Off, Fsr1, Fsr3 };

/// A picture on its way from the scene pass to the tone map.
struct PictureView {
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
};

// AMD FidelityFX Super Resolution between the scene pass and the tone map (extern/FidelityFX-SDK). Its images only exist
// for the version in use.
// - FSR 1 (spatial): the shaders are compiled into the engine (shaders/fsr1.comp), so it works on every GPU.
// - FSR 3.1 (temporal, replaces the engine's accumulation): AMD's signed FidelityFX API runtime, amd_fidelityfx_vk.dll
//   beside the executable, loaded the first time it is chosen (Windows). Without it callers use the engine's upscaler.
class FsrUpscaler {
public:
    static constexpr uint32_t kInputs = 3;

    /// Images, pipelines and, for FSR 3.1, AMD's runtime. inputs: the pictures RecordFsr1 can be given (views may be
    /// null). motionVectors: MotionVectorPass::View(). False leaves it off.
    bool Create(VulkanDevice* device, FsrMode mode, const VulkanSwapchain& swapchain, const PictureView (&inputs)[kInputs],
                VkImageView motionVectors);
    /// Releases the images and the FSR 3.1 context, keeping the pipelines. The GPU must be done with them.
    void Release();
    void Shutdown();

    FsrMode Mode() const { return m_mode; }
    /// AMD's runtime is beside the executable (or where Windows looks for it).
    static bool Fsr3Installed();
    /// FSR 3.1 could not start or failed here: do not choose it again.
    bool Fsr3Failed() const { return m_fsr3Failed; }
    /// The upscaled picture (rgba16f, output size, GENERAL layout).
    VkImageView OutputView() const { return m_output.view; }

    // inputs[input], drawn at `internal` at its top left, upscaled and sharpened.
    void RecordFsr1(VkCommandBuffer cmd, uint32_t input, VkExtent2D internal);
    // The scene drawn at `internal` with `jitter` (internal pixels, as the picture moved). currentToPrevious is the
    // unjittered reprojection; withMotion: the motion pass drew this frame. False when the dispatch failed (nothing was
    // written).
    bool RecordFsr3(VkCommandBuffer cmd, VkExtent2D internal, Vec2 jitter, const Mat4& currentToPrevious, bool withMotion,
                    bool reset, float frameMs, const Vec4& cameraDepth, float verticalFovRadians);

    // How many jitter positions a temporal upscaler wants for this ratio (Halton 2, 3): 8 at full size.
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
    bool createFsr1Pipeline();
    bool startFsr3();
    bool createFsr3Context();

    FsrMode m_mode = FsrMode::Off;
    bool m_fsr3Failed = false;
    VulkanDevice* m_device = nullptr;
    VkSampler m_linearSampler = VK_NULL_HANDLE;
    VkSampler m_pointSampler = VK_NULL_HANDLE;

    // FSR 1: one pipeline, three passes (map, upscale, sharpen and map back).
    VkDescriptorSetLayout m_fsr1SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_fsr1Layout = VK_NULL_HANDLE;
    VkPipeline m_fsr1Pipeline = VK_NULL_HANDLE;
    VkDescriptorSet m_mapSets[kInputs] = {};
    VkDescriptorSet m_easuSet = VK_NULL_HANDLE;
    VkDescriptorSet m_rcasSet = VK_NULL_HANDLE;

    // FSR 3.1 inputs pass and the runtime.
    VkDescriptorSetLayout m_inputsSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_inputsLayout = VK_NULL_HANDLE;
    VkPipeline m_inputsPipeline = VK_NULL_HANDLE;
    VkDescriptorSet m_inputsSet = VK_NULL_HANDLE;
    void* m_library = nullptr;  // HMODULE
    void* m_functions = nullptr; // ffxFunctions
    void* m_fsr3Context = nullptr;

    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkExtent2D m_extent{};
    VkImage m_scene = VK_NULL_HANDLE;
    VkFormat m_sceneFormat = VK_FORMAT_UNDEFINED;
    Image m_output;
    Image m_mapped;   // FSR 1: the scene through the reversible tone map
    Image m_easu;     // FSR 1: upscaled, before sharpening
    Image m_depth;    // FSR 3.1 inputs
    Image m_motion;
    Image m_reactive;
};

} // namespace Hephaestus
