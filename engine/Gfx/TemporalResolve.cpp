#include "TemporalResolve.h"

#include "ProbeGpuUtil.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <utility>

namespace Hephaestus {

namespace {

constexpr float kCurrentWeight = 0.1f;  // about ten frames of history
constexpr VkFormat kHistoryFormat = VK_FORMAT_R16G16B16A16_SFLOAT;  // alpha holds depth, whatever the scene format

struct Push {
    Mat4 currentToPrevious;
    Vec4 params;
    Vec4 cameraDepth;
    Vec4 frame;
    Vec4 outputs;
};

} // namespace

// General 4x4 inverse (Gauss-Jordan, partial pivoting) of a column-major matrix.
Mat4 InverseViewProjection(const Mat4& m) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = m.m[c * 4 + r];
            a[r][c + 4] = r == c ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) pivot = r;
        }
        if (std::fabs(a[pivot][col]) < 1e-12) return Mat4::Identity();
        for (int c = 0; c < 8; ++c) std::swap(a[col][c], a[pivot][c]);
        const double inv = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] *= inv;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
        }
    }
    Mat4 out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out.m[c * 4 + r] = static_cast<float>(a[r][c + 4]);
    }
    return out;
}

Mat4 TemporalHistory::ReprojectionFrom(const Mat4& viewProj) const {
    return Mat4::Multiply(m_previousViewProj, InverseViewProjection(viewProj));
}

bool TemporalResolve::Init(VulkanDevice* device) {
    m_device = device;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = VK_FILTER_NEAREST;
    sampler.minFilter = VK_FILTER_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device->device, &sampler, nullptr, &m_pointSampler) != VK_SUCCESS) return false;
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(device->device, &sampler, nullptr, &m_linearSampler) != VK_SUCCESS) return false;

    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = static_cast<uint32_t>(std::size(bindings));
    layoutInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device->device, &layoutInfo, nullptr, &m_setLayout) != VK_SUCCESS) return false;
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &m_setLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device->device, &pl, nullptr, &m_pipelineLayout) != VK_SUCCESS) return false;

    VkShaderModule module = ProbeGpu::LoadShader(device->device, "temporal_resolve.comp.spv");
    if (!module) return false;
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module,
                  "main", nullptr};
    info.layout = m_pipelineLayout;
    const VkResult result = CreateComputePipelinesCounted(device->device, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipeline);
    vkDestroyShaderModule(device->device, module, nullptr);
    return result == VK_SUCCESS;
}

float TemporalHistory::LastScaleX() const {
    return static_cast<float>(m_previousOutput.width) / static_cast<float>(m_extent.width);
}
float TemporalHistory::LastScaleY() const {
    return static_cast<float>(m_previousOutput.height) / static_cast<float>(m_extent.height);
}

bool TemporalResolve::CreateHistory(const VulkanSwapchain& target, VkImageView motionVectors, TemporalHistory& history) {
    DestroyHistory(history);
    VkDevice device = m_device->device;
    history.m_extent = history.m_previousOutput = target.extent;
    // The pool comes last: a history that failed halfway does not Exist(), and the next DestroyHistory frees the rest.
    for (TemporalHistory::Image& kept : history.m_images) {
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = kHistoryFormat;
        image.extent = {history.m_extent.width, history.m_extent.height, 1};
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VmaAllocationCreateInfo alloc{};
        alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
        alloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT; // screen-sized: a shared block would leave more unused
        if (vmaCreateImage(m_device->allocator, &image, &alloc, &kept.image, &kept.allocation, nullptr) !=
            VK_SUCCESS) {
            return false;
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = kept.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = kHistoryFormat;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(device, &view, nullptr, &kept.view) != VK_SUCCESS) return false;
    }

    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2},
    };
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 2;
    pool.poolSizeCount = static_cast<uint32_t>(std::size(sizes));
    pool.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(device, &pool, nullptr, &history.m_pool) != VK_SUCCESS) return false;
    const VkDescriptorSetLayout layouts[2] = {m_setLayout, m_setLayout};
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = history.m_pool;
    alloc.descriptorSetCount = 2;
    alloc.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(device, &alloc, history.m_sets) != VK_SUCCESS) {
        DestroyHistory(history);
        return false;
    }
    for (uint32_t parity = 0; parity < 2; ++parity) {
        // Linear: an upscaled output pixel reads between the drawn ones (texelFetch ignores the filter).
        const VkDescriptorImageInfo current{m_linearSampler, target.hdrImageView,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo depth{m_pointSampler, target.depthImageView,
                                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo previous{m_linearSampler, history.m_images[1 - parity].view, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo resolved{VK_NULL_HANDLE, history.m_images[parity].view, VK_IMAGE_LAYOUT_GENERAL};
        // Without motion vectors the shader never reads this binding; the depth fills it.
        const VkDescriptorImageInfo motion =
            motionVectors ? VkDescriptorImageInfo{m_pointSampler, motionVectors, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL} : depth;
        const VkDescriptorImageInfo* infos[5] = {&current, &depth, &previous, &resolved, &motion};
        VkWriteDescriptorSet writes[5] = {};
        for (uint32_t b = 0; b < 5; ++b) {
            writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[b].dstSet = history.m_sets[parity];
            writes[b].dstBinding = b;
            writes[b].descriptorCount = 1;
            writes[b].descriptorType = b == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[b].pImageInfo = infos[b];
        }
        vkUpdateDescriptorSets(device, 5, writes, 0, nullptr);
    }
    return true;
}

void TemporalResolve::DestroyHistory(TemporalHistory& history) {
    if (m_device) {
        for (TemporalHistory::Image& kept : history.m_images) {
            if (kept.view) vkDestroyImageView(m_device->device, kept.view, nullptr);
            if (kept.image) vmaDestroyImage(m_device->allocator, kept.image, kept.allocation);
        }
        if (history.m_pool) vkDestroyDescriptorPool(m_device->device, history.m_pool, nullptr);
    }
    history = TemporalHistory{};
}

void TemporalResolve::Shutdown() {
    if (!m_device) return;
    VkDevice device = m_device->device;
    if (m_pipeline) vkDestroyPipeline(device, m_pipeline, nullptr);
    if (m_pipelineLayout) vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
    if (m_setLayout) vkDestroyDescriptorSetLayout(device, m_setLayout, nullptr);
    if (m_pointSampler) vkDestroySampler(device, m_pointSampler, nullptr);
    if (m_linearSampler) vkDestroySampler(device, m_linearSampler, nullptr);
    m_pipeline = VK_NULL_HANDLE;
    m_pipelineLayout = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_pointSampler = m_linearSampler = VK_NULL_HANDLE;
    m_device = nullptr;
}

void TemporalResolve::Record(VkCommandBuffer cmd, TemporalHistory& history, const View& view) {
    // Earlier frames' passes, tone maps and reflections are done with the history images.
    VkImageMemoryBarrier before[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        before[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        before[i].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        before[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        before[i].oldLayout = history.m_layoutReady ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
        before[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        before[i].srcQueueFamilyIndex = before[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before[i].image = history.m_images[i].image;
        before[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, before);
    history.m_layoutReady = true;

    const bool blend = view.accumulate && history.HasLastResult(view.scene);
    Push push;
    push.currentToPrevious = blend ? history.ReprojectionFrom(view.viewProj) : Mat4::Identity();
    history.m_frames = blend ? history.m_frames + 1 : 1;
    push.params = Vec4(std::max(kCurrentWeight, 1.0f / static_cast<float>(history.m_frames)), blend ? 0.0f : 1.0f, view.withMotion ? 1.0f : 0.0f, 0.0f);
    push.cameraDepth = view.cameraDepth;
    push.frame = Vec4(static_cast<float>(view.sceneExtent.width), static_cast<float>(view.sceneExtent.height), view.jitter.x,
                      view.jitter.y);
    push.outputs = Vec4(static_cast<float>(view.outputExtent.width), static_cast<float>(view.outputExtent.height),
                        static_cast<float>(history.m_previousOutput.width),
                        static_cast<float>(history.m_previousOutput.height));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1,
                            &history.m_sets[history.m_parity], 0, nullptr);
    vkCmdPushConstants(cmd, m_pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    CountDispatch();
    vkCmdDispatch(cmd, (view.outputExtent.width + 7) / 8, (view.outputExtent.height + 7) / 8, 1);

    // The tone map, and the next frame's reflections, sample the result directly.
    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &written, 0, nullptr, 0, nullptr);

    history.m_previousViewProj = view.viewProj;
    history.m_previousOutput = view.outputExtent;
    history.m_scene = view.scene;
    history.m_valid = true;
    history.m_parity = 1 - history.m_parity;
}

} // namespace Hephaestus
