#pragma once
#include <vulkan/vulkan.h>
#include <GLFW/glfw3.h>
#include <vector>
#include <cstdint>
#include <string>
#include "vk_mem_alloc.h"
#include "NativeSurface.h"
#include "PipelineCacheFile.h"

class VulkanDevice {
public:
    VkInstance instance{};
    VkPhysicalDevice physicalDevice{};
    VkDevice device{};
    VkQueue graphicsQueue{};
    VkQueue presentQueue{};
    VkSurfaceKHR surface{};
    VkCommandPool commandPool{};
    VmaAllocator allocator{}; // ✅ VMA allocator
    
    uint32_t graphicsFamily = UINT32_MAX;
    uint32_t presentFamily  = UINT32_MAX;

    /** What createLogicalDevice actually enabled, for diagnostics (supported features are queried separately). */
    std::vector<std::string> enabledExtensions;
    VkPhysicalDeviceFeatures enabledFeatures{};
    /// Descriptor sets with the material texture array need update-after-bind pools: the driver allows fewer textures otherwise.
    bool textureSetsUpdateAfterBind = false;

    /** Persistent pipeline cache, loaded at init and saved by Cleanup(); every pipeline creation uses it. */
    VkPipelineCache pipelineCache{};
    /** How the cache started, for diagnostics: "loaded N bytes", "empty: <reason>" or "disabled". */
    std::string pipelineCacheStatus;

    /** True when the logical device enabled fillModeNonSolid (wireframe rasterization). */
    bool SupportsFillModeNonSolid() const { return m_fillModeNonSolid; }

    // Extension entry points, loaded only when SupportsRayQuery().
    struct RayTracingFunctions {
        PFN_vkCreateAccelerationStructureKHR createAccelerationStructure = nullptr;
        PFN_vkDestroyAccelerationStructureKHR destroyAccelerationStructure = nullptr;
        PFN_vkGetAccelerationStructureBuildSizesKHR getBuildSizes = nullptr;
        PFN_vkCmdBuildAccelerationStructuresKHR cmdBuildAccelerationStructures = nullptr;
        PFN_vkGetAccelerationStructureDeviceAddressKHR getAccelerationStructureAddress = nullptr;
        PFN_vkCmdCopyAccelerationStructureKHR cmdCopyAccelerationStructure = nullptr;
        PFN_vkCmdWriteAccelerationStructuresPropertiesKHR cmdWriteAccelerationStructuresProperties = nullptr;
    };
    /** True when VK_KHR_ray_query, acceleration structures and buffer device addresses are enabled. */
    bool SupportsRayQuery() const { return m_rayQuery; }
    // One line for logs and benchmark reports: GPU, driver, Vulkan version, ray queries and device-local memory.
    std::string DescribeCapabilities() const;
    bool SupportsStorageImageExtendedFormats() const { return m_storageImageExtendedFormats; }
    const RayTracingFunctions& RayTracing() const { return m_rayTracing; }

    // Legacy GLFW-based initialization (runtime/legacy editor path)
    void Init(GLFWwindow* window, VkInstance instance);
    
    // Two-phase initialization for Qt editor:
    // Phase 1: Initialize device without surface (call once at startup)
    void InitWithoutSurface(VkInstance instance);
    
    // Phase 2: Create/recreate surface from native handle (can be called multiple times)
    // Returns true on success. If a surface already exists, it will be destroyed first.
    bool AttachToSurface(const Hephaestus::NativeSurface& nativeSurface);
    
    // Destroy only the surface (for detaching from Qt viewport before shutdown)
    void DestroySurface();
    
    void Cleanup();

private:
    // Internal helper to create Win32 surface
    bool createWin32Surface(void* hwnd);

    void pickPhysicalDevice();
    void findQueueFamilies(VkPhysicalDevice pd);
    void createLogicalDevice();
    void createCommandPool();
    void createAllocator();
    void createPipelineCache();
    void savePipelineCache();
    Hephaestus::PipelineCacheData m_loadedPipelineCache; // without its data

    bool m_fillModeNonSolid = false;
    bool m_rayQuery = false;
    bool m_storageImageExtendedFormats = false;
    RayTracingFunctions m_rayTracing;
};
