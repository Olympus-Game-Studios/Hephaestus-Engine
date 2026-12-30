#include "VulkanTexture.h"
#include "RenderProfiling.h"
#include "../Gfx/VulkanBuffer.h"
#include "HdrImage.h"
#include "../Assets/NativeAssets.h"

// STB Image for texture loading
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <stdexcept>
#include <cstring>
#include <cmath>
#include <algorithm>

static TextureUploadBatch* s_uploadBatch = nullptr;

void SetTextureUploadBatch(TextureUploadBatch* batch)
{
    s_uploadBatch = batch;
}

TextureUploadBatch* GetTextureUploadBatch() { return s_uploadBatch; }

// A staging buffer whose copy may not have run yet: the batch frees it later, else it is freed now.
static void ReleaseStaging(VulkanBuffer& staging, VmaAllocator allocator)
{
    if (s_uploadBatch) {
        s_uploadBatch->staging.push_back(staging);
        staging = {};
        return;
    }
    staging.Destroy(allocator);
}

static VkCommandBuffer BeginSingleTimeCommands(VkDevice device, VkCommandPool commandPool)
{
    if (s_uploadBatch) return s_uploadBatch->cmd;
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandPool = commandPool;
    allocInfo.commandBufferCount = 1;

    VkCommandBuffer commandBuffer;
    vkAllocateCommandBuffers(device, &allocInfo, &commandBuffer);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    vkBeginCommandBuffer(commandBuffer, &beginInfo);
    return commandBuffer;
}

static void EndSingleTimeCommands(VkDevice device, VkCommandPool commandPool, VkQueue graphicsQueue, VkCommandBuffer commandBuffer)
{
    if (s_uploadBatch && commandBuffer == s_uploadBatch->cmd) return; // submitted with the batch
    vkEndCommandBuffer(commandBuffer);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;

    vkQueueSubmit(graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(graphicsQueue);

    vkFreeCommandBuffers(device, commandPool, 1, &commandBuffer);
}

void CappedTextureExtent(uint32_t width, uint32_t height, uint32_t maxDimension, uint32_t& outWidth, uint32_t& outHeight)
{
    while (maxDimension > 0 && std::max(width, height) > maxDimension && width > 1 && height > 1) {
        width /= 2;
        height /= 2;
    }
    outWidth = width;
    outHeight = height;
}

bool DownscaleRgba8ToFit(const unsigned char* pixels, uint32_t width, uint32_t height, uint32_t maxDimension,
                         std::vector<unsigned char>& out, uint32_t& outWidth, uint32_t& outHeight)
{
    uint32_t targetWidth = width;
    uint32_t targetHeight = height;
    CappedTextureExtent(width, height, maxDimension, targetWidth, targetHeight);
    if (targetWidth == width && targetHeight == height) {
        return false;
    }
    std::vector<unsigned char> current(pixels, pixels + static_cast<size_t>(width) * height * 4);
    while (width > targetWidth || height > targetHeight) {
        const uint32_t nextWidth = width / 2;
        const uint32_t nextHeight = height / 2;
        std::vector<unsigned char> next(static_cast<size_t>(nextWidth) * nextHeight * 4);
        for (uint32_t y = 0; y < nextHeight; ++y) {
            for (uint32_t x = 0; x < nextWidth; ++x) {
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t sum = 0;
                    for (uint32_t dy = 0; dy < 2; ++dy) {
                        for (uint32_t dx = 0; dx < 2; ++dx) {
                            sum += current[(static_cast<size_t>(y * 2 + dy) * width + x * 2 + dx) * 4 + c];
                        }
                    }
                    next[(static_cast<size_t>(y) * nextWidth + x) * 4 + c] = static_cast<unsigned char>((sum + 2) / 4);
                }
            }
        }
        current = std::move(next);
        width = nextWidth;
        height = nextHeight;
    }
    out = std::move(current);
    outWidth = width;
    outHeight = height;
    return true;
}

bool VulkanTexture::DecodeFile(const std::string& filepath, uint32_t maxDimension, DecodedImage& out)
{
    int texWidth = 0, texHeight = 0, texChannels = 0;
    // A texture asset (.hetexture) is read from its payload image.
    stbi_uc* pixels = stbi_load(Hephaestus::NativeAssets::TextureImagePath(filepath).string().c_str(), &texWidth, &texHeight,
                                &texChannels, STBI_rgb_alpha);
    if (!pixels) {
        return false;
    }
    out.sourceWidth = out.width = static_cast<uint32_t>(texWidth);
    out.sourceHeight = out.height = static_cast<uint32_t>(texHeight);
    if (!DownscaleRgba8ToFit(pixels, out.width, out.height, maxDimension, out.pixels, out.width, out.height)) {
        out.pixels.assign(pixels, pixels + static_cast<size_t>(out.width) * out.height * 4);
    }
    stbi_image_free(pixels);
    return true;
}

bool VulkanTexture::LoadFromFile(
    VmaAllocator allocator,
    VkDevice device,
    VkPhysicalDevice physicalDevice,
    VkCommandPool commandPool,
    VkQueue graphicsQueue,
    const std::string& filepath,
    bool generateMipmaps,
    bool srgb,
    uint32_t maxDimension)
{
    Hephaestus::ScopedRenderCost cost(Hephaestus::Costs().textureLoads);
    DecodedImage decoded;
    return DecodeFile(filepath, maxDimension, decoded) &&
           LoadFromDecoded(allocator, device, physicalDevice, commandPool, graphicsQueue, decoded, generateMipmaps, srgb);
}

bool VulkanTexture::LoadFromDecoded(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice,
                                    VkCommandPool commandPool, VkQueue graphicsQueue, const DecodedImage& decoded,
                                    bool generateMipmaps, bool srgb)
{
    Hephaestus::ScopedRenderCost cost(Hephaestus::Costs().textureLoads);
    const VkFormat format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    if (decoded.pixels.size() < static_cast<size_t>(decoded.width) * decoded.height * 4 || decoded.width == 0) {
        return false;
    }
    this->format = srgb ? Hephaestus::TextureFormat::Rgba8Srgb : Hephaestus::TextureFormat::Rgba8Unorm;
    width = decoded.width;
    height = decoded.height;
    sourceWidth = decoded.sourceWidth;
    sourceHeight = decoded.sourceHeight;
    const unsigned char* source = decoded.pixels.data();

    // Calculate mip levels
    if (generateMipmaps) {
        mipLevels = static_cast<uint32_t>(std::floor(std::log2(std::max(width, height)))) + 1;
    } else {
        mipLevels = 1;
    }

    VkDeviceSize imageSize = width * height * 4; // RGBA

    // Create staging buffer
    VulkanBuffer stagingBuffer;
    stagingBuffer.Create(
        allocator,
        imageSize,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_MEMORY_USAGE_CPU_ONLY
    );

    // Copy pixel data to staging buffer
    void* data;
    vmaMapMemory(allocator, stagingBuffer.allocation, &data);
    memcpy(data, source, static_cast<size_t>(imageSize));
    Hephaestus::Costs().resourceBytes += imageSize;
    vmaUnmapMemory(allocator, stagingBuffer.allocation);

    // Create image
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent.width = width;
    imageInfo.extent.height = height;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = mipLevels;
    imageInfo.arrayLayers = 1;
    imageInfo.format = format;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (generateMipmaps) {
        imageInfo.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    if (vmaCreateImage(allocator, &imageInfo, &allocInfo, &image, &allocation, nullptr) != VK_SUCCESS) {
        stagingBuffer.Destroy(allocator);
        return false;
    }

    // Transition image layout for transfer
    TransitionImageLayout(device, commandPool, graphicsQueue, 
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    // Copy buffer to image
    CopyBufferToImage(device, commandPool, graphicsQueue, stagingBuffer.buffer, width, height);

    ReleaseStaging(stagingBuffer, allocator);

    // Generate mipmaps or transition to shader read
    if (generateMipmaps) {
        GenerateMipmaps(device, physicalDevice, commandPool, graphicsQueue, 
            format, width, height);
    } else {
        TransitionImageLayout(device, commandPool, graphicsQueue,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    // Create image view
    CreateImageView(device, format, VK_IMAGE_ASPECT_COLOR_BIT);

    // Create sampler
    CreateSampler(device, physicalDevice);

    return true;
}

bool VulkanTexture::LoadHDRFromFile(
    VmaAllocator allocator,
    VkDevice device,
    VkPhysicalDevice physicalDevice,
    VkCommandPool commandPool,
    VkQueue graphicsQueue,
    const std::string& filepath,
    std::vector<float>* outPixels,
    bool generateMipmaps)
{
    Hephaestus::ScopedRenderCost cost(Hephaestus::Costs().textureLoads);
    // Radiance .hdr through stbi_loadf, OpenEXR through tinyexr (LoadExrRgba); both as RGBA floats, bottom row first.
    int texWidth = 0, texHeight = 0;
    std::vector<float> source;
    if (!Hephaestus::LoadHdrImageRgba(filepath, source, texWidth, texHeight)) {
        return false;
    }
    return LoadHDRFromPixels(allocator, device, physicalDevice, commandPool, graphicsQueue, source.data(), texWidth,
                             texHeight, outPixels, generateMipmaps);
}

bool VulkanTexture::LoadHDRFromPixels(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice,
                                      VkCommandPool commandPool, VkQueue graphicsQueue, const float* pixels, int texWidth,
                                      int texHeight, std::vector<float>* outPixels, bool generateMipmaps)
{
    if (!pixels || texWidth <= 0 || texHeight <= 0) return false;

    width = static_cast<uint32_t>(texWidth);
    height = static_cast<uint32_t>(texHeight);
    // Float blits are not guaranteed to filter, so the mip chain is a CPU box filter.
    std::vector<float> levels(pixels, pixels + static_cast<size_t>(width) * height * 4);
    std::vector<VkBufferImageCopy> regions;
    {
        uint32_t levelWidth = width, levelHeight = height;
        size_t levelOffset = 0;
        mipLevels = generateMipmaps
            ? static_cast<uint32_t>(std::floor(std::log2(std::max(width, height)))) + 1
            : 1;
        for (uint32_t level = 0; level < mipLevels; ++level) {
            VkBufferImageCopy region{};
            region.bufferOffset = static_cast<VkDeviceSize>(levelOffset * sizeof(float));
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.mipLevel = level;
            region.imageSubresource.layerCount = 1;
            region.imageExtent = {levelWidth, levelHeight, 1};
            regions.push_back(region);
            if (level + 1 == mipLevels) {
                break;
            }
            const uint32_t nextWidth = std::max(1u, levelWidth / 2);
            const uint32_t nextHeight = std::max(1u, levelHeight / 2);
            const size_t nextOffset = levels.size();
            levels.resize(nextOffset + static_cast<size_t>(nextWidth) * nextHeight * 4);
            for (uint32_t y = 0; y < nextHeight; ++y) {
                for (uint32_t x = 0; x < nextWidth; ++x) {
                    for (uint32_t c = 0; c < 4; ++c) {
                        float sum = 0.0f;
                        for (uint32_t dy = 0; dy < 2; ++dy) {
                            for (uint32_t dx = 0; dx < 2; ++dx) {
                                const uint32_t sx = std::min(levelWidth - 1, x * 2 + dx);
                                const uint32_t sy = std::min(levelHeight - 1, y * 2 + dy);
                                sum += levels[levelOffset + (static_cast<size_t>(sy) * levelWidth + sx) * 4 + c];
                            }
                        }
                        levels[nextOffset + (static_cast<size_t>(y) * nextWidth + x) * 4 + c] = sum * 0.25f;
                    }
                }
            }
            levelOffset = nextOffset;
            levelWidth = nextWidth;
            levelHeight = nextHeight;
        }
    }

    // Half floats: plenty for a sky, and half the memory (an 8k sky's mip chain was 683 MB as 32-bit floats).
    std::vector<uint16_t> halves(levels.size());
    for (size_t i = 0; i < levels.size(); ++i) halves[i] = Hephaestus::FloatToHalf(levels[i]);
    if (outPixels) {
        outPixels->assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    }
    return LoadHalfLevels(allocator, device, physicalDevice, commandPool, graphicsQueue, halves.data(), halves.size(),
                          width, height, mipLevels);
}

bool VulkanTexture::LoadHalfLevels(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice,
                                   VkCommandPool commandPool, VkQueue graphicsQueue, const uint16_t* halves, size_t count,
                                   uint32_t levelWidth0, uint32_t levelHeight0, uint32_t levels)
{
    return LoadLevels(allocator, device, physicalDevice, commandPool, graphicsQueue, Hephaestus::TextureFormat::Rgba16Float,
                      reinterpret_cast<const uint8_t*>(halves), count * sizeof(uint16_t), levelWidth0, levelHeight0, levels);
}

static VkFormat VulkanFormat(Hephaestus::TextureFormat format)
{
    using F = Hephaestus::TextureFormat;
    switch (format) {
    case F::Rgba8Srgb: return VK_FORMAT_R8G8B8A8_SRGB;
    case F::Rgba8Unorm: return VK_FORMAT_R8G8B8A8_UNORM;
    case F::Rgba16Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::Bc4Unorm: return VK_FORMAT_BC4_UNORM_BLOCK;
    case F::Bc5Unorm: return VK_FORMAT_BC5_UNORM_BLOCK;
    case F::Bc6hUfloat: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case F::Bc7Srgb: return VK_FORMAT_BC7_SRGB_BLOCK;
    case F::Bc7Unorm: return VK_FORMAT_BC7_UNORM_BLOCK;
    }
    return VK_FORMAT_UNDEFINED;
}

bool VulkanTexture::CanSample(VkPhysicalDevice physicalDevice, Hephaestus::TextureFormat format)
{
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice, VulkanFormat(format), &properties);
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    return (properties.optimalTilingFeatures & needed) == needed;
}

bool VulkanTexture::LoadPrepared(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice,
                                 VkCommandPool commandPool, VkQueue graphicsQueue, const Hephaestus::PreparedTexture& texture,
                                 uint32_t maxDimension)
{
    if (!CanSample(physicalDevice, texture.format)) {
        // No block-compressed sampling: the same levels uncompressed, HDR as RGBA16F.
        const Hephaestus::PreparedTexture plain = Hephaestus::DecompressPreparedTexture(texture);
        return plain.format != texture.format &&
               LoadPrepared(allocator, device, physicalDevice, commandPool, graphicsQueue, plain, maxDimension);
    }
    // The size cap skips the largest levels rather than shrinking anything.
    uint32_t w = texture.width, h = texture.height, levels = texture.levels;
    size_t offset = 0;
    while (maxDimension > 0 && std::max(w, h) > maxDimension && levels > 1) {
        offset += Hephaestus::TextureLevelBytes(texture.format, w, h);
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
        --levels;
    }
    if (offset > texture.data.size()) return false;
    sourceWidth = texture.sourceWidth;
    sourceHeight = texture.sourceHeight;
    // A grey mask kept in one channel reads as grey in every channel, as its source did.
    const VkComponentMapping swizzle = texture.format == Hephaestus::TextureFormat::Bc4Unorm
        ? VkComponentMapping{VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE}
        : VkComponentMapping{};
    return LoadLevels(allocator, device, physicalDevice, commandPool, graphicsQueue, texture.format,
                      texture.data.data() + offset, texture.data.size() - offset, w, h, levels, swizzle);
}

bool VulkanTexture::LoadLevels(VmaAllocator allocator, VkDevice device, VkPhysicalDevice physicalDevice,
                               VkCommandPool commandPool, VkQueue graphicsQueue, Hephaestus::TextureFormat textureFormat,
                               const uint8_t* bytes, size_t count, uint32_t levelWidth0, uint32_t levelHeight0,
                               uint32_t levels, VkComponentMapping swizzle)
{
    // Every level one after another, each half the size of the one before (at least 1x1).
    std::vector<VkBufferImageCopy> regions;
    size_t offset = 0;
    for (uint32_t level = 0, w = levelWidth0, h = levelHeight0; level < levels; ++level) {
        VkBufferImageCopy region{};
        region.bufferOffset = static_cast<VkDeviceSize>(offset);
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = level;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {w, h, 1};
        regions.push_back(region);
        offset += Hephaestus::TextureLevelBytes(textureFormat, w, h);
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    if (!bytes || levels == 0 || offset > count) return false;
    const VkFormat format = VulkanFormat(textureFormat);
    this->format = textureFormat;
    width = levelWidth0;
    height = levelHeight0;
    mipLevels = levels;
    VkDeviceSize imageSize = offset;

    // Create staging buffer
    VulkanBuffer stagingBuffer;
    stagingBuffer.Create(
        allocator,
        imageSize,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_MEMORY_USAGE_CPU_ONLY
    );

    // Copy pixel data to staging buffer
    void* data;
    vmaMapMemory(allocator, stagingBuffer.allocation, &data);
    memcpy(data, bytes, static_cast<size_t>(imageSize));
    Hephaestus::Costs().resourceBytes += imageSize;
    vmaUnmapMemory(allocator, stagingBuffer.allocation);

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent.width = width;
    imageInfo.extent.height = height;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = mipLevels;
    imageInfo.arrayLayers = 1;
    imageInfo.format = format;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    if (vmaCreateImage(allocator, &imageInfo, &allocInfo, &image, &allocation, nullptr) != VK_SUCCESS) {
        stagingBuffer.Destroy(allocator);
        return false;
    }

    // Transition image layout for transfer
    TransitionImageLayout(device, commandPool, graphicsQueue,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    {
        VkCommandBuffer commandBuffer = BeginSingleTimeCommands(device, commandPool);
        vkCmdCopyBufferToImage(commandBuffer, stagingBuffer.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<uint32_t>(regions.size()), regions.data());
        EndSingleTimeCommands(device, commandPool, graphicsQueue, commandBuffer);
    }

    ReleaseStaging(stagingBuffer, allocator);

    // Transition to shader read
    TransitionImageLayout(device, commandPool, graphicsQueue,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    CreateImageView(device, format, VK_IMAGE_ASPECT_COLOR_BIT, swizzle);
    CreateSampler(device, physicalDevice);
    return true;
}

bool VulkanTexture::CreateSolidColor(
    VmaAllocator allocator,
    VkDevice device,
    VkPhysicalDevice physicalDevice,
    VkCommandPool commandPool,
    VkQueue graphicsQueue,
    uint32_t rgba)
{
    Destroy(allocator, device);

    width = 1;
    height = 1;
    mipLevels = 1;

    VulkanBuffer staging;
    try {
        staging.Create(
            allocator,
            sizeof(uint32_t),
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VMA_MEMORY_USAGE_CPU_ONLY,
            &rgba);
    } catch (...) {
        return false;
    }

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent.width = 1;
    imageInfo.extent.height = 1;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    if (vmaCreateImage(allocator, &imageInfo, &allocInfo, &image, &allocation, nullptr) != VK_SUCCESS) {
        staging.Destroy(allocator);
        return false;
    }

    TransitionImageLayout(
        device,
        commandPool,
        graphicsQueue,
        VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    CopyBufferToImage(
        device,
        commandPool,
        graphicsQueue,
        staging.buffer,
        1,
        1);

    staging.Destroy(allocator);

    TransitionImageLayout(
        device,
        commandPool,
        graphicsQueue,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    if (!CreateImageView(device, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_ASPECT_COLOR_BIT)) {
        Destroy(allocator, device);
        return false;
    }

    if (!CreateSampler(device, physicalDevice)) {
        Destroy(allocator, device);
        return false;
    }

    return true;
}

bool VulkanTexture::Create(
    VmaAllocator allocator,
    VkDevice device,
    uint32_t texWidth,
    uint32_t texHeight,
    VkFormat format,
    VkImageTiling tiling,
    VkImageUsageFlags usage,
    VkMemoryPropertyFlags properties)
{
    width = texWidth;
    height = texHeight;
    mipLevels = 1;

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent.width = width;
    imageInfo.extent.height = height;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = mipLevels;
    imageInfo.arrayLayers = 1;
    imageInfo.format = format;
    imageInfo.tiling = tiling;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageInfo.usage = usage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.requiredFlags = properties;
    if (properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    } else {
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    }

    if (vmaCreateImage(allocator, &imageInfo, &allocInfo, &image, &allocation, nullptr) != VK_SUCCESS) {
        image = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
        return false;
    }

    (void)device;
    return true;
}

bool VulkanTexture::CreateImageView(VkDevice device, VkFormat format, VkImageAspectFlags aspectFlags, VkComponentMapping swizzle)
{
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.components = swizzle;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format;
    viewInfo.subresourceRange.aspectMask = aspectFlags;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;

    return vkCreateImageView(device, &viewInfo, nullptr, &imageView) == VK_SUCCESS;
}

bool VulkanTexture::CreateSampler(VkDevice device, VkPhysicalDevice physicalDevice)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physicalDevice, &properties);

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    // Use REPEAT mode to enable UV tiling - textures will repeat instead of stretching
    // when UV coordinates go beyond the 0-1 range
    samplerInfo.addressModeU = addressMode;
    samplerInfo.addressModeV = addressMode;
    samplerInfo.addressModeW = addressMode;
    samplerInfo.anisotropyEnable = VK_TRUE;
    samplerInfo.maxAnisotropy = properties.limits.maxSamplerAnisotropy;
    samplerInfo.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
    samplerInfo.unnormalizedCoordinates = VK_FALSE;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.compareOp = VK_COMPARE_OP_ALWAYS;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.mipLodBias = 0.0f;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = static_cast<float>(mipLevels);

    return vkCreateSampler(device, &samplerInfo, nullptr, &sampler) == VK_SUCCESS;
}

void VulkanTexture::TransitionImageLayout(
    VkDevice device,
    VkCommandPool commandPool,
    VkQueue graphicsQueue,
    VkImageLayout oldLayout,
    VkImageLayout newLayout)
{
    VkCommandBuffer commandBuffer = BeginSingleTimeCommands(device, commandPool);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = mipLevels;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;

    VkPipelineStageFlags sourceStage;
    VkPipelineStageFlags destinationStage;

    if (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        sourceStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        destinationStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (oldLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        destinationStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    } else {
        throw std::runtime_error("Unsupported layout transition!");
    }

    vkCmdPipelineBarrier(
        commandBuffer,
        sourceStage, destinationStage,
        0,
        0, nullptr,
        0, nullptr,
        1, &barrier
    );

    EndSingleTimeCommands(device, commandPool, graphicsQueue, commandBuffer);
}

void VulkanTexture::CopyBufferToImage(
    VkDevice device,
    VkCommandPool commandPool,
    VkQueue graphicsQueue,
    VkBuffer buffer,
    uint32_t width,
    uint32_t height)
{
    VkCommandBuffer commandBuffer = BeginSingleTimeCommands(device, commandPool);

    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageOffset = {0, 0, 0};
    region.imageExtent = {width, height, 1};

    vkCmdCopyBufferToImage(
        commandBuffer,
        buffer,
        image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region
    );

    EndSingleTimeCommands(device, commandPool, graphicsQueue, commandBuffer);
}

void VulkanTexture::GenerateMipmaps(
    VkDevice device,
    VkPhysicalDevice physicalDevice,
    VkCommandPool commandPool,
    VkQueue graphicsQueue,
    VkFormat imageFormat,
    int32_t texWidth,
    int32_t texHeight)
{
    // Check if image format supports linear blitting
    VkFormatProperties formatProperties;
    vkGetPhysicalDeviceFormatProperties(physicalDevice, imageFormat, &formatProperties);

    if (!(formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
        throw std::runtime_error("Texture image format does not support linear blitting!");
    }

    VkCommandBuffer commandBuffer = BeginSingleTimeCommands(device, commandPool);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.image = image;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    barrier.subresourceRange.levelCount = 1;

    int32_t mipWidth = texWidth;
    int32_t mipHeight = texHeight;

    for (uint32_t i = 1; i < mipLevels; i++) {
        barrier.subresourceRange.baseMipLevel = i - 1;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

        vkCmdPipelineBarrier(commandBuffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            0, nullptr,
            0, nullptr,
            1, &barrier);

        VkImageBlit blit{};
        blit.srcOffsets[0] = {0, 0, 0};
        blit.srcOffsets[1] = {mipWidth, mipHeight, 1};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = i - 1;
        blit.srcSubresource.baseArrayLayer = 0;
        blit.srcSubresource.layerCount = 1;
        blit.dstOffsets[0] = {0, 0, 0};
        blit.dstOffsets[1] = {mipWidth > 1 ? mipWidth / 2 : 1, mipHeight > 1 ? mipHeight / 2 : 1, 1};
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.mipLevel = i;
        blit.dstSubresource.baseArrayLayer = 0;
        blit.dstSubresource.layerCount = 1;

        vkCmdBlitImage(commandBuffer,
            image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit,
            VK_FILTER_LINEAR);

        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(commandBuffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            0, nullptr,
            0, nullptr,
            1, &barrier);

        if (mipWidth > 1) mipWidth /= 2;
        if (mipHeight > 1) mipHeight /= 2;
    }

    barrier.subresourceRange.baseMipLevel = mipLevels - 1;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    vkCmdPipelineBarrier(commandBuffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
        0, nullptr,
        0, nullptr,
        1, &barrier);

    EndSingleTimeCommands(device, commandPool, graphicsQueue, commandBuffer);
}

void VulkanTexture::Destroy(VmaAllocator allocator, VkDevice device)
{
    if (sampler) {
        vkDestroySampler(device, sampler, nullptr);
        sampler = VK_NULL_HANDLE;
    }
    if (imageView) {
        vkDestroyImageView(device, imageView, nullptr);
        imageView = VK_NULL_HANDLE;
    }
    if (image && allocation) {
        vmaDestroyImage(allocator, image, allocation);
        image = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
    }
}
