#define VMA_IMPLEMENTATION
#include "VulkanDevice.h"
#include "vk_mem_alloc.h"
#include "AppConfig.h"
#include "Core/AppPaths.h"
#include "RenderProfiling.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

#ifdef __APPLE__
#include <vulkan/vulkan_metal.h>
#endif

void VulkanDevice::Init(GLFWwindow *window, VkInstance inInstance) {
  instance = inInstance;

  // Create window surface
  if (glfwCreateWindowSurface(instance, window, nullptr, &surface) !=
      VK_SUCCESS)
    throw std::runtime_error("Failed to create window surface");

  // Select GPU + create queues
  pickPhysicalDevice();
  findQueueFamilies(physicalDevice);
  createLogicalDevice();
  createCommandPool();
  createAllocator();
  createPipelineCache();

  std::cout << "Vulkan device initialized.\n";
}

void VulkanDevice::InitWithoutSurface(VkInstance inInstance) {
  instance = inInstance;
  surface = VK_NULL_HANDLE; // No surface yet

  std::cout << "[VulkanDevice] InitWithoutSurface: enumerating GPUs\n";

  // Select GPU
  pickPhysicalDevice();
  
  std::cout << "[VulkanDevice] InitWithoutSurface: creating logical device\n";
  
  // Find queue families without surface (graphics-only for now)
  // Present family will be validated when AttachToSurface is called
  uint32_t qCount = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &qCount, nullptr);
  std::vector<VkQueueFamilyProperties> props(qCount);
  vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &qCount, props.data());

  for (uint32_t i = 0; i < qCount; ++i) {
    if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && graphicsFamily == UINT32_MAX) {
      graphicsFamily = i;
      // Assume same family can present (validated later in AttachToSurface)
      presentFamily = i;
      break;
    }
  }
  
  if (graphicsFamily == UINT32_MAX) {
    throw std::runtime_error("No graphics queue family found");
  }
  
  createLogicalDevice();
  createCommandPool();
  createAllocator();
  createPipelineCache();

  std::cout << "Vulkan device initialized (without surface).\n";
}

bool VulkanDevice::AttachToSurface(const Hephaestus::NativeSurface& nativeSurface) {
  if (!nativeSurface.IsValid()) {
    std::cerr << "[VulkanDevice] AttachToSurface: Invalid native surface\n";
    return false;
  }

  // Destroy existing surface if any
  DestroySurface();

#ifdef _WIN32
  if (!createWin32Surface(nativeSurface.windowHandle)) {
    std::cerr << "[VulkanDevice] Failed to create Win32 surface\n";
    return false;
  }
#elif defined(__APPLE__)
  VkMetalSurfaceCreateInfoEXT createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
  createInfo.pLayer = nativeSurface.windowHandle;
  if (vkCreateMetalSurfaceEXT(instance, &createInfo, nullptr, &surface) != VK_SUCCESS) {
    std::cerr << "[VulkanDevice] Failed to create Metal surface\n";
    return false;
  }
#else
  std::cerr << "[VulkanDevice] AttachToSurface: Platform not supported yet\n";
  return false;
#endif

  // Validate that our queue family supports present on this surface
  VkBool32 presentSupport = VK_FALSE;
  vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, presentFamily, surface, &presentSupport);
  if (!presentSupport) {
    std::cerr << "[VulkanDevice] Warning: Current queue family doesn't support present on this surface\n";
    // Try to find another queue family that supports present
    uint32_t qCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &qCount, nullptr);
    for (uint32_t i = 0; i < qCount; ++i) {
      vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, i, surface, &presentSupport);
      if (presentSupport) {
        presentFamily = i;
        std::cout << "[VulkanDevice] Found alternative present queue family: " << i << "\n";
        break;
      }
    }
    if (!presentSupport) {
      std::cerr << "[VulkanDevice] No queue family supports present on this surface!\n";
      DestroySurface();
      return false;
    }
  }

  std::cout << "[VulkanDevice] Attached to native surface (" 
            << nativeSurface.width << "x" << nativeSurface.height << ")\n";
  return true;
}

bool VulkanDevice::createWin32Surface(void* hwnd) {
#ifdef _WIN32
  VkWin32SurfaceCreateInfoKHR createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
  createInfo.hwnd = static_cast<HWND>(hwnd);
  createInfo.hinstance = GetModuleHandle(nullptr);
  
  if (vkCreateWin32SurfaceKHR(instance, &createInfo, nullptr, &surface) != VK_SUCCESS) {
    return false;
  }
  return true;
#else
  (void)hwnd;
  return false;
#endif
}

void VulkanDevice::DestroySurface() {
  if (surface != VK_NULL_HANDLE) {
    // Note: Caller should ensure device is idle before calling this
    vkDestroySurfaceKHR(instance, surface, nullptr);
    surface = VK_NULL_HANDLE;
    std::cout << "[VulkanDevice] Surface destroyed\n";
  }
}

void VulkanDevice::Cleanup() {
  // First wait for GPU to be idle (if device exists)
  if (device != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(device);
  }
  
  // Destroy surface before device
  DestroySurface();
  
  if (pipelineCache) {
    savePipelineCache();
    Hephaestus::SetDefaultPipelineCache(device, VK_NULL_HANDLE);
    vkDestroyPipelineCache(device, pipelineCache, nullptr);
    pipelineCache = VK_NULL_HANDLE;
  }

  // Destroy allocator (uses device)
  if (allocator) {
    vmaDestroyAllocator(allocator);
    allocator = nullptr;
  }

  // Finally destroy device
  if (device != VK_NULL_HANDLE) {
    if (commandPool) {
      vkDestroyCommandPool(device, commandPool, nullptr);
      commandPool = VK_NULL_HANDLE;
    }
    vkDestroyDevice(device, nullptr);
    device = VK_NULL_HANDLE;
  }
}

// ---------- internals ----------

void VulkanDevice::pickPhysicalDevice() {
  uint32_t count = 0;
  vkEnumeratePhysicalDevices(instance, &count, nullptr);
  std::cout << "[VulkanDevice] Physical devices: " << count << "\n";
  if (count == 0)
    throw std::runtime_error("No Vulkan devices found!");

  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(instance, &count, devices.data());

  for (uint32_t i = 0; i < count; ++i) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(devices[i], &props);
    std::cout << "[VulkanDevice] GPU[" << i << "]: " << props.deviceName
              << " type=" << props.deviceType
              << " api=" << VK_VERSION_MAJOR(props.apiVersion) << "."
              << VK_VERSION_MINOR(props.apiVersion) << "."
              << VK_VERSION_PATCH(props.apiVersion) << "\n";
  }

  physicalDevice = devices[0];
  VkPhysicalDeviceProperties selected{};
  vkGetPhysicalDeviceProperties(physicalDevice, &selected);
  std::cout << "[VulkanDevice] Selected GPU: " << selected.deviceName << "\n";
}

void VulkanDevice::findQueueFamilies(VkPhysicalDevice pd) {
  uint32_t qCount = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, nullptr);
  std::vector<VkQueueFamilyProperties> props(qCount);
  vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, props.data());

  for (uint32_t i = 0; i < qCount; ++i) {
    if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
        graphicsFamily == UINT32_MAX)
      graphicsFamily = i;

    VkBool32 present = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present);
    if (present && presentFamily == UINT32_MAX)
      presentFamily = i;
  }

  if (graphicsFamily == UINT32_MAX || presentFamily == UINT32_MAX)
    throw std::runtime_error("Required queue families not found");
}

void VulkanDevice::createLogicalDevice() {
  float priority = 1.0f;
  std::vector<VkDeviceQueueCreateInfo> qInfos;
  std::set<uint32_t> uniqueFamilies = {graphicsFamily, presentFamily};

  for (uint32_t family : uniqueFamilies) {
    VkDeviceQueueCreateInfo q{};
    q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    qInfos.push_back(q);
  }

  std::vector<const char *> deviceExtensions = {
      VK_KHR_SWAPCHAIN_EXTENSION_NAME};

  VkPhysicalDeviceFeatures supportedFeatures{};
  vkGetPhysicalDeviceFeatures(physicalDevice, &supportedFeatures);

  if (!supportedFeatures.samplerAnisotropy)
    throw std::runtime_error("Required sampler anisotropy support missing");

  if (!supportedFeatures.shaderSampledImageArrayDynamicIndexing)
    throw std::runtime_error(
        "Required sampled image array dynamic indexing support missing");

  VkPhysicalDeviceFeatures features{};
  features.samplerAnisotropy = VK_TRUE;
  features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
  m_fillModeNonSolid = supportedFeatures.fillModeNonSolid == VK_TRUE;
  // Probe GI stores to rg16f images, which SPIR-V treats as an extended storage format.
  m_storageImageExtendedFormats = supportedFeatures.shaderStorageImageExtendedFormats == VK_TRUE;
  features.shaderStorageImageExtendedFormats = supportedFeatures.shaderStorageImageExtendedFormats;
  if (m_fillModeNonSolid) {
    features.fillModeNonSolid = VK_TRUE;
  }
  // 16-bit shader arithmetic where the GPU has it: AMD's FSR 3.1 runtime picks its fp16 shaders from what the
  // device reports, so the device must also enable them.
  features.shaderInt16 = supportedFeatures.shaderInt16;
  // Optional hardware ray queries for probe GI: needs Vulkan 1.2 buffer device addresses plus the KHR extensions.
  VkPhysicalDeviceProperties deviceProps{};
  vkGetPhysicalDeviceProperties(physicalDevice, &deviceProps);
  uint32_t extensionCount = 0;
  vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, nullptr);
  std::vector<VkExtensionProperties> available(extensionCount);
  vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, available.data());
  auto hasExtension = [&](const char* name) {
    return std::any_of(available.begin(), available.end(),
                       [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
  };
  // Required when advertised (MoltenVK); conformant drivers such as KosmicKrisp don't expose it.
  if (hasExtension("VK_KHR_portability_subset"))
    deviceExtensions.push_back("VK_KHR_portability_subset");
  VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
  VkPhysicalDeviceAccelerationStructureFeaturesKHR accelFeatures{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
  VkPhysicalDeviceVulkan12Features vulkan12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  accelFeatures.pNext = &rayQueryFeatures;
  vulkan12.pNext = &accelFeatures;
  VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  features2.pNext = &vulkan12;
  m_rayQuery = false;
  if (deviceProps.apiVersion >= VK_API_VERSION_1_2 &&
      hasExtension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
      hasExtension(VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
      hasExtension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)) {
    vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
    m_rayQuery = vulkan12.bufferDeviceAddress && accelFeatures.accelerationStructure && rayQueryFeatures.rayQuery;
  }

  // Lets a ray-tracing GPU run the path every other GPU takes (testing the fallbacks).
  if (const char* off = std::getenv("HEPHAESTUS_DISABLE_RAY_TRACING"); off && off[0] != '\0' && off[0] != '0') {
    m_rayQuery = false;
  }

  VkPhysicalDeviceRayQueryFeaturesKHR enableRayQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
  enableRayQuery.rayQuery = VK_TRUE;
  VkPhysicalDeviceAccelerationStructureFeaturesKHR enableAccel{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
  enableAccel.accelerationStructure = VK_TRUE;
  enableAccel.pNext = &enableRayQuery;
  VkPhysicalDeviceVulkan12Features supported12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  if (deviceProps.apiVersion >= VK_API_VERSION_1_2) {
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    query.pNext = &supported12;
    vkGetPhysicalDeviceFeatures2(physicalDevice, &query);
  }
  VkPhysicalDeviceVulkan12Features enable12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  enable12.bufferDeviceAddress = m_rayQuery ? VK_TRUE : VK_FALSE;
  enable12.shaderFloat16 = supported12.shaderFloat16;
  enable12.pNext = m_rayQuery ? &enableAccel : nullptr;
  VkPhysicalDeviceFeatures2 enable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  enable.features = features;
  enable.pNext = &enable12;

  VkDeviceCreateInfo ci{};
  ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  ci.queueCreateInfoCount = static_cast<uint32_t>(qInfos.size());
  ci.pQueueCreateInfos = qInfos.data();
  if (m_rayQuery) {
    deviceExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
    deviceExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    deviceExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    ci.pNext = &enable;
  } else if (deviceProps.apiVersion >= VK_API_VERSION_1_2) {
    ci.pNext = &enable;
  } else {
    ci.pEnabledFeatures = &features;
  }
  ci.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
  ci.ppEnabledExtensionNames = deviceExtensions.data();

  if (vkCreateDevice(physicalDevice, &ci, nullptr, &device) != VK_SUCCESS)
    throw std::runtime_error("Failed to create logical device");
  enabledExtensions.assign(deviceExtensions.begin(), deviceExtensions.end());
  enabledFeatures = features;

  if (m_rayQuery) {
    m_rayTracing.createAccelerationStructure = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR"));
    m_rayTracing.destroyAccelerationStructure = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"));
    m_rayTracing.getBuildSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR"));
    m_rayTracing.cmdBuildAccelerationStructures = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR"));
    m_rayTracing.getAccelerationStructureAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR"));
    m_rayTracing.cmdCopyAccelerationStructure = reinterpret_cast<PFN_vkCmdCopyAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkCmdCopyAccelerationStructureKHR"));
    m_rayTracing.cmdWriteAccelerationStructuresProperties =
        reinterpret_cast<PFN_vkCmdWriteAccelerationStructuresPropertiesKHR>(
            vkGetDeviceProcAddr(device, "vkCmdWriteAccelerationStructuresPropertiesKHR"));
    std::cout << "[VulkanDevice] Hardware ray queries enabled\n";
  }

  vkGetDeviceQueue(device, graphicsFamily, 0, &graphicsQueue);
  vkGetDeviceQueue(device, presentFamily, 0, &presentQueue);
}

std::string VulkanDevice::DescribeCapabilities() const {
  if (!physicalDevice) return "no GPU";
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(physicalDevice, &props);
  VkPhysicalDeviceMemoryProperties memory{};
  vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memory);
  uint64_t deviceLocal = 0;
  for (uint32_t heap = 0; heap < memory.memoryHeapCount; ++heap) {
    if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) deviceLocal += memory.memoryHeaps[heap].size;
  }
  std::string text = props.deviceName;
  text += ", driver 0x";
  char driver[16];
  std::snprintf(driver, sizeof(driver), "%08X", props.driverVersion);
  text += driver;
  text += ", Vulkan " + std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." +
          std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + "." +
          std::to_string(VK_API_VERSION_PATCH(props.apiVersion));
  text += m_rayQuery ? ", ray queries" : ", no ray queries";
  text += ", " + std::to_string(deviceLocal / (1024ull * 1024ull)) + " MB device-local";
  return text;
}

void VulkanDevice::createAllocator() {
  VmaAllocatorCreateInfo allocatorInfo{};
  allocatorInfo.physicalDevice = physicalDevice;
  allocatorInfo.device = device;
  allocatorInfo.instance = instance;
  // VMA grows its blocks up to this size. Its default of 256 MB leaves up to half of a small scene's memory unused.
  allocatorInfo.preferredLargeHeapBlockSize = VkDeviceSize(64) << 20;
  if (m_rayQuery) {
    allocatorInfo.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_2;
  }

  if (vmaCreateAllocator(&allocatorInfo, &allocator) != VK_SUCCESS)
    throw std::runtime_error("Failed to create VMA allocator");
}

void VulkanDevice::createCommandPool() {
  VkCommandPoolCreateInfo pool{};
  pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pool.queueFamilyIndex = graphicsFamily;
  pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

  if (vkCreateCommandPool(device, &pool, nullptr, &commandPool) != VK_SUCCESS)
    throw std::runtime_error("Failed to create command pool");
}

namespace {
// File layout: magic, payload size, FNV-1a of the payload, then the driver's cache blob.
constexpr char kCacheMagic[8] = {'H', 'P', 'C', 'A', 'C', 'H', 'E', '1'};
constexpr uint64_t kMaxCacheBytes = 512ull * 1024 * 1024;

uint64_t Fnv1a(const std::vector<char>& data)
{
  uint64_t hash = 1469598103934665603ull;
  for (char c : data) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
  return hash;
}

std::filesystem::path PipelineCachePath(const VkPhysicalDeviceProperties& props)
{
  const std::filesystem::path root = Hephaestus::UserDataFor(HEPHAESTUS_ORGANIZATION);
  if (root.empty()) return {};
  return root / "PipelineCache" /
         ("vk-" + std::to_string(props.vendorID) + "-" + std::to_string(props.deviceID) + ".bin");
}

// Returns the payload if the file is intact and was written by this exact device and driver cache version.
std::vector<char> ReadPipelineCache(const std::filesystem::path& path, const VkPhysicalDeviceProperties& props,
                                    std::string& reason)
{
  std::ifstream in(path, std::ios::binary);
  if (!in) { reason = "no cache file"; return {}; }
  char magic[sizeof(kCacheMagic)]{};
  uint64_t size = 0, hash = 0;
  in.read(magic, sizeof(magic));
  in.read(reinterpret_cast<char*>(&size), sizeof(size));
  in.read(reinterpret_cast<char*>(&hash), sizeof(hash));
  if (!in || std::memcmp(magic, kCacheMagic, sizeof(magic)) != 0 || size > kMaxCacheBytes) {
    reason = "unrecognised cache file";
    return {};
  }
  std::vector<char> data(static_cast<size_t>(size));
  in.read(data.data(), static_cast<std::streamsize>(data.size()));
  if (!in || Fnv1a(data) != hash) { reason = "cache file is truncated or corrupt"; return {}; }

  VkPipelineCacheHeaderVersionOne header{};
  if (data.size() < sizeof(header)) { reason = "cache blob too small"; return {}; }
  std::memcpy(&header, data.data(), sizeof(header));
  if (header.headerSize < sizeof(header) || header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE ||
      header.vendorID != props.vendorID || header.deviceID != props.deviceID ||
      std::memcmp(header.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) != 0) {
    reason = "cache was written by a different device or driver";
    return {};
  }
  return data;
}
} // namespace

void VulkanDevice::createPipelineCache() {
  const char* toggle = std::getenv("HEPHAESTUS_PIPELINE_CACHE");
  const bool persistent = !(toggle && std::strcmp(toggle, "0") == 0);
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(physicalDevice, &props);
  // Creation feedback (core in 1.3; the instance asks for 1.3) reports application pipeline cache hits and misses.
  Hephaestus::Costs().pipelineFeedback = props.apiVersion >= VK_API_VERSION_1_3;

  std::vector<char> data;
  std::string reason = "disabled";
  if (persistent) {
    const std::filesystem::path path = PipelineCachePath(props);
    if (path.empty()) reason = "no per-user data folder";
    else data = ReadPipelineCache(path, props, reason);
  }

  VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  info.initialDataSize = data.size();
  info.pInitialData = data.empty() ? nullptr : data.data();
  if (vkCreatePipelineCache(device, &info, nullptr, &pipelineCache) != VK_SUCCESS && !data.empty()) {
    // The driver rejected data that passed our checks; start empty rather than fail.
    info.initialDataSize = 0;
    info.pInitialData = nullptr;
    reason = "driver rejected cache data";
    data.clear();
    if (vkCreatePipelineCache(device, &info, nullptr, &pipelineCache) != VK_SUCCESS) pipelineCache = VK_NULL_HANDLE;
  }
  if (!pipelineCache) {
    pipelineCacheStatus = "unavailable";
    return;
  }
  pipelineCacheStatus = !persistent ? "disabled" : data.empty() ? "empty: " + reason
                                                             : "loaded " + std::to_string(data.size()) + " bytes";
  if (!persistent) {
    // HEPHAESTUS_PIPELINE_CACHE=0 measures cold pipeline creation: no shared cache at all.
    vkDestroyPipelineCache(device, pipelineCache, nullptr);
    pipelineCache = VK_NULL_HANDLE;
    return;
  }
  Hephaestus::SetDefaultPipelineCache(device, pipelineCache);
  std::cout << "[VulkanDevice] Pipeline cache " << pipelineCacheStatus << "\n";
}

void VulkanDevice::savePipelineCache() {
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(physicalDevice, &props);
  const std::filesystem::path path = PipelineCachePath(props);
  size_t size = 0;
  if (path.empty() || vkGetPipelineCacheData(device, pipelineCache, &size, nullptr) != VK_SUCCESS || size == 0) return;
  std::vector<char> data(size);
  if (vkGetPipelineCacheData(device, pipelineCache, &size, data.data()) != VK_SUCCESS) return;
  data.resize(size);

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  // Write beside the target and rename so a crash mid-write never leaves a half-written cache.
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    const uint64_t payload = data.size(), hash = Fnv1a(data);
    out.write(kCacheMagic, sizeof(kCacheMagic));
    out.write(reinterpret_cast<const char*>(&payload), sizeof(payload));
    out.write(reinterpret_cast<const char*>(&hash), sizeof(hash));
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) {
      std::cerr << "[VulkanDevice] Could not write pipeline cache " << temp.string() << "\n";
      std::filesystem::remove(temp, ec);
      return;
    }
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::cerr << "[VulkanDevice] Could not replace pipeline cache: " << ec.message() << "\n";
    std::filesystem::remove(temp, ec);
  }
}
