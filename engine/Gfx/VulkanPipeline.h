#pragma once
#include <vulkan/vulkan.h>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <string>

#include "Vertex.h"

/// The surface pipelines for one fragment shader: the engine's own, or a compiled material graph's.
struct SurfacePipelines {
    VkPipeline opaque = VK_NULL_HANDLE;
    VkPipeline opaqueBackface = VK_NULL_HANDLE;
    VkPipeline common = VK_NULL_HANDLE;         ///< opaque with COMMON_SURFACE; the engine's own shader only
    VkPipeline commonBackface = VK_NULL_HANDLE;
    VkPipeline wireframe = VK_NULL_HANDLE;
    VkPipeline wireframeBackface = VK_NULL_HANDLE;
    VkPipeline alphaBlend = VK_NULL_HANDLE;
    VkPipeline additive = VK_NULL_HANDLE;
    VkPipeline multiply = VK_NULL_HANDLE;
    VkPipeline multiply2x = VK_NULL_HANDLE;

    /// The pipeline for a translucent MaterialBlendMode (alpha blend for any other).
    VkPipeline Translucent(uint32_t blendMode) const {
        switch (blendMode) {
        case 2: return additive;
        case 4: return multiply;
        case 5: return multiply2x;
        default: return alphaBlend;
        }
    }
};

struct VulkanPipeline {
    VkDevice device{};
    VkRenderPass renderPass{};
    VkExtent2D extent{};
    VkDescriptorSetLayout descriptorSetLayout{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkPipeline pipelineBackface{};
    VkPipeline pipelineCommon{};
    VkPipeline pipelineCommonBackface{};
    VkPipeline pipelineWireframe{};
    VkPipeline pipelineWireframeBackface{};
    VkPipeline pipelineAlphaBlend{};
    VkPipeline pipelineAdditive{};
    VkPipeline pipelineMultiply{};
    VkPipeline pipelineMultiply2x{};
    VulkanPipeline() = default;
    VulkanPipeline(const VulkanPipeline&) = delete; // m_specialization points into this object
    VulkanPipeline& operator=(const VulkanPipeline&) = delete;
    bool ownsDescriptorSetLayout = true;
    /// triangle.frag's specialization constants, set before Init for every surface pipeline.
    struct SurfaceConstants {
        VkBool32 fastShadows = VK_FALSE;      ///< FAST_SHADOWS (Standard Performance)
        VkBool32 extendedLighting = VK_FALSE; ///< EXTENDED_LIGHTING: camera-following GI, traced shadows, traced and screen-space reflections, area lights,
                                              ///< surface detail, the editor's Levels and Light cost views
        VkBool32 commonSurface = VK_FALSE;    ///< COMMON_SURFACE: set by buildSurfacePipelines for SurfacePipelines::common
    } constants;

    // extraSetLayouts follow the pipeline's own set 0 layout.
    void Init(VkDevice dev, VkRenderPass rp, VkExtent2D ext, bool enableWireframe = false,
              const std::vector<VkDescriptorSetLayout>& extraSetLayouts = {},
              const std::string& fragmentShader = "triangle.frag.spv", bool updateAfterBindSets = false);
    void CreateBillboardPipeline(VkDevice dev, VkRenderPass rp, VkExtent2D ext, VkDescriptorSetLayout descLayout);
    void Cleanup();

    /// Pipelines sharing this layout and vertex shader, with a material's own fragment shader (no wireframe). Safe to
    /// call from several threads at once for different outputs: it reads this object and writes only out.
    bool CreateSurfacePipelines(const std::vector<std::uint32_t>& fragmentSpirv, SurfacePipelines& out);
    void DestroySurfacePipelines(SurfacePipelines& pipelines) const;

    VkPipeline GetPipeline(bool backfaceCullingEnabled, bool wireframe = false) const;
    /// GetPipeline's lighter version for materials IsStandardCommonSurface accepts, in the lit view.
    VkPipeline GetCommonPipeline(bool backfaceCullingEnabled) const {
        return backfaceCullingEnabled ? pipelineCommonBackface : pipelineCommon;
    }
    /// Depth-tested, non-depth-writing pipeline for a translucent blend mode (1 alpha, 2 additive, 4 multiply, 5 multiply2x).
    VkPipeline GetTranslucentPipeline(uint32_t blendMode) const;
    bool HasWireframePipeline() const {
        return pipelineWireframe != VK_NULL_HANDLE;
    }

    /// The specialization every surface vertex and fragment stage uses; valid as long as this object.
    const VkSpecializationInfo* SurfaceSpecialization() const { return &m_specialization; }

private:
    VkSpecializationMapEntry m_constantEntries[3] = {
        {0, offsetof(SurfaceConstants, fastShadows), sizeof(VkBool32)},
        {1, offsetof(SurfaceConstants, extendedLighting), sizeof(VkBool32)},
        {2, offsetof(SurfaceConstants, commonSurface), sizeof(VkBool32)}};
    VkSpecializationInfo m_specialization{3, m_constantEntries, sizeof(SurfaceConstants), &constants};
    /// engineShader: the engine's own fragment shader, which also gets wireframe (when asked) and common pipelines.
    bool buildSurfacePipelines(VkShaderModule fragShader, bool engineShader, bool wireframe, SurfacePipelines& out);
    VkShaderModule createShaderModule(const std::vector<char>& code);
    std::vector<char> m_vertexCode;
    static std::vector<char> readShader(const std::string& name);
};
