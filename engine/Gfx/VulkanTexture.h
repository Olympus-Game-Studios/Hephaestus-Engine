#pragma once
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
#include "../Assets/TextureFormat.h"
#include <string>
#include <vector>

/// The size an image loads at under a cap on its longer side: halved until neither side exceeds `maxDimension`
/// (0 = no cap). VulkanTexture::LoadFromFile and EngineFrameRenderer::SetMaxMaterialTextureSize share it.
void CappedTextureExtent(uint32_t width, uint32_t height, uint32_t maxDimension, uint32_t& outWidth, uint32_t& outHeight);

/// Box-filters an RGBA8 image down to CappedTextureExtent; returns false (out untouched) when it already fits.
bool DownscaleRgba8ToFit(const unsigned char* pixels, uint32_t width, uint32_t height, uint32_t maxDimension,
                         std::vector<unsigned char>& out, uint32_t& outWidth, uint32_t& outHeight);

/// A file's pixels as RGBA8, already reduced to a size cap: decoded on any thread, uploaded on the render thread.
struct DecodedImage {
    std::vector<unsigned char> pixels;
    uint32_t width = 0, height = 0;
    uint32_t sourceWidth = 0, sourceHeight = 0; ///< the file's size before the cap
};

/// Upload batching: while a batch is set, texture uploads are recorded into its command buffer instead of each being
/// submitted and waited for (which stalls the frame in flight), and their staging buffers are handed to it to free
/// once its work has completed. The frame renderer sets one around a frame's uploads (render thread only).
struct TextureUploadBatch {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<struct VulkanBuffer> staging;
};
void SetTextureUploadBatch(TextureUploadBatch* batch);
TextureUploadBatch* GetTextureUploadBatch(); ///< null: uploads are submitted one by one (GpuMeshLibrary uses it too)

/**
 * VulkanTexture - Manages a Vulkan texture (image + view + sampler)
 * Supports loading from PNG/JPG files using stb_image
 */
class VulkanTexture {
public:
    VkImage image = VK_NULL_HANDLE;
    VkImageView imageView = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 1;
    Hephaestus::TextureFormat format = Hephaestus::TextureFormat::Rgba8Srgb; ///< what LoadPrepared/LoadFromDecoded uploaded
    /// How CreateSampler samples past the edges: REPEAT for tiling material UVs; the UI asks for CLAMP_TO_EDGE.
    VkSamplerAddressMode addressMode = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    uint32_t sourceWidth = 0;  ///< the file's size before LoadFromFile's maxDimension halved it
    uint32_t sourceHeight = 0;

    // Create texture from file
    bool LoadFromFile(
        VmaAllocator allocator,
        VkDevice device,
        VkPhysicalDevice physicalDevice,
        VkCommandPool commandPool,
        VkQueue graphicsQueue,
        const std::string& filepath,
        bool generateMipmaps = false,
        bool srgb = true, ///< false for data textures (normal, roughness, metallic, AO)
        uint32_t maxDimension = 0); ///< halves the image until neither side exceeds this; 0 keeps its size

    /// LoadFromFile's two halves: decoding (thread-safe, no Vulkan) and the upload.
    static bool DecodeFile(const std::string& filepath, uint32_t maxDimension, DecodedImage& out);
    bool LoadFromDecoded(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice, VkCommandPool commandPool,
                         VkQueue graphicsQueue, const DecodedImage& decoded, bool generateMipmaps, bool srgb);

    // Create HDR texture from file (HDRI, EXR)
    bool LoadHDRFromFile(
        VmaAllocator allocator,
        VkDevice device,
        VkPhysicalDevice physicalDevice,
        VkCommandPool commandPool,
        VkQueue graphicsQueue,
        const std::string& filepath,
        std::vector<float>* outPixels = nullptr,
        bool generateMipmaps = false);
    /// An RGBA16F texture from half floats already made: `levels` levels one after another, each half the size of
    /// the one before (environment resources prepared on a worker).
    bool LoadHalfLevels(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice, VkCommandPool commandPool,
                        VkQueue graphicsQueue, const uint16_t* halves, size_t count, uint32_t width, uint32_t height,
                        uint32_t levels);
    /// A texture prepared by the asset pipeline (block compressed or not), uploaded as it is. Levels larger than
    /// `maxDimension` (0 = none) are skipped. A GPU that cannot sample its format gets it decompressed instead.
    bool LoadPrepared(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice, VkCommandPool commandPool,
                      VkQueue graphicsQueue, const Hephaestus::PreparedTexture& texture, uint32_t maxDimension = 0);
    /// Whether the GPU samples and filters `format`.
    static bool CanSample(VkPhysicalDevice physicalDevice, Hephaestus::TextureFormat format);
    /// LoadHDRFromFile's upload, from RGBA float pixels decoded elsewhere (a worker thread).
    bool LoadHDRFromPixels(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice, VkCommandPool commandPool,
                           VkQueue graphicsQueue, const float* pixels, int width, int height,
                           std::vector<float>* outPixels = nullptr, bool generateMipmaps = false);

    // Create 1x1 solid color texture
    bool CreateSolidColor(
        VmaAllocator allocator,
        VkDevice device,
        VkPhysicalDevice physicalDevice,
        VkCommandPool commandPool,
        VkQueue graphicsQueue,
        uint32_t rgba);

    // Create empty texture
    bool Create(
        VmaAllocator allocator,
        VkDevice device,
        uint32_t width,
        uint32_t height,
        VkFormat format,
        VkImageTiling tiling,
        VkImageUsageFlags usage,
        VkMemoryPropertyFlags properties);

    // Create image view
    bool CreateImageView(VkDevice device, VkFormat format, VkImageAspectFlags aspectFlags, VkComponentMapping swizzle = {});

    // Create sampler
    bool CreateSampler(VkDevice device, VkPhysicalDevice physicalDevice);

    // Cleanup
    void Destroy(VmaAllocator allocator, VkDevice device);

private:
    /// Uploads `levels` levels of `format` one after another (LoadHalfLevels, LoadPrepared).
    bool LoadLevels(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice, VkCommandPool commandPool,
                    VkQueue graphicsQueue, Hephaestus::TextureFormat format, const uint8_t* bytes, size_t count,
                    uint32_t width, uint32_t height, uint32_t levels, VkComponentMapping swizzle = {});
    // Helper to transition image layout
    void TransitionImageLayout(
        VkDevice device,
        VkCommandPool commandPool,
        VkQueue graphicsQueue,
        VkImageLayout oldLayout,
        VkImageLayout newLayout);

    // Helper to copy buffer to image
    void CopyBufferToImage(
        VkDevice device,
        VkCommandPool commandPool,
        VkQueue graphicsQueue,
        VkBuffer buffer,
        uint32_t width,
        uint32_t height);

    // Helper to generate mipmaps
    void GenerateMipmaps(
        VkDevice device,
        VkPhysicalDevice physicalDevice,
        VkCommandPool commandPool,
        VkQueue graphicsQueue,
        VkFormat imageFormat,
        int32_t texWidth,
        int32_t texHeight);
};
