// HUI dynamic images (video frames) on a real Vulkan device: each frame's new picture is staged by PrepareFrame,
// copied by RecordUploads in that frame's command buffer and drawn by RecordDraw. Checks the drawn colour every
// frame with two frames in flight, a size change, an image removed and set again, 700 image files drawn in turn (more
// than the descriptor pool holds) and Shutdown with an upload staged but never recorded. Runs the Khronos validation layer when it is installed and fails on its errors.
#include "Gfx/VulkanBuffer.h"
#include "Gfx/VulkanDevice.h"
#include "UI/HephaestusUI/Rendering/VulkanHUIRenderer.h"
#include "UI/HephaestusUI/UIDynamicImages.h"
#include "UI/HephaestusUI/UIRenderer.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

using namespace Hephaestus;
namespace HUI = Hephaestus::HephaestusUI;

namespace {

std::atomic<int> g_validationErrors{0};

VKAPI_ATTR VkBool32 VKAPI_CALL OnValidation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++g_validationErrors;
        std::cerr << "[validation] " << data->pMessage << '\n';
    }
    return VK_FALSE;
}

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool HasLayer(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const auto& layer : layers) {
        if (std::strcmp(layer.layerName, name) == 0) return true;
    }
    return false;
}

constexpr uint32_t kSize = 64;
constexpr uint32_t kFrames = 2;

std::vector<uint8_t> Solid(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i] = r;
        pixels[i + 1] = g;
        pixels[i + 2] = b;
        pixels[i + 3] = 255;
    }
    return pixels;
}

// A w x h uncompressed 32-bit TGA of one colour, which the UI loads as an image file.
void WriteTga(const std::filesystem::path& path, std::array<uint8_t, 3> rgb, uint16_t w = 8, uint16_t h = 8) {
    uint8_t header[18]{};
    header[2] = 2; // uncompressed true colour
    header[12] = uint8_t(w), header[13] = uint8_t(w >> 8), header[14] = uint8_t(h), header[15] = uint8_t(h >> 8);
    header[16] = 32, header[17] = 0x28; // 8 alpha bits, rows top to bottom
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    for (uint32_t p = 0; p < uint32_t(w) * h; ++p) {
        const uint8_t bgra[4] = {rgb[2], rgb[1], rgb[0], 255};
        out.write(reinterpret_cast<const char*>(bgra), 4);
    }
}

} // namespace

int main() {
    const bool validation = HasLayer("VK_LAYER_KHRONOS_validation");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    // VulkanDevice always enables VK_KHR_swapchain, which needs VK_KHR_surface on the instance.
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo = &app;
    instanceInfo.enabledExtensionCount = validation ? 2 : 1;
    instanceInfo.ppEnabledExtensionNames = extensions;
    if (validation) {
        instanceInfo.enabledLayerCount = 1;
        instanceInfo.ppEnabledLayerNames = &layer;
    }
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS) {
        std::cout << "HUIDynamicUploadTests skipped: no Vulkan instance\n";
        return 0;
    }
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    if (validation) {
        VkDebugUtilsMessengerCreateInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
        info.pfnUserCallback = OnValidation;
        auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        if (create) create(instance, &info, nullptr, &messenger);
    }

    bool pass = true;
    {
        VulkanDevice device;
        try {
            device.InitWithoutSurface(instance);
        } catch (const std::exception& e) {
            std::cout << "HUIDynamicUploadTests skipped: " << e.what() << '\n';
            vkDestroyInstance(instance, nullptr);
            return 0;
        }
        VkDevice dev = device.device;
        const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;

        // Off-screen target the overlay draws into, read back after each frame.
        VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = format;
        imageInfo.extent = {kSize, kSize, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo gpuOnly{};
        gpuOnly.usage = VMA_MEMORY_USAGE_GPU_ONLY;
        VkImage target[kFrames]{};
        VmaAllocation targetMemory[kFrames]{};
        VkImageView targetView[kFrames]{};
        for (uint32_t i = 0; i < kFrames; ++i) {
            vmaCreateImage(device.allocator, &imageInfo, &gpuOnly, &target[i], &targetMemory[i], nullptr);
            VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            viewInfo.image = target[i];
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = format;
            viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(dev, &viewInfo, nullptr, &targetView[i]);
        }
        VkAttachmentDescription colour{};
        colour.format = format;
        colour.samples = VK_SAMPLE_COUNT_1_BIT;
        colour.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colour.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colour.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colour.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colour.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &ref;
        VkSubpassDependency dependency{};
        dependency.srcSubpass = 0;
        dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        dependency.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        VkRenderPassCreateInfo passInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        passInfo.attachmentCount = 1;
        passInfo.pAttachments = &colour;
        passInfo.subpassCount = 1;
        passInfo.pSubpasses = &subpass;
        passInfo.dependencyCount = 1;
        passInfo.pDependencies = &dependency;
        VkRenderPass renderPass = VK_NULL_HANDLE;
        vkCreateRenderPass(dev, &passInfo, nullptr, &renderPass);
        VkFramebuffer framebuffer[kFrames]{};
        VulkanBuffer readback[kFrames];
        VkCommandBuffer commands[kFrames]{};
        VkFence fences[kFrames]{};
        VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocInfo.commandPool = device.commandPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = kFrames;
        vkAllocateCommandBuffers(dev, &allocInfo, commands);
        for (uint32_t i = 0; i < kFrames; ++i) {
            VkFramebufferCreateInfo fbInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbInfo.renderPass = renderPass;
            fbInfo.attachmentCount = 1;
            fbInfo.pAttachments = &targetView[i];
            fbInfo.width = kSize;
            fbInfo.height = kSize;
            fbInfo.layers = 1;
            vkCreateFramebuffer(dev, &fbInfo, nullptr, &framebuffer[i]);
            readback[i].Create(device.allocator, kSize * kSize * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_GPU_TO_CPU);
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            vkCreateFence(dev, &fenceInfo, nullptr, &fences[i]);
        }

        HUI::VulkanHUIRenderer hui;
        pass &= Check(hui.Init(&device, renderPass, 0, format, {kSize, kSize}, kFrames), "the HUI renderer starts");
        hui.SetViewportSize({static_cast<float>(kSize), static_cast<float>(kSize)});
        HUI::UIDrawImageCommand image;
        image.rect = {0.0f, 0.0f, static_cast<float>(kSize), static_cast<float>(kSize)};
        image.imageId = "test:dynamic";
        const std::vector<HUI::UIDrawCommand> commandList{image};  // the renderer keeps a pointer to it
        hui.SetDrawCommands(commandList);

        auto& store = HUI::UIDynamicImages::Instance();
        uint8_t expected[kFrames][3]{};
        bool submitted[kFrames]{};
        // Reads back the frame that last used slot `i` and compares its centre with what was set for it.
        auto verify = [&](uint32_t i, const char* when) {
            if (!submitted[i]) return;
            vkWaitForFences(dev, 1, &fences[i], VK_TRUE, UINT64_MAX);
            void* mapped = nullptr;
            vmaMapMemory(device.allocator, readback[i].allocation, &mapped);
            vmaInvalidateAllocation(device.allocator, readback[i].allocation, 0, VK_WHOLE_SIZE);
            const uint8_t* centre = static_cast<const uint8_t*>(mapped) + ((kSize / 2) * kSize + kSize / 2) * 4;
            bool same = true;
            for (int c = 0; c < 3; ++c) same &= std::abs(int(centre[c]) - int(expected[i][c])) <= 2;
            vmaUnmapMemory(device.allocator, readback[i].allocation);
            if (!same) {
                std::cerr << "  " << when << ": drew " << int(centre[0]) << "," << int(centre[1]) << "," << int(centre[2])
                          << " expected " << int(expected[i][0]) << "," << int(expected[i][1]) << "," << int(expected[i][2]) << '\n';
            }
            pass &= Check(same, "each frame draws the picture set for it");
            submitted[i] = false;
        };
        // Draws frame n with the commands set and expects colour r, g, b at its centre.
        auto draw = [&](uint32_t n, uint8_t r, uint8_t g, uint8_t b, const char* when) {
            const uint32_t i = n % kFrames;
            verify(i, when);
            vkResetFences(dev, 1, &fences[i]);
            hui.PrepareFrame();
            VkCommandBuffer cmd = commands[i];
            vkResetCommandBuffer(cmd, 0);
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            vkBeginCommandBuffer(cmd, &begin);
            hui.RecordUploads(cmd);
            VkClearValue clear{};
            VkRenderPassBeginInfo passBegin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            passBegin.renderPass = renderPass;
            passBegin.framebuffer = framebuffer[i];
            passBegin.renderArea.extent = {kSize, kSize};
            passBegin.clearValueCount = 1;
            passBegin.pClearValues = &clear;
            vkCmdBeginRenderPass(cmd, &passBegin, VK_SUBPASS_CONTENTS_INLINE);
            hui.RecordDraw(cmd, i);
            vkCmdEndRenderPass(cmd);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {kSize, kSize, 1};
            vkCmdCopyImageToBuffer(cmd, target[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback[i].buffer, 1, &region);
            vkEndCommandBuffer(cmd);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            vkQueueSubmit(device.graphicsQueue, 1, &submit, fences[i]);
            expected[i][0] = r;
            expected[i][1] = g;
            expected[i][2] = b;
            submitted[i] = true;
        };
        auto frame = [&](uint32_t n, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, const char* when) {
            const std::vector<uint8_t> pixels = Solid(w, h, r, g, b);
            store.Set(image.imageId, pixels.data(), w, h);
            draw(n, r, g, b, when);
        };

        uint32_t n = 0;
        for (; n < 40; ++n) frame(n, 32, 32, static_cast<uint8_t>(n * 6), static_cast<uint8_t>(250 - n * 6), 40, "same size");
        for (int k = 0; k < 10; ++k, ++n) frame(n, 48, 16, 200, static_cast<uint8_t>(k * 20), 90, "after a size change");
        for (uint32_t i = 0; i < kFrames; ++i) verify(i, "before removing");
        store.Remove(image.imageId);
        for (int k = 0; k < 10; ++k, ++n) frame(n, 48, 16, 10, 20, static_cast<uint8_t>(30 + k * 20), "set again after removal");
        for (uint32_t i = 0; i < kFrames; ++i) verify(i, "last frames");

        // More image files than the descriptor pool holds, each drawn once in turn (a scrolled list of thumbnails):
        // the least recently drawn are freed, so every one still draws, and drawn again after eviction it loads again.
        {
            const std::filesystem::path folder = std::filesystem::temp_directory_path() / "HUIDynamicUploadTests";
            std::filesystem::create_directories(folder);
            constexpr uint32_t kFiles = 700; // past the pool's 512 sets
            auto colour = [](uint32_t k) {
                return std::array<uint8_t, 3>{uint8_t(k % 251), uint8_t((k * 7) % 253), uint8_t(255 - k % 200)};
            };
            for (uint32_t k = 0; k < kFiles; ++k) WriteTga(folder / ("image" + std::to_string(k) + ".tga"), colour(k));
            for (uint32_t i = 0; i < kFrames; ++i) verify(i, "before the image files");
            std::vector<HUI::UIDrawCommand> files(1);
            for (uint32_t k = 0; k <= kFiles; ++k, ++n) {
                const uint32_t which = k == kFiles ? 0 : k; // the first file again, long since evicted
                HUI::UIDrawImageCommand fileImage = image;
                fileImage.imageId = (folder / ("image" + std::to_string(which) + ".tga")).string();
                files[0] = fileImage;
                hui.SetDrawCommands(files);
                const auto c = colour(which);
                draw(n, c[0], c[1], c[2], "an image file");
            }
            for (uint32_t i = 0; i < kFrames; ++i) verify(i, "after the image files");
            pass &= Check(hui.GetLoadedFileImageCount() <= HUI::VulkanHUIRenderer::kMaxFileImages,
                          "image files past the limit are freed");
            hui.SetDrawCommands(commandList);
            std::error_code ec;
            std::filesystem::remove_all(folder, ec);
        }

        // Staged but never recorded: Shutdown must release it cleanly.
        const std::vector<uint8_t> last = Solid(48, 16, 1, 2, 3);
        store.Set(image.imageId, last.data(), 48, 16);
        hui.PrepareFrame();
        vkDeviceWaitIdle(dev);
        hui.Shutdown();
        store.Remove(image.imageId);

        for (uint32_t i = 0; i < kFrames; ++i) {
            vkDestroyFence(dev, fences[i], nullptr);
            readback[i].Destroy(device.allocator);
            vkDestroyFramebuffer(dev, framebuffer[i], nullptr);
            vkDestroyImageView(dev, targetView[i], nullptr);
            vmaDestroyImage(device.allocator, target[i], targetMemory[i]);
        }
        vkDestroyRenderPass(dev, renderPass, nullptr);
        device.Cleanup();
    }
    if (messenger) {
        auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy) destroy(instance, messenger, nullptr);
    }
    vkDestroyInstance(instance, nullptr);

    pass &= Check(g_validationErrors == 0, "no Vulkan validation errors");
    std::cout << (pass ? "HUIDynamicUploadTests passed" : "HUIDynamicUploadTests FAILED")
              << (validation ? " (with validation)\n" : " (validation layer not installed)\n");
    return pass ? 0 : 1;
}
