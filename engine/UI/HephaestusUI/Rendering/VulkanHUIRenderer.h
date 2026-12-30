#pragma once

#include "HUIGeometryBuilder.h"
#include "HUIRenderBackend.h"
#include "UIFontAtlas.h"

#include "../../../Gfx/OverlayRenderer.h"
#include "../../../Gfx/VulkanBuffer.h"
#include "../../../Gfx/VulkanTexture.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class VulkanDevice;

namespace Hephaestus::HephaestusUI {

/**
 * VulkanHUIRenderer.h
 *
 * Vulkan backend for the HephaestusUI runtime renderer (Stage 8A).
 *
 * Consumes the renderer-independent HUI draw command list and draws it as an
 * overlay inside the shared swapchain render pass (after the 3D scene):
 *
 *   - Batched dynamic vertex/index buffers (one set per swapchain image)
 *   - Single lightweight hui.vert/hui.frag pipeline
 *   - SDF rounded-rect corners, premultiplied alpha blending
 *   - Depth test/write disabled (UI is an overlay)
 *   - Dynamic scissor rectangles for widget clipping
 *   - Lazy glyph atlas (stb_truetype) cached per font/size/style
 *   - Texture cache reusing the engine VulkanTexture path
 *
 * No Qt dependency. Renderer-agnostic layout/behaviour stays in the HUI core.
 */
class VulkanHUIRenderer final : public IHUIRenderBackend, public IFontAtlasProvider, public IOverlayRenderer {
public:
    VulkanHUIRenderer() = default;
    ~VulkanHUIRenderer() override;

    VulkanHUIRenderer(const VulkanHUIRenderer&) = delete;
    VulkanHUIRenderer& operator=(const VulkanHUIRenderer&) = delete;

    /** Create Vulkan resources. The device must outlive this renderer. */
    bool Init(VulkanDevice* device, VkRenderPass renderPass, uint32_t subpass, VkFormat swapchainFormat,
              const VkExtent2D& extent, uint32_t swapchainImageCount) override;

    /** Recreate swapchain-dependent resources (pipeline + per-image buffers). */
    void OnSwapchainRecreated(VkRenderPass renderPass, uint32_t subpass, VkFormat swapchainFormat,
                              const VkExtent2D& extent, uint32_t swapchainImageCount) override;

    /** Destroy swapchain-dependent resources (kept alive: textures/atlases). */
    void OnSwapchainDestroyed() override;

    /** Destroy all owned resources. */
    void Shutdown() override;

    // ── IHUIRenderBackend ────────────────────────────────────────────────────
    void SetViewportSize(const UIVec2& viewportSize) override;
    void SetProjectRoot(const std::string& projectRoot) override;
    void SetDrawCommands(const std::vector<UIDrawCommand>& commands) override;
    void ClearDrawCommands() override;
    void PrepareFrame() override;
    /** True while there is a command list to draw or a UI render target (UICanvasTargets) to keep up to date. */
    bool HasDrawCommands() const override;

    // ── IFontAtlasProvider ───────────────────────────────────────────────────
    UIFontAtlas* GetOrCreateAtlas(const UIFontKey& key) override;

    /**
     * Record the UI overlay into the swapchain render pass. Call after
     * PrepareFrame() for the same frame. `imageIndex` selects the per-image
     * vertex/index buffers (safe to write: their previous command buffer has
     * completed).
     */
    void RecordDraw(VkCommandBuffer cmd, uint32_t imageIndex) override;

    /** Copy dynamic images (video frames) changed by PrepareFrame into their textures. Call outside any render
     *  pass, before RecordDraw, in the same frame's command buffer. */
    void RecordUploads(VkCommandBuffer cmd) override;

    /**
     * Show a GPU image the caller owns, such as a render target, wherever the UI asks for `imageId`. It must be in
     * SHADER_READ_ONLY_OPTIMAL layout whenever the UI draws, and outlive its use here (RemoveExternalImage first).
     * Setting it again replaces the image.
     */
    void SetExternalImage(const std::string& imageId, VkImage image, VkImageView view, VkSampler sampler,
                          uint32_t width, uint32_t height) override;
    void RemoveExternalImage(const std::string& imageId) override;

    bool RecordTarget(VkCommandBuffer cmd, uint32_t imageIndex, const std::string& imageId, VkRenderPass renderPass,
                      VkFramebuffer framebuffer, uint32_t width, uint32_t height, bool redraw) override;

private:
    struct UITextureEntry {
        VulkanTexture texture;
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32_t width = 1;
        uint32_t height = 1;
        bool valid = false;
        bool external = false; // the image belongs to the caller (SetExternalImage): never destroyed here
    };

    struct AtlasEntry {
        std::unique_ptr<UIFontAtlas> atlas;
        uint32_t slot = 0;
        uint32_t lastUsedFrame = 0;
    };

    /** A GPU texture (and its descriptor set) that was replaced and must be
     *  destroyed only after in-flight frames finish sampling it. */
    struct RetiredTexture {
        VulkanTexture texture;
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32_t retireFrame = 0;
    };

    static constexpr uint32_t kMaxFramesInFlight = 2;
    /// Frames a font atlas may go unused before it is freed (text resized to a new size leaves the old one behind).
    static constexpr uint32_t kAtlasIdleFrames = 600;
    void RetireSlotTexture(uint32_t slot);
    void EvictIdleAtlases();
    void EvictFileImages();

    struct FrameBuffers {
        VulkanBuffer vertex;
        VulkanBuffer index;
        uint32_t vertexCapacity = 0;
        uint32_t indexCapacity = 0;
    };

    struct PushConstants {
        float viewportW = 1.0f;
        float viewportH = 1.0f;
        float srgbOutput = 0.0f; // 1 when the swapchain color attachment is sRGB
        float pad = 0.0f;
    };

    /** An off-screen UI render target's newest content, built into geometry by PrepareFrame and drawn by
     *  RecordTarget; `buffers` are per swapchain image, as m_FrameBuffers. */
    struct TargetState {
        uint64_t version = 0;
        bool pending = false;
        UIVec2 size{};
        UIBatchData data;
        std::vector<FrameBuffers> buffers;
    };

    // Resource creation
    bool createPipeline(VkRenderPass renderPass, uint32_t subpass, VkPipeline& pipeline);
    bool createFrameBuffers();
    bool createDescriptorResources();
    void destroyFrameBuffers();
    void destroyDescriptorResources();
    void destroyPipelineResources();
    void destroyWhiteTexture();

    // Texture cache
    UITextureInfo ResolveTexture(const std::string& imageId);
    uint32_t ReserveTextureSlot(uint32_t width, uint32_t height);
    void WriteDescriptorSet(uint32_t slot);
    VkDescriptorSet GetDescriptorSetForSlot(int32_t slot) const;
    std::string ResolveAssetPath(const std::string& imageId) const;

    // Atlas GPU upload
    void UploadDirtyAtlases();
    void ReapRetiredTextures();
    bool UploadPixelsToTexture(VulkanTexture& texture, const uint8_t* pixels,
                               uint32_t width, uint32_t height);
    /** Overwrites an existing texture's pixels (same size) with a staged copy. */
    bool CopyPixelsToTexture(VulkanTexture& texture, const uint8_t* pixels, uint32_t width, uint32_t height);
    /** A UIDynamicImages image: its slot, re-uploaded when the store's version moves on. */
    UITextureInfo ResolveDynamicTexture(const std::string& imageId);

    // Recording helpers
    bool EnsureFrameBuffers(FrameBuffers& fb, uint32_t vertexCount, uint32_t indexCount);
    void RecordBatches(VkCommandBuffer cmd, VkPipeline pipeline, const UIBatchData& data, FrameBuffers& fb,
                       const UIVec2& viewport);
    void PrepareTargets(const UITextureResolver& resolver);

    VulkanDevice* m_Device = nullptr;
    VmaAllocator m_Allocator = VK_NULL_HANDLE;
    uint32_t m_SwapchainImageCount = 0;

    UIVec2 m_Viewport{};
    std::string m_ProjectRoot;
    std::vector<std::string> m_FontSearchPaths;

    // Commands (owned by the caller during the frame)
    const std::vector<UIDrawCommand>* m_Commands = nullptr;

    // Per-frame geometry
    UIBatchData m_Data;
    HUIGeometryBuilder m_GeometryBuilder;
    bool m_GeometryReady = false;

    // Pipeline resources
    VkDescriptorSetLayout m_DescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_DescriptorPool = VK_NULL_HANDLE;
    VkPipelineLayout m_PipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_Pipeline = VK_NULL_HANDLE;
    VkPipeline m_TargetPipeline = VK_NULL_HANDLE; // for the frame renderer's render target pass
    VkRenderPass m_TargetPass = VK_NULL_HANDLE;
    std::unordered_map<std::string, TargetState> m_Targets;
    VkRenderPass m_RenderPass = VK_NULL_HANDLE;
    uint32_t m_Subpass = 0;
    bool m_SrgbOutput = false;

    // Per-image vertex/index buffers
    std::vector<FrameBuffers> m_FrameBuffers;

    // Texture cache (slot 0 = solid white)
    std::vector<UITextureEntry> m_Textures;
    struct DynamicTextureEntry {
        uint32_t slot = 0;
        uint64_t version = 0;
        // New frames of a same-size image are staged here and copied by RecordUploads; one buffer more than there
        // are swapchain images, so a buffer is never refilled while a frame in flight still copies from it.
        std::vector<VulkanBuffer> staging;
        uint32_t nextStaging = 0;
        int pendingStaging = -1;
    };
    void DestroyDynamicStaging(DynamicTextureEntry& entry);
    std::unordered_map<std::string, DynamicTextureEntry> m_DynamicTextures;
    std::unordered_map<std::string, uint32_t> m_TextureLookup;   // image file -> slot
    std::unordered_map<std::string, uint32_t> m_TextureLastUsed; // image file -> frame it was last drawn
    std::unordered_map<std::string, uint32_t> m_ExternalImages; // imageId -> slot
    std::unordered_map<std::string, bool> m_MissingAssetsLogged;

    // Font atlas cache
    std::unordered_map<UIFontKey, AtlasEntry, UIFontKeyHash> m_Atlases;
    std::unordered_map<UIFontKey, bool, UIFontKeyHash> m_MissingFontsLogged;
    std::vector<RetiredTexture> m_RetiredTextures;
    uint32_t m_FrameCounter = 0;

    bool m_Initialized = false;

public:
    /// Image files kept loaded at once. Past this the least recently drawn ones not drawn this frame are freed and
    /// loaded again when next drawn, so a UI that pages through more images than the descriptor pool holds (a library
    /// of thumbnails) keeps working.
    static constexpr std::size_t kMaxFileImages = 256;
    /// Image files loaded now (for tests).
    std::size_t GetLoadedFileImageCount() const { return m_TextureLookup.size(); }
};

} // namespace Hephaestus::HephaestusUI