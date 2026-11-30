#include "MotionVectors.h"

#include "ProbeGpuUtil.h"
#include "Vertex.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

#include <iostream>

namespace Hephaestus {
namespace {

constexpr uint32_t kPushSize = sizeof(Mat4) * 3;

} // namespace

bool MotionVectorPass::Init(VulkanDevice* device, VkFormat depthFormat, VkDescriptorSetLayout boneSetLayout)
{
    m_device = device;
    m_depthFormat = depthFormat;
    m_boneLayout = boneSetLayout;
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(device->physicalDevice, &properties);
    if (properties.limits.maxPushConstantsSize < kPushSize) {
        std::cout << "[MotionVectors] Push constants too small; moving objects reproject by the camera only" << std::endl;
        return false;
    }

    // Motion image cleared and drawn; the scene's depth tested but not written, left as the next pass expects.
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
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
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    deps[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 2;
    pass.pAttachments = attachments;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    pass.dependencyCount = 2;
    pass.pDependencies = deps;
    if (vkCreateRenderPass(device->device, &pass, nullptr, &m_pass) != VK_SUCCESS) return false;

    const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, kPushSize};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device->device, &layout, nullptr, &m_rigidLayout) != VK_SUCCESS) return false;
    if (boneSetLayout) {
        const VkDescriptorSetLayout sets[2] = {boneSetLayout, boneSetLayout};
        layout.setLayoutCount = 2;
        layout.pSetLayouts = sets;
        if (vkCreatePipelineLayout(device->device, &layout, nullptr, &m_skinnedLayout) != VK_SUCCESS) return false;
    }
    m_rigid = MakePipeline(false, false);
    m_reactive = MakePipeline(false, true);
    if (m_skinnedLayout) m_skinned = MakePipeline(true, false);
    return m_rigid != VK_NULL_HANDLE;
}

VkPipeline MotionVectorPass::MakePipeline(bool skinned, bool reactive)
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
    if (vkCreateGraphicsPipelines(device, m_device->pipelineCache, 1, &info, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(device, vert, nullptr);
    vkDestroyShaderModule(device, frag, nullptr);
    return pipeline;
}

bool MotionVectorPass::CreateSwapchainResources(const VulkanSwapchain& swapchain, VkImageView motionView)
{
    if (!m_pass || !motionView) return false;
    m_extent = swapchain.extent;
    const VkImageView views[2] = {motionView, swapchain.depthImageView};
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = m_pass;
    framebuffer.attachmentCount = 2;
    framebuffer.pAttachments = views;
    framebuffer.width = m_extent.width;
    framebuffer.height = m_extent.height;
    framebuffer.layers = 1;
    return vkCreateFramebuffer(m_device->device, &framebuffer, nullptr, &m_framebuffer) == VK_SUCCESS;
}

void MotionVectorPass::DestroySwapchainResources()
{
    if (m_device && m_framebuffer) vkDestroyFramebuffer(m_device->device, m_framebuffer, nullptr);
    m_framebuffer = VK_NULL_HANDLE;
}

void MotionVectorPass::Shutdown()
{
    if (!m_device) return;
    DestroySwapchainResources();
    VkDevice device = m_device->device;
    for (VkPipeline* p : {&m_rigid, &m_skinned, &m_reactive}) {
        if (*p) vkDestroyPipeline(device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    for (VkPipelineLayout* l : {&m_rigidLayout, &m_skinnedLayout}) {
        if (*l) vkDestroyPipelineLayout(device, *l, nullptr);
        *l = VK_NULL_HANDLE;
    }
    if (m_pass) vkDestroyRenderPass(device, m_pass, nullptr);
    m_pass = VK_NULL_HANDLE;
    m_device = nullptr;
}

void MotionVectorPass::Record(VkCommandBuffer cmd, const std::vector<MotionDraw>& draws, const VkViewport* viewports,
                              int viewportCount, VkRect2D scissor)
{
    if (!m_framebuffer) return;
    VkClearValue clear[2]{};
    clear[0].color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = m_pass;
    begin.framebuffer = m_framebuffer;
    begin.renderArea = {{0, 0}, m_extent};
    begin.clearValueCount = 2;
    begin.pClearValues = clear;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    int boundViewport = -1;
    VkPipeline bound = VK_NULL_HANDLE;
    // Opaque first, then transparent surfaces mark their pixels reactive on top.
    for (int pass = 0; pass < 2; ++pass) {
        for (const MotionDraw& d : draws) {
            if (d.reactive != (pass == 1) || d.indexCount == 0) continue;
            VkPipeline pipeline = d.reactive ? m_reactive : d.skinned ? m_skinned : m_rigid;
            if (!pipeline || (d.skinned && (!d.bones || !d.previousBones))) continue;
            if (pipeline != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = pipeline;
            }
            const int vp = d.viewport >= 0 && d.viewport < viewportCount ? d.viewport : 0;
            if (vp != boundViewport) {
                vkCmdSetViewport(cmd, 0, 1, &viewports[vp]);
                boundViewport = vp;
            }
            const VkPipelineLayout layout = d.skinned && !d.reactive ? m_skinnedLayout : m_rigidLayout;
            if (d.skinned && !d.reactive) {
                const VkDescriptorSet sets[2] = {d.bones, d.previousBones};
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 0, nullptr);
            }
            const Mat4 matrices[3] = {d.drawn, d.current, d.previous};
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, kPushSize, matrices);
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &d.vertexBuffer, &offset);
            vkCmdBindIndexBuffer(cmd, d.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, d.indexCount, 1, d.indexOffset, 0, 0);
        }
    }
    vkCmdEndRenderPass(cmd);
}

} // namespace Hephaestus
