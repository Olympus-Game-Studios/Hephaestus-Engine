#include "PostEffects.h"

#include "ProbeGpuUtil.h"
#include "RenderProfiling.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

namespace Hephaestus {
namespace {

struct Push {
    Mat4 currentToPrevious;
    Vec4 lens;
    Vec4 motion;
    Vec4 cameraDepth;
    Vec4 sizes;
};
constexpr VkFormat kPictureFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

} // namespace

bool PostEffects::createPipeline()
{
    VulkanDevice* device = m_device;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device->device, &sampler, nullptr, &m_sampler) != VK_SUCCESS) return false;
    sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(device->device, &sampler, nullptr, &m_pointSampler) != VK_SUCCESS) return false;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.bindingCount = 4;
    layout.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device->device, &layout, nullptr, &m_setLayout) != VK_SUCCESS) return false;
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &m_setLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device->device, &pl, nullptr, &m_pipelineLayout) != VK_SUCCESS) return false;
    VkShaderModule module = ProbeGpu::LoadShader(device->device, "post_effects.comp.spv");
    if (!module) return false;
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
    info.layout = m_pipelineLayout;
    const VkResult result = CreateComputePipelinesCounted(device->device, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipeline);
    vkDestroyShaderModule(device->device, module, nullptr);
    return result == VK_SUCCESS;
}

bool PostEffects::MakeImage(Image& out)
{
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = kPictureFormat;
    image.extent = {m_extent.width, m_extent.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    alloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT; // screen-sized: a shared block would leave more unused
    if (vmaCreateImage(m_device->allocator, &image, &alloc, &out.image, &out.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = out.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = kPictureFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(m_device->device, &view, nullptr, &out.view) == VK_SUCCESS;
}

bool PostEffects::Create(VulkanDevice* device, const VulkanSwapchain& swapchain, const PictureView (&inputs)[kInputs],
                         VkImageView motionVectors)
{
    Release();
    m_device = device;
    if (!m_pipeline && !createPipeline()) {
        Shutdown();
        return false;
    }
    m_extent = swapchain.extent;
    if (!MakeImage(m_middle) || !MakeImage(m_output)) {
        Release();
        return false;
    }
    ProbeGpu::SubmitOnce(m_device, [&](VkCommandBuffer cmd) {
        for (Image* image : {&m_middle, &m_output}) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image->image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                                 nullptr, 1, &b);
        }
    });
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * (kInputs + 1)},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kInputs + 1}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = kInputs + 1;
    pool.poolSizeCount = 2;
    pool.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(m_device->device, &pool, nullptr, &m_pool) != VK_SUCCESS) {
        Release();
        return false;
    }
    const VkDescriptorImageInfo depth{m_pointSampler, swapchain.depthImageView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    // Without motion vectors the shader never reads that binding; the depth fills it.
    const VkDescriptorImageInfo motion =
        motionVectors ? VkDescriptorImageInfo{m_pointSampler, motionVectors, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL} : depth;
    auto makeSet = [&](const PictureView& input, VkImageView output) {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool = m_pool;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &m_setLayout;
        if (vkAllocateDescriptorSets(m_device->device, &alloc, &set) != VK_SUCCESS) return VkDescriptorSet(VK_NULL_HANDLE);
        const VkDescriptorImageInfo source{m_sampler, input.view, input.layout};
        const VkDescriptorImageInfo target{VK_NULL_HANDLE, output, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[4] = {};
        const VkDescriptorImageInfo* infos[4] = {&source, &motion, &target, &depth};
        for (uint32_t b = 0; b < 4; ++b) {
            writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[b].dstSet = set;
            writes[b].dstBinding = b;
            writes[b].descriptorCount = 1;
            writes[b].descriptorType = b == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[b].pImageInfo = infos[b];
        }
        vkUpdateDescriptorSets(m_device->device, 4, writes, 0, nullptr);
        return set;
    };
    bool ok = true;
    for (uint32_t i = 0; i < kInputs; ++i) {
        if (inputs[i].view) ok &= (m_dofSets[i] = makeSet(inputs[i], m_middle.view)) != VK_NULL_HANDLE;
    }
    if (ok) m_blurSet = makeSet({m_middle.view, VK_IMAGE_LAYOUT_GENERAL}, m_output.view);
    if (!m_blurSet) Release();
    return Exists();
}

void PostEffects::Release()
{
    if (!m_device) return;
    for (Image* image : {&m_middle, &m_output}) {
        if (image->view) vkDestroyImageView(m_device->device, image->view, nullptr);
        if (image->image) vmaDestroyImage(m_device->allocator, image->image, image->allocation);
        *image = Image{};
    }
    if (m_pool) vkDestroyDescriptorPool(m_device->device, m_pool, nullptr);
    m_pool = VK_NULL_HANDLE;
    for (VkDescriptorSet& set : m_dofSets) set = VK_NULL_HANDLE;
    m_blurSet = VK_NULL_HANDLE;
}

void PostEffects::Shutdown()
{
    if (!m_device) return;
    Release();
    VkDevice device = m_device->device;
    if (m_pipeline) vkDestroyPipeline(device, m_pipeline, nullptr);
    if (m_pipelineLayout) vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
    if (m_setLayout) vkDestroyDescriptorSetLayout(device, m_setLayout, nullptr);
    if (m_sampler) vkDestroySampler(device, m_sampler, nullptr);
    if (m_pointSampler) vkDestroySampler(device, m_pointSampler, nullptr);
    *this = PostEffects{};
}

void PostEffects::Record(VkCommandBuffer cmd, uint32_t input, const Settings& settings, const Frame& frame)
{
    Push push;
    push.currentToPrevious = frame.currentToPrevious;
    push.cameraDepth = frame.cameraDepth;
    push.motion = Vec4(settings.motionBlur ? settings.shutter : 0.0f, settings.maxBlur, frame.withMotion ? 1.0f : 0.0f, 0.0f);
    push.sizes = Vec4(static_cast<float>(frame.picture.width), static_cast<float>(frame.picture.height),
                      static_cast<float>(frame.drawn.width), static_cast<float>(frame.drawn.height));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    auto step = [&](VkDescriptorSet set, float mode, float cocScale) {
        push.lens = Vec4(cocScale, settings.focusDistance, settings.maxRadius, mode);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, m_pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        CountDispatch();
        vkCmdDispatch(cmd, (frame.picture.width + 7) / 8, (frame.picture.height + 7) / 8, 1);
        VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &written, 0, nullptr, 0,
                             nullptr);
    };
    // Depth of field off copies the picture through (radius 0).
    step(m_dofSets[input], 0.0f, settings.depthOfField ? settings.cocScale : 0.0f);
    step(m_blurSet, 1.0f, 0.0f);
}

} // namespace Hephaestus
