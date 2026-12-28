#include "MotionVectors.h"

#include "ProbeGpuUtil.h"
#include "RenderProfiling.h"
#include "Vertex.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

#include <algorithm>
#include <cstring>
#include <exception>

namespace Hephaestus {
namespace {

constexpr VkFormat kMotionFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr size_t kInitialRows = 256;

} // namespace

bool MotionVectorPass::createPipelines(VkFormat depthFormat, VkDescriptorSetLayout boneSetLayout)
{
    // Motion image cleared and drawn; the scene's depth tested but not written, left as the next pass expects.
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = kMotionFormat;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachments[1].format = depthFormat;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkAttachmentReference colour{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colour;
    subpass.pDepthStencilAttachment = &depth;
    constexpr VkPipelineStageFlags kDepthTests =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkPipelineStageFlags kReaders = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = kDepthTests | kReaders;
    deps[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstStageMask = kDepthTests | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    // The depth's store counts as a write although nothing changes it.
    deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = kReaders;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 2;
    pass.pAttachments = attachments;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    pass.dependencyCount = 2;
    pass.pDependencies = deps;
    if (vkCreateRenderPass(m_device->device, &pass, nullptr, &m_pass) != VK_SUCCESS) return false;

    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo setLayout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setLayout.bindingCount = 1;
    setLayout.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(m_device->device, &setLayout, nullptr, &m_rowLayout) != VK_SUCCESS) return false;
    const VkDescriptorSetLayout sets[3] = {m_rowLayout, boneSetLayout, boneSetLayout};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = sets;
    if (vkCreatePipelineLayout(m_device->device, &layout, nullptr, &m_rigidLayout) != VK_SUCCESS) return false;
    if (boneSetLayout) {
        layout.setLayoutCount = 3;
        if (vkCreatePipelineLayout(m_device->device, &layout, nullptr, &m_skinnedLayout) != VK_SUCCESS) return false;
        m_skinned = makePipeline(true, false);
    }
    m_rigid = makePipeline(false, false);
    m_reactive = makePipeline(false, true);
    return m_rigid && m_reactive && (m_skinned || !boneSetLayout);
}

VkPipeline MotionVectorPass::makePipeline(bool skinned, bool reactive)
{
    VkDevice device = m_device->device;
    VkShaderModule vert = ProbeGpu::LoadShader(device, skinned ? "motion_vectors_skinned.vert.spv" : "motion_vectors.vert.spv");
    VkShaderModule frag = ProbeGpu::LoadShader(device, "motion_vectors.frag.spv");
    if (!vert || !frag) {
        if (vert) vkDestroyShaderModule(device, vert, nullptr);
        if (frag) vkDestroyShaderModule(device, frag, nullptr);
        return VK_NULL_HANDLE;
    }
    const float reactiveValue = reactive ? 1.0f : 0.0f;
    const VkSpecializationMapEntry entry{0, 0, sizeof(float)};
    const VkSpecializationInfo specialization{1, &entry, sizeof(float), &reactiveValue};
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", &specialization};

    VkVertexInputBindingDescription binding = skinned ? SkinnedVertex::getBindingDescription() : Vertex::getBindingDescription();
    std::vector<VkVertexInputAttributeDescription> attributes;
    if (skinned) {
        const auto all = SkinnedVertex::getAttributeDescriptions();
        attributes = {all[0], all[4], all[5]};
    } else {
        attributes = {Vertex::getAttributeDescriptions()[0]};
    }
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributes.size());
    input.pVertexAttributeDescriptions = attributes.data();
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE; // both faces: the scene's depth decides what is in front
    raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;
    // The scene's vertex shaders multiply the same matrices in another order, so equal depths differ by some rounding.
    raster.depthBiasEnable = VK_TRUE;
    raster.depthBiasConstantFactor = -16.0f;
    raster.depthBiasSlopeFactor = -1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_FALSE;
    // The surface the scene kept at this pixel (equal depth), or a transparent one in front of it.
    depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState blend{};
    // Transparent surfaces only mark the pixel reactive; the motion stays the opaque surface's.
    blend.colorWriteMask = reactive ? (VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)
                                    : (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                       VK_COLOR_COMPONENT_A_BIT);
    VkPipelineColorBlendStateCreateInfo colourBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colourBlend.attachmentCount = 1;
    colourBlend.pAttachments = &blend;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamic;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &colourBlend;
    info.pDynamicState = &dynamicState;
    info.layout = skinned ? m_skinnedLayout : m_rigidLayout;
    info.renderPass = m_pass;
    info.subpass = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(device, vert, nullptr);
    vkDestroyShaderModule(device, frag, nullptr);
    return pipeline;
}

bool MotionVectorPass::Create(VulkanDevice* device, const VulkanSwapchain& swapchain, VkDescriptorSetLayout boneSetLayout)
{
    Release();
    m_device = device;
    if (!m_rigid && !createPipelines(swapchain.depthFormat, boneSetLayout)) {
        Shutdown();
        return false;
    }
    m_extent = swapchain.extent;
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = kMotionFormat;
    image.extent = {m_extent.width, m_extent.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(device->allocator, &image, &alloc, &m_image, &m_allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = m_image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = kMotionFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView motionView = VK_NULL_HANDLE;
    if (vkCreateImageView(device->device, &view, nullptr, &motionView) != VK_SUCCESS) return false;
    m_view = motionView;
    const VkImageView views[2] = {m_view, swapchain.depthImageView};
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = m_pass;
    framebuffer.attachmentCount = 2;
    framebuffer.pAttachments = views;
    framebuffer.width = m_extent.width;
    framebuffer.height = m_extent.height;
    framebuffer.layers = 1;
    const uint32_t images = static_cast<uint32_t>(swapchain.framebuffers.size());
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, images};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = images;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (vkCreateFramebuffer(device->device, &framebuffer, nullptr, &m_framebuffer) != VK_SUCCESS ||
        vkCreateDescriptorPool(device->device, &pool, nullptr, &m_pool) != VK_SUCCESS) {
        Release();
        return false;
    }
    m_rows.resize(images);
    for (RowBuffer& rows : m_rows) {
        VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        set.descriptorPool = m_pool;
        set.descriptorSetCount = 1;
        set.pSetLayouts = &m_rowLayout;
        if (vkAllocateDescriptorSets(device->device, &set, &rows.set) != VK_SUCCESS) {
            Release();
            return false;
        }
    }
    // The readers bind it in every frame, also ones that draw no motion: it starts in the layout they expect.
    ProbeGpu::SubmitOnce(device, [&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier readable{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        readable.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        readable.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        readable.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        readable.srcQueueFamilyIndex = readable.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        readable.image = m_image;
        readable.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &readable);
    });
    return true;
}

void MotionVectorPass::Release()
{
    if (!m_device) return;
    for (RowBuffer& rows : m_rows) {
        if (rows.mapped) vmaUnmapMemory(m_device->allocator, rows.buffer.allocation);
        rows.buffer.Destroy(m_device->allocator);
    }
    m_rows.clear();
    if (m_pool) vkDestroyDescriptorPool(m_device->device, m_pool, nullptr);
    if (m_framebuffer) vkDestroyFramebuffer(m_device->device, m_framebuffer, nullptr);
    if (m_view) vkDestroyImageView(m_device->device, m_view, nullptr);
    if (m_image) vmaDestroyImage(m_device->allocator, m_image, m_allocation);
    m_pool = VK_NULL_HANDLE;
    m_framebuffer = VK_NULL_HANDLE;
    m_view = VK_NULL_HANDLE;
    m_image = VK_NULL_HANDLE;
    m_allocation = VK_NULL_HANDLE;
}

void MotionVectorPass::Shutdown()
{
    if (!m_device) return;
    Release();
    VkDevice device = m_device->device;
    for (VkPipeline pipeline : {m_rigid, m_skinned, m_reactive}) {
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    }
    for (VkPipelineLayout layout : {m_rigidLayout, m_skinnedLayout}) {
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    }
    if (m_rowLayout) vkDestroyDescriptorSetLayout(device, m_rowLayout, nullptr);
    if (m_pass) vkDestroyRenderPass(device, m_pass, nullptr);
    *this = MotionVectorPass{};
}

bool MotionVectorPass::writeRows(RowBuffer& target, const MotionCamera& camera, const std::vector<MotionRow>& rows)
{
    if (rows.size() > target.capacity) {
        const size_t capacity = std::max({rows.size(), target.capacity * 2, kInitialRows});
        VulkanBuffer fresh;
        void* mapped = nullptr;
        try {
            fresh.Create(m_device->allocator, sizeof(MotionCamera) + capacity * sizeof(MotionRow),
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VMA_MEMORY_USAGE_CPU_TO_GPU);
        } catch (const std::exception&) {
            return false;
        }
        if (vmaMapMemory(m_device->allocator, fresh.allocation, &mapped) != VK_SUCCESS) {
            fresh.Destroy(m_device->allocator);
            return false;
        }
        if (target.mapped) vmaUnmapMemory(m_device->allocator, target.buffer.allocation);
        target.buffer.Destroy(m_device->allocator);
        target.buffer = fresh;
        target.mapped = mapped;
        target.capacity = capacity;
        const VkDescriptorBufferInfo info{fresh.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = target.set;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
    }
    auto* bytes = static_cast<unsigned char*>(target.mapped);
    std::memcpy(bytes, &camera, sizeof(camera));
    std::memcpy(bytes + sizeof(camera), rows.data(), rows.size() * sizeof(MotionRow));
    vmaFlushAllocation(m_device->allocator, target.buffer.allocation, 0, sizeof(camera) + rows.size() * sizeof(MotionRow));
    return true;
}

bool MotionVectorPass::Record(VkCommandBuffer cmd, uint32_t imageIndex, const MotionCamera& camera,
                              const std::vector<MotionRow>& rows, const std::vector<MotionDraw>& draws,
                              const VkViewport* viewports, int viewportCount, VkRect2D scissor)
{
    if (!m_framebuffer || draws.empty() || imageIndex >= m_rows.size() || !writeRows(m_rows[imageIndex], camera, rows)) {
        return false;
    }
    VkClearValue clear[2]{};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = m_pass;
    begin.framebuffer = m_framebuffer;
    begin.renderArea = scissor;
    begin.clearValueCount = 2;
    begin.pClearValues = clear;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    int boundViewport = -1;
    VkPipeline bound = VK_NULL_HANDLE;
    // What moved first, then reactive surfaces mark their pixels on top.
    for (int pass = 0; pass < 2; ++pass) {
        for (const MotionDraw& d : draws) {
            if (d.reactive != (pass == 1) || d.indexCount == 0) continue;
            const bool skinned = !d.reactive && d.bones && d.previousBones;
            VkPipeline pipeline = d.reactive ? m_reactive : skinned ? m_skinned : m_rigid;
            if (!pipeline) continue;
            const VkPipelineLayout layout = skinned ? m_skinnedLayout : m_rigidLayout;
            if (pipeline != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &m_rows[imageIndex].set, 0, nullptr);
                bound = pipeline;
            }
            const int vp = d.viewport >= 0 && d.viewport < viewportCount ? d.viewport : 0;
            if (vp != boundViewport) {
                vkCmdSetViewport(cmd, 0, 1, &viewports[vp]);
                boundViewport = vp;
            }
            if (skinned) {
                const VkDescriptorSet sets[2] = {d.bones, d.previousBones};
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 2, sets, 0, nullptr);
            }
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &d.vertexBuffer, &offset);
            vkCmdBindIndexBuffer(cmd, d.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
            CountIndexedDraw(d.indexCount, d.rowCount);
            vkCmdDrawIndexed(cmd, d.indexCount, d.rowCount, d.firstIndex, 0, d.firstRow);
        }
    }
    vkCmdEndRenderPass(cmd);
    return true;
}

} // namespace Hephaestus
