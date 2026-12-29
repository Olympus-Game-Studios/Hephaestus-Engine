#include "FsrUpscaler.h"

#include "ProbeGpuUtil.h"
#include "RenderProfiling.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <ffx_api/ffx_api_loader.h>
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>
#endif

namespace Hephaestus {

namespace {

constexpr VkFormat kPictureFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr float kSharpenStops = 0.2f; // RCAS: AMD's default; 0 is the sharpest

struct Fsr1Push {
    Vec4 inSize;
    Vec4 outSize;
};

struct InputsPush {
    Mat4 currentToPrevious;
    Vec4 frame;
};

VkPipeline MakePipeline(VkDevice device, const char* shader, VkPipelineLayout layout) {
    VkShaderModule module = ProbeGpu::LoadShader(device, shader);
    if (!module) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main",
                  nullptr};
    info.layout = layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (CreateComputePipelinesCounted(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(device, module, nullptr);
    return pipeline;
}

bool MakeLayout(VkDevice device, const VkDescriptorSetLayoutBinding* bindings, uint32_t count, uint32_t pushSize,
                VkDescriptorSetLayout& setLayout, VkPipelineLayout& layout) {
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = count;
    info.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &info, nullptr, &setLayout) != VK_SUCCESS) return false;
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &setLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    return vkCreatePipelineLayout(device, &pl, nullptr, &layout) == VK_SUCCESS;
}

void WriteImages(VkDevice device, VkDescriptorSet set, std::initializer_list<VkDescriptorImageInfo> infos,
                 std::initializer_list<VkDescriptorType> types) {
    VkWriteDescriptorSet writes[8] = {};
    uint32_t b = 0;
    auto type = types.begin();
    for (const VkDescriptorImageInfo& info : infos) {
        writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[b].dstSet = set;
        writes[b].dstBinding = b;
        writes[b].descriptorCount = 1;
        writes[b].descriptorType = *type++;
        writes[b].pImageInfo = &info;
        ++b;
    }
    vkUpdateDescriptorSets(device, b, writes, 0, nullptr);
}

void ComputeBarrier(VkCommandBuffer cmd) {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

#ifdef _WIN32
FfxApiResource Resource(VkImage image, VkFormat format, VkExtent2D extent, uint32_t usage, uint32_t state) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {extent.width, extent.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.usage = usage;
    return ffxApiGetResourceVK(reinterpret_cast<void*>(image), ffxApiGetImageResourceDescriptionVK(image, info, 0), state);
}

// AMD's runtime asks the device for vkGetBufferMemoryRequirements2KHR, which a Vulkan 1.1+ device only has under its
// core name unless the extension was enabled: give it that.
PFN_vkVoidFunction VKAPI_CALL DeviceProcAddr(VkDevice device, const char* name) {
    if (PFN_vkVoidFunction function = vkGetDeviceProcAddr(device, name)) return function;
    std::string core(name);
    if (core.size() > 3 && core.compare(core.size() - 3, 3, "KHR") == 0) {
        core.resize(core.size() - 3);
        return vkGetDeviceProcAddr(device, core.c_str());
    }
    return nullptr;
}

void LogFfx(uint32_t type, const wchar_t* message) {
    std::wcerr << L"[FSR] " << (type == FFX_API_MESSAGE_TYPE_ERROR ? L"error: " : L"") << message << L"\n";
}
#endif

} // namespace

uint32_t FsrUpscaler::JitterPhaseCount(uint32_t renderWidth, uint32_t displayWidth) {
    const float ratio = static_cast<float>(std::max(1u, displayWidth)) / static_cast<float>(std::max(1u, renderWidth));
    return std::max(8u, static_cast<uint32_t>(std::ceil(8.0f * ratio * ratio)));
}

bool FsrUpscaler::Fsr3Installed() {
#ifdef _WIN32
    static const bool installed = SearchPathW(nullptr, L"amd_fidelityfx_vk.dll", nullptr, 0, nullptr, nullptr) != 0;
    return installed;
#else
    return false;
#endif
}

bool FsrUpscaler::createFsr1Pipeline() {
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    if (!MakeLayout(m_device->device, bindings, 2, sizeof(Fsr1Push), m_fsr1SetLayout, m_fsr1Layout)) return false;
    m_fsr1Pipeline = MakePipeline(m_device->device, "fsr1.comp.spv", m_fsr1Layout);
    return m_fsr1Pipeline != VK_NULL_HANDLE;
}

// AMD's runtime and the pass that makes its inputs, which needs r8 and rg16f storage images.
bool FsrUpscaler::startFsr3() {
#ifdef _WIN32
    if (m_functions) return true;
    if (!m_device->SupportsStorageImageExtendedFormats()) return false;
    const VkDescriptorSetLayoutBinding inputs[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    if (!MakeLayout(m_device->device, inputs, 5, sizeof(InputsPush), m_inputsSetLayout, m_inputsLayout)) return false;
    m_inputsPipeline = MakePipeline(m_device->device, "fsr3_inputs.comp.spv", m_inputsLayout);
    if (!m_inputsPipeline) return false;
    HMODULE library = LoadLibraryW(L"amd_fidelityfx_vk.dll");
    if (!library) {
        std::cout << "[FSR] amd_fidelityfx_vk.dll not found: FSR 3.1 is unavailable\n";
        return false;
    }
    auto* functions = new ffxFunctions{};
    ffxLoadFunctions(functions, library);
    if (!functions->CreateContext || !functions->Dispatch || !functions->DestroyContext) {
        delete functions;
        FreeLibrary(library);
        return false;
    }
    m_library = library;
    m_functions = functions;
    return true;
#else
    return false;
#endif
}

bool FsrUpscaler::CreateImage(Image& image, VkFormat format) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {m_extent.width, m_extent.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    alloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT; // screen-sized: a shared block would leave more unused
    if (vmaCreateImage(m_device->allocator, &info, &alloc, &image.image, &image.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(m_device->device, &view, nullptr, &image.view) == VK_SUCCESS;
}

bool FsrUpscaler::Create(VulkanDevice* device, FsrMode mode, const VulkanSwapchain& swapchain,
                         const PictureView (&inputs)[kInputs], VkImageView motionVectors) {
    Release();
    m_device = device;
    VkDevice vk = device->device;
    if (mode == FsrMode::Off) return true;
    if (!m_linearSampler) {
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(vk, &sampler, nullptr, &m_linearSampler) != VK_SUCCESS) return false;
        sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
        if (vkCreateSampler(vk, &sampler, nullptr, &m_pointSampler) != VK_SUCCESS) return false;
    }
    const bool fsr3 = mode == FsrMode::Fsr3;
    if (fsr3 && !startFsr3()) {
        m_fsr3Failed = true;
        return false;
    }
    if (!fsr3 && !m_fsr1Pipeline && !createFsr1Pipeline()) return false;

    m_extent = swapchain.extent;
    m_scene = swapchain.hdrImage;
    m_sceneFormat = swapchain.hdrFormat;
    const bool made = CreateImage(m_output, kPictureFormat) &&
                      (fsr3 ? CreateImage(m_depth, VK_FORMAT_R32_SFLOAT) && CreateImage(m_motion, VK_FORMAT_R16G16_SFLOAT) &&
                                  CreateImage(m_reactive, VK_FORMAT_R8_UNORM)
                            : CreateImage(m_mapped, kPictureFormat) && CreateImage(m_easu, kPictureFormat));
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 5},
    };
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 5;
    pool.poolSizeCount = 2;
    pool.pPoolSizes = sizes;
    if (!made || vkCreateDescriptorPool(vk, &pool, nullptr, &m_pool) != VK_SUCCESS) {
        Release();
        return false;
    }
    auto allocate = [&](VkDescriptorSetLayout layout, VkDescriptorSet& set) {
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool = m_pool;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &layout;
        return vkAllocateDescriptorSets(vk, &alloc, &set) == VK_SUCCESS;
    };
    constexpr VkDescriptorType sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, storage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    bool sets = true;
    if (fsr3) {
        sets = allocate(m_inputsSetLayout, m_inputsSet);
        if (sets) {
            WriteImages(vk, m_inputsSet,
                        {{m_pointSampler, swapchain.depthImageView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
                         {m_pointSampler, motionVectors, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                         {VK_NULL_HANDLE, m_depth.view, VK_IMAGE_LAYOUT_GENERAL},
                         {VK_NULL_HANDLE, m_motion.view, VK_IMAGE_LAYOUT_GENERAL},
                         {VK_NULL_HANDLE, m_reactive.view, VK_IMAGE_LAYOUT_GENERAL}},
                        {sampled, sampled, storage, storage, storage});
        }
    } else {
        // Map: an input -> mapped. Upscale: mapped (linear, for the gathers) -> easu. Sharpen: easu -> output.
        for (uint32_t i = 0; i < kInputs && sets; ++i) {
            if (!inputs[i].view) continue;
            sets = allocate(m_fsr1SetLayout, m_mapSets[i]);
            if (sets) {
                WriteImages(vk, m_mapSets[i],
                            {{m_pointSampler, inputs[i].view, inputs[i].layout}, {VK_NULL_HANDLE, m_mapped.view, VK_IMAGE_LAYOUT_GENERAL}},
                            {sampled, storage});
            }
        }
        sets = sets && allocate(m_fsr1SetLayout, m_easuSet) && allocate(m_fsr1SetLayout, m_rcasSet);
        if (sets) {
            WriteImages(vk, m_easuSet,
                        {{m_linearSampler, m_mapped.view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, m_easu.view, VK_IMAGE_LAYOUT_GENERAL}},
                        {sampled, storage});
            WriteImages(vk, m_rcasSet,
                        {{m_pointSampler, m_easu.view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, m_output.view, VK_IMAGE_LAYOUT_GENERAL}},
                        {sampled, storage});
        }
    }
    if (!sets) {
        Release();
        return false;
    }
    ProbeGpu::SubmitOnce(device, [&](VkCommandBuffer cmd) {
        for (Image* image : {&m_output, &m_mapped, &m_easu, &m_depth, &m_motion, &m_reactive}) {
            if (!image->image) continue;
            VkImageMemoryBarrier toGeneral{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            toGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            toGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            toGeneral.srcQueueFamilyIndex = toGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toGeneral.image = image->image;
            toGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                                 nullptr, 1, &toGeneral);
        }
    });
    if (fsr3 && !createFsr3Context()) {
        std::cerr << "[FSR] Could not create the FSR 3.1 context; using the engine's upscaler\n";
        m_fsr3Failed = true;
        Release();
        return false;
    }
    m_mode = mode;
    return true;
}

bool FsrUpscaler::createFsr3Context() {
#ifdef _WIN32
    auto* functions = static_cast<ffxFunctions*>(m_functions);
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.vkDevice = m_device->device;
    backend.vkPhysicalDevice = m_device->physicalDevice;
    backend.vkDeviceProcAddr = &DeviceProcAddr;
    ffxCreateContextDescUpscale desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.header.pNext = &backend.header;
    // The engine's depth runs 0 (near) to 1 (far) with a finite far plane; exposure is applied later, at the tone map.
    desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION;
    desc.maxRenderSize = {m_extent.width, m_extent.height};
    desc.maxUpscaleSize = {m_extent.width, m_extent.height};
    desc.fpMessage = &LogFfx;
    ffxContext context = nullptr;
    if (functions->CreateContext(&context, &desc.header, nullptr) != FFX_API_RETURN_OK) return false;
    m_fsr3Context = context;
    return true;
#else
    return false;
#endif
}

void FsrUpscaler::Release() {
    if (!m_device) return;
#ifdef _WIN32
    if (m_fsr3Context) {
        ffxContext context = m_fsr3Context;
        static_cast<ffxFunctions*>(m_functions)->DestroyContext(&context, nullptr);
        m_fsr3Context = nullptr;
    }
#endif
    for (Image* image : {&m_output, &m_mapped, &m_easu, &m_depth, &m_motion, &m_reactive}) {
        if (image->view) vkDestroyImageView(m_device->device, image->view, nullptr);
        if (image->image) vmaDestroyImage(m_device->allocator, image->image, image->allocation);
        *image = Image{};
    }
    if (m_pool) vkDestroyDescriptorPool(m_device->device, m_pool, nullptr);
    m_pool = VK_NULL_HANDLE;
    m_inputsSet = VK_NULL_HANDLE;
    for (VkDescriptorSet& set : m_mapSets) set = VK_NULL_HANDLE;
    m_easuSet = m_rcasSet = VK_NULL_HANDLE;
    m_mode = FsrMode::Off;
}

void FsrUpscaler::Shutdown() {
    if (!m_device) return;
    Release();
    VkDevice device = m_device->device;
    for (VkPipeline pipeline : {m_fsr1Pipeline, m_inputsPipeline}) {
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    }
    for (VkPipelineLayout layout : {m_fsr1Layout, m_inputsLayout}) {
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    }
    for (VkDescriptorSetLayout layout : {m_fsr1SetLayout, m_inputsSetLayout}) {
        if (layout) vkDestroyDescriptorSetLayout(device, layout, nullptr);
    }
    for (VkSampler sampler : {m_linearSampler, m_pointSampler}) {
        if (sampler) vkDestroySampler(device, sampler, nullptr);
    }
#ifdef _WIN32
    delete static_cast<ffxFunctions*>(m_functions);
    if (m_library) FreeLibrary(static_cast<HMODULE>(m_library));
#endif
    *this = FsrUpscaler{};
}

void FsrUpscaler::Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet set,
                           const void* push, uint32_t pushSize, VkExtent2D size) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize, push);
    CountDispatch();
    vkCmdDispatch(cmd, (size.width + 7) / 8, (size.height + 7) / 8, 1);
}

void FsrUpscaler::RecordFsr1(VkCommandBuffer cmd, uint32_t input, VkExtent2D internal) {
    const VkDescriptorSet sets[3] = {m_mapSets[input], m_easuSet, m_rcasSet};
    const Vec4 inSize(static_cast<float>(internal.width), static_cast<float>(internal.height), static_cast<float>(m_extent.width),
                      static_cast<float>(m_extent.height));
    for (uint32_t pass = 0; pass < 3; ++pass) {
        ComputeBarrier(cmd);
        const Fsr1Push push{inSize, Vec4(static_cast<float>(m_extent.width), static_cast<float>(m_extent.height),
                                         static_cast<float>(pass), kSharpenStops)};
        Dispatch(cmd, m_fsr1Pipeline, m_fsr1Layout, sets[pass], &push, sizeof(push), pass == 0 ? internal : m_extent);
    }
    ComputeBarrier(cmd);
}

bool FsrUpscaler::RecordFsr3(VkCommandBuffer cmd, VkExtent2D internal, Vec2 jitter, const Mat4& currentToPrevious, bool withMotion,
                             bool reset, float frameMs, const Vec4& cameraDepth, float verticalFovRadians) {
#ifdef _WIN32
    if (m_mode != FsrMode::Fsr3) return false;
    ComputeBarrier(cmd);
    const InputsPush push{currentToPrevious, Vec4(static_cast<float>(internal.width), static_cast<float>(internal.height),
                                                  withMotion ? 1.0f : 0.0f, 0.0f)};
    Dispatch(cmd, m_inputsPipeline, m_inputsLayout, m_inputsSet, &push, sizeof(push), internal);
    ComputeBarrier(cmd);

    constexpr VkImageUsageFlags kStorage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ffxDispatchDescUpscale desc{};
    desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    desc.commandList = cmd;
    desc.color = Resource(m_scene, m_sceneFormat, m_extent, VK_IMAGE_USAGE_SAMPLED_BIT, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    desc.depth = Resource(m_depth.image, VK_FORMAT_R32_SFLOAT, m_extent, kStorage, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    desc.motionVectors = Resource(m_motion.image, VK_FORMAT_R16G16_SFLOAT, m_extent, kStorage, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    desc.reactive = Resource(m_reactive.image, VK_FORMAT_R8_UNORM, m_extent, kStorage, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    desc.output = Resource(m_output.image, kPictureFormat, m_extent, kStorage, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    // The engine's jitter is how far the picture moved, in drawn pixels (y down), which is what FSR takes.
    desc.jitterOffset = {jitter.x, jitter.y};
    desc.motionVectorScale = {static_cast<float>(internal.width), static_cast<float>(internal.height)};
    desc.renderSize = {internal.width, internal.height};
    desc.upscaleSize = {m_extent.width, m_extent.height};
    desc.enableSharpening = false;
    desc.frameTimeDelta = std::clamp(frameMs, 1.0f, 100.0f);
    desc.preExposure = 1.0f;
    desc.reset = reset;
    desc.cameraNear = cameraDepth.x;
    desc.cameraFar = cameraDepth.y;
    desc.cameraFovAngleVertical = verticalFovRadians;
    desc.viewSpaceToMetersFactor = 1.0f;
    ffxContext context = m_fsr3Context;
    if (static_cast<ffxFunctions*>(m_functions)->Dispatch(&context, &desc.header) != FFX_API_RETURN_OK) {
        std::cerr << "[FSR] FSR 3.1 dispatch failed; using the engine's upscaler\n";
        m_fsr3Failed = true;
        return false;
    }
    ComputeBarrier(cmd);
    return true;
#else
    (void)cmd, (void)internal, (void)jitter, (void)currentToPrevious, (void)withMotion, (void)reset, (void)frameMs,
        (void)cameraDepth, (void)verticalFovRadians;
    return false;
#endif
}

} // namespace Hephaestus
