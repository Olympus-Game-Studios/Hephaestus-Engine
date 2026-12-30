#include "RendererDiagnostics.h"

#include "EngineFrameRenderer.h"
#include "RenderProfiling.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace Hephaestus {
namespace {
using Json = nlohmann::json;

std::string VersionString(uint32_t v)
{
    return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." +
           std::to_string(VK_API_VERSION_PATCH(v));
}

std::string DriverVersionString(uint32_t vendorId, uint32_t v)
{
    if (vendorId == 0x10DE) {  // NVIDIA packs 10.8.8.6 bits
        return std::to_string((v >> 22) & 0x3FF) + "." + std::to_string((v >> 14) & 0xFF) + "." +
               std::to_string((v >> 6) & 0xFF) + "." + std::to_string(v & 0x3F);
    }
#ifdef _WIN32
    if (vendorId == 0x8086) return std::to_string(v >> 14) + "." + std::to_string(v & 0x3FFF);
#endif
    return VersionString(v);
}

const char* DeviceTypeName(VkPhysicalDeviceType type)
{
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
    default: return "other";
    }
}

const char* PresentModeName(VkPresentModeKHR mode)
{
    switch (mode) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
    case VK_PRESENT_MODE_FIFO_KHR: return "fifo";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifoRelaxed";
    default: return "other";
    }
}

Json ToJson(const TimeSummary& s)
{
    return {{"count", s.count}, {"mean", s.mean}, {"median", s.median}, {"p95", s.p95},
            {"p99", s.p99},     {"min", s.min},   {"max", s.max}};
}

Json ToJson(const FrameSample& s)
{
    Json passes = Json::object();
    for (size_t i = 0; i < kGpuPassCount; ++i) {
        if (s.gpuPassMs[i] >= 0.0f) passes[GpuPassName(static_cast<GpuPass>(i))] = s.gpuPassMs[i];
    }
    return {{"frame", s.frame},
            {"cpuFrameMs", s.cpuFrameMs},
            {"cpuWaitMs", s.cpuWaitMs},
            {"cpuPrepareMs", s.cpuPrepareMs},
            {"cpuRecordMs", s.cpuRecordMs},
            {"cpuSubmitMs", s.cpuSubmitMs},
            {"frameIntervalMs", s.frameIntervalMs},
            {"gpuFrameMs", s.gpuFrameMs},
            {"gpuPassMs", std::move(passes)},
            {"draws", s.draws},
            {"dispatches", s.dispatches},
            {"accelerationStructureBuilds", s.accelerationStructureBuilds},
            {"indexedTriangles", s.indexedTriangles},
            {"vmaBytes", s.vmaBytes},
            {"vmaUsedBytes", s.vmaUsedBytes},
            {"uploadBytes", s.uploadBytes},
            {"resourceUploadBytes", s.resourceUploadBytes},
            {"renderScene",
             {{"syncMs", s.sceneSyncMs},
              {"objects", s.sceneObjects},
              {"created", s.sceneCreated},
              {"destroyed", s.sceneDestroyed},
              {"transformChanged", s.sceneTransformChanged},
              {"contentChanged", s.sceneContentChanged},
              {"posesChanged", s.scenePosesChanged},
              {"memoryBytes", s.sceneMemoryBytes}}},
            {"visibility",
             {{"mode", VisibilityModeName(static_cast<VisibilityMode>(s.visibilityMode))},
              {"candidates", s.visibilityCandidates},
              {"eligible", s.visibilityEligible},
              {"visible", s.visibilityEligible - s.visibilityCulled},
              {"culled", s.visibilityCulled},
              {"fallback", s.visibilityFallback},
              {"boxesTested", s.visibilityBoxesTested},
              {"queryMs", s.visibilityQueryMs},
              {"spatialUpdateMs", s.spatialUpdateMs},
              {"spatialBuildMs", s.spatialBuildMs},
              {"spatialTreeObjects", s.spatialTreeObjects},
              {"spatialListObjects", s.spatialListObjects},
              {"spatialMemoryBytes", s.spatialMemoryBytes},
              {"mainDraws", s.mainDraws},
              {"mainTriangles", s.mainTriangles},
              {"mainDrawsBeforeCulling", s.mainDraws + s.mainCulledDraws},
              {"mainTrianglesBeforeCulling", s.mainTriangles + s.mainCulledTriangles}}},
            {"instancing",
             {{"enabled", s.instancing},
              {"mainInstances", s.mainInstances},
              {"mainBatches", s.mainBatches},
              {"mainInstancedBatches", s.mainInstancedBatches},
              {"mainSingleBatches", s.mainBatches - s.mainInstancedBatches},
              {"mainAverageBatch", s.mainBatches ? double(s.mainInstances) / s.mainBatches : 0.0},
              {"mainLargestBatch", s.mainLargestBatch},
              {"translucentDraws", s.translucentDraws},
              {"shadowInstances", s.shadowInstances},
              {"shadowBatches", s.shadowBatches},
              {"uniqueMaterials", s.uniqueMaterials},
              {"materialCapacity", s.materialCapacity},
              {"materialOverflow", s.materialOverflow},
              {"instanceOverflow", s.instanceOverflow},
              {"pipelineBinds", s.pipelineBinds},
              {"descriptorBinds", s.descriptorBinds},
              {"rowsWritten", s.instanceRowsWritten},
              {"uploadBytes", s.instanceUploadBytes},
              {"bufferBytes", s.instanceBufferBytes},
              {"batchBuildMs", s.batchBuildMs},
              {"mainPrepareMs", s.mainPrepareMs},
              {"mainBatchMs", s.mainBatchMs},
              {"uploadMs", s.instanceUploadMs}}},
            {"materials",
             {{"cache", s.materialCache},
              {"entries", s.uniqueMaterials},
              {"ids", s.materialIds},
              {"capacity", s.materialCapacity},
              {"recordHits", s.materialRecordHits},
              {"recordMisses", s.materialRecordMisses},
              {"sharedMisses", s.materialSharedMisses},
              {"entriesUploaded", s.materialEntriesUploaded},
              {"fullUpload", s.materialFullUpload},
              {"uploadBytes", s.materialUploadBytes},
              {"created", s.materialsCreated},
              {"freed", s.materialsFreed},
              {"resolveMs", s.materialResolveMs},
              {"syncMs", s.materialSyncMs},
              {"registryBytes", s.materialRegistryBytes},
              {"cacheBytes", s.materialCacheBytes},
              {"identities", s.materialIdentities},
              {"identityBytes", s.materialIdentityBytes},
              {"graphPrograms", s.graphPrograms},
              {"graphBindings", s.graphBindings},
              {"programLoadsTotal", s.programLoadsTotal},
              {"programReusesTotal", s.programReusesTotal},
              {"pipelinesCreatedTotal", s.pipelinesCreatedTotal},
              {"pipelineCreateMs", s.pipelineCreateMs},
              {"pipelinesPreparedTotal", s.pipelinesPreparedTotal},
              {"pipelinesLateTotal", s.pipelinesLateTotal},
              {"pipelinesDrawTimeTotal", s.pipelinesDrawTimeTotal},
              {"pipelinePrepareMs", s.pipelinePrepareMs},
              {"pipelinePrepareRecords", s.pipelinePrepareRecords},
              {"pipelinesRetiredTotal", s.pipelinesRetiredTotal},
              {"pipelinesRetiredPending", s.pipelinesRetiredPending},
              {"parameterBlocks", s.parameterBlocks},
              {"parameterValues", s.parameterValues},
              {"parameterBlocksUploaded", s.parameterBlocksUploaded},
              {"parameterUploadBytes", s.parameterUploadBytes},
              {"parameterBufferBytes", s.parameterBufferBytes},
              {"invalidationsTotal", s.invalidationsTotal},
              {"materialInvalidationsTotal", s.materialInvalidationsTotal},
              {"recordsInvalidatedTotal", s.recordsInvalidatedTotal}}},
            {"shadowCulling",
             {{"mode", VisibilityModeName(static_cast<VisibilityMode>(s.shadowCullingMode))},
              {"views", s.shadowViews},
              {"casters", s.shadowCasters},
              {"collectedCasters", s.shadowCollectedRecords},
              {"eligibleRecords", s.shadowEligibleRecords},
              {"keptRecords", s.shadowKeptRecords},
              {"culledRecords", s.shadowEligibleRecords - s.shadowKeptRecords},
              {"submittedInstances", s.shadowInstances},
              {"batches", s.shadowBatches},
              {"fallback", s.shadowFallback},
              {"draws", s.shadowDraws},
              {"triangles", s.shadowTriangles},
              {"collectMs", s.shadowCollectMs},
              {"queryMs", s.shadowQueryMs},
              {"batchMs", s.shadowBatchMs},
              {"recordMs", s.shadowRecordMs},
              {"memoryBytes", s.shadowCullMemoryBytes}}}};
}

Json ToJson(const RenderCost& cost)
{
    const uint64_t count = cost.count.load(std::memory_order_relaxed);
    const double totalMs = static_cast<double>(cost.nanoseconds.load(std::memory_order_relaxed)) / 1.0e6;
    return {{"count", count},
            {"totalMs", totalMs},
            {"maxMs", static_cast<double>(cost.maxNanoseconds.load(std::memory_order_relaxed)) / 1.0e6}};
}

std::vector<VkExtensionProperties> DeviceExtensions(VkPhysicalDevice physicalDevice)
{
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> out(count);
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, out.data());
    return out;
}

bool Has(const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    return std::any_of(extensions.begin(), extensions.end(),
                       [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
}

Json CoreFeatures(const VkPhysicalDeviceFeatures& f)
{
    return {{"samplerAnisotropy", f.samplerAnisotropy == VK_TRUE},
            {"shaderSampledImageArrayDynamicIndexing", f.shaderSampledImageArrayDynamicIndexing == VK_TRUE},
            {"shaderStorageImageExtendedFormats", f.shaderStorageImageExtendedFormats == VK_TRUE},
            {"fillModeNonSolid", f.fillModeNonSolid == VK_TRUE},
            {"multiDrawIndirect", f.multiDrawIndirect == VK_TRUE},
            {"drawIndirectFirstInstance", f.drawIndirectFirstInstance == VK_TRUE},
            {"geometryShader", f.geometryShader == VK_TRUE},
            {"tessellationShader", f.tessellationShader == VK_TRUE},
            {"shaderInt64", f.shaderInt64 == VK_TRUE},
            {"shaderFloat64", f.shaderFloat64 == VK_TRUE},
            {"textureCompressionBC", f.textureCompressionBC == VK_TRUE},
            {"textureCompressionASTC_LDR", f.textureCompressionASTC_LDR == VK_TRUE},
            {"depthClamp", f.depthClamp == VK_TRUE},
            {"independentBlend", f.independentBlend == VK_TRUE},
            {"pipelineStatisticsQuery", f.pipelineStatisticsQuery == VK_TRUE},
            {"wideLines", f.wideLines == VK_TRUE}};
}

// Every allocation in a VMA detailed map is an object with a string "Type" and a numeric "Size".
void SumAllocations(const Json& node, Json& byType)
{
    if (node.is_object()) {
        const auto type = node.find("Type");
        const auto size = node.find("Size");
        if (type != node.end() && size != node.end() && type->is_string() && size->is_number()) {
            Json& entry = byType[type->get<std::string>()];
            if (entry.is_null()) entry = {{"count", 0ull}, {"bytes", 0ull}};
            entry["count"] = entry["count"].get<uint64_t>() + 1;
            entry["bytes"] = entry["bytes"].get<uint64_t>() + size->get<uint64_t>();
            return;
        }
        for (const auto& item : node.items()) SumAllocations(item.value(), byType);
    } else if (node.is_array()) {
        for (const auto& item : node) SumAllocations(item, byType);
    }
}

Json DescribeMemory(const VulkanDevice& device, bool detailed)
{
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(device.physicalDevice, &memory);
    std::vector<VmaBudget> budgets(memory.memoryHeapCount);
    vmaGetHeapBudgets(device.allocator, budgets.data());
    Json heaps = Json::array();
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        const VmaBudget& b = budgets[i];
        heaps.push_back({{"heap", i},
                         {"deviceLocal", (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0},
                         {"sizeBytes", memory.memoryHeaps[i].size},
                         {"usageBytes", b.usage},
                         {"budgetBytes", b.budget},
                         {"blockBytes", b.statistics.blockBytes},
                         {"allocationBytes", b.statistics.allocationBytes},
                         {"blockCount", b.statistics.blockCount},
                         {"allocationCount", b.statistics.allocationCount}});
    }
    // Without VK_EXT_memory_budget, VMA reports its own allocations as usage and estimates the budget.
    Json out = {{"source", "vma-estimate (VK_EXT_memory_budget not enabled)"}, {"heaps", std::move(heaps)}};
    if (detailed) {
        char* text = nullptr;
        vmaBuildStatsString(device.allocator, &text, VK_TRUE);
        if (text) {
            const Json map = Json::parse(text, nullptr, false);
            vmaFreeStatsString(device.allocator, text);
            Json byType = Json::object();
            if (!map.is_discarded()) SumAllocations(map, byType);
            byType.erase("FREE");
            out["allocationsByType"] = std::move(byType);
        }
    }
    return out;
}
} // namespace

Json DescribeDeviceCapabilities(const VulkanDevice& device, bool includeExtensionNames)
{
    Json report;
    uint32_t adapterCount = 0;
    vkEnumeratePhysicalDevices(device.instance, &adapterCount, nullptr);
    std::vector<VkPhysicalDevice> adapters(adapterCount);
    vkEnumeratePhysicalDevices(device.instance, &adapterCount, adapters.data());
    Json adapterList = Json::array();
    for (uint32_t i = 0; i < adapterCount; ++i) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(adapters[i], &p);
        adapterList.push_back({{"index", i},
                               {"name", p.deviceName},
                               {"type", DeviceTypeName(p.deviceType)},
                               {"vendorId", p.vendorID},
                               {"deviceId", p.deviceID},
                               {"apiVersion", VersionString(p.apiVersion)},
                               {"driverVersion", DriverVersionString(p.vendorID, p.driverVersion)},
                               {"selected", adapters[i] == device.physicalDevice}});
    }
    report["selectionPolicy"] = "first discrete adapter, else the first; HEPHAESTUS_GPU picks another";
    report["adapters"] = std::move(adapterList);

    const VkPhysicalDevice pd = device.physicalDevice;
    const auto extensions = DeviceExtensions(pd);
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd, &props);
    const bool v12 = props.apiVersion >= VK_API_VERSION_1_2;
    const bool v13 = props.apiVersion >= VK_API_VERSION_1_3;
    const bool asExt = Has(extensions, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
    const bool rtPipelineExt = Has(extensions, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
    const bool rayQueryExt = Has(extensions, VK_KHR_RAY_QUERY_EXTENSION_NAME);

    // Properties, chained only for structures this device can fill.
    VkPhysicalDeviceVulkan11Properties props11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES};
    VkPhysicalDeviceVulkan12Properties props12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    void** nextProps = &props2.pNext;
    auto chainProps = [&](auto& s) { *nextProps = &s; nextProps = &s.pNext; };
    if (v12) {
        chainProps(props11);
        chainProps(props12);
    }
    if (asExt) chainProps(asProps);
    if (rtPipelineExt) chainProps(rtProps);
    vkGetPhysicalDeviceProperties2(pd, &props2);

    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rqFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
    void** nextFeatures = &features2.pNext;
    auto chainFeatures = [&](auto& s) { *nextFeatures = &s; nextFeatures = &s.pNext; };
    if (v12) chainFeatures(f12);
    if (v13) chainFeatures(f13);
    if (asExt) chainFeatures(asFeatures);
    if (rayQueryExt) chainFeatures(rqFeatures);
    if (rtPipelineExt) chainFeatures(rtFeatures);
    vkGetPhysicalDeviceFeatures2(pd, &features2);

    Json selected = {{"name", props.deviceName},
                     {"type", DeviceTypeName(props.deviceType)},
                     {"vendorId", props.vendorID},
                     {"deviceId", props.deviceID},
                     {"apiVersion", VersionString(props.apiVersion)},
                     {"driverVersion", DriverVersionString(props.vendorID, props.driverVersion)},
                     {"pipelineCacheUUID", [&] {
                          std::string hex;
                          static const char* digits = "0123456789abcdef";
                          for (uint8_t b : props.pipelineCacheUUID) {
                              hex += digits[b >> 4];
                              hex += digits[b & 15];
                          }
                          return hex;
                      }()}};
    if (v12) {
        selected["driverName"] = props12.driverName;
        selected["driverInfo"] = props12.driverInfo;
    }
    report["selected"] = std::move(selected);

    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &familyCount, families.data());
    Json queues = Json::array();
    for (uint32_t i = 0; i < familyCount; ++i) {
        const VkQueueFlags flags = families[i].queueFlags;
        Json usedFor = Json::array();
        if (i == device.graphicsFamily) usedFor.push_back("graphics");
        if (i == device.presentFamily) usedFor.push_back("present");
        queues.push_back({{"index", i},
                          {"count", families[i].queueCount},
                          {"graphics", (flags & VK_QUEUE_GRAPHICS_BIT) != 0},
                          {"compute", (flags & VK_QUEUE_COMPUTE_BIT) != 0},
                          {"transfer", (flags & VK_QUEUE_TRANSFER_BIT) != 0},
                          {"timestampValidBits", families[i].timestampValidBits},
                          {"usedFor", std::move(usedFor)}});
    }
    report["queueFamilies"] = std::move(queues);
    report["queuesCreated"] = "one graphics queue and one present queue (same family when shared)";

    Json enabledNames = Json::array();
    for (const auto& name : device.enabledExtensions) enabledNames.push_back(name);
    Json ext = {{"availableCount", extensions.size()}, {"enabled", std::move(enabledNames)}};
    Json notable = Json::object();
    for (const char* name : {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                             VK_KHR_RAY_QUERY_EXTENSION_NAME, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
                             VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,
                             VK_EXT_MESH_SHADER_EXTENSION_NAME, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME,
                             VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
                             VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
                             VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME,
                             VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME,
                             "VK_KHR_portability_subset"}) {
        const bool enabled = std::find(device.enabledExtensions.begin(), device.enabledExtensions.end(), name) !=
                             device.enabledExtensions.end();
        notable[name] = {{"available", Has(extensions, name)}, {"enabled", enabled}};
    }
    ext["notable"] = std::move(notable);
    if (includeExtensionNames) {
        Json names = Json::array();
        for (const auto& e : extensions) names.push_back(e.extensionName);
        ext["available"] = std::move(names);
    }
    report["extensions"] = std::move(ext);

    Json features = {{"supported", CoreFeatures(features2.features)},
                     {"enabled", CoreFeatures(device.enabledFeatures)}};
    if (v12) {
        features["vulkan12Supported"] = {
            {"bufferDeviceAddress", f12.bufferDeviceAddress == VK_TRUE},
            {"descriptorIndexing", f12.descriptorIndexing == VK_TRUE},
            {"runtimeDescriptorArray", f12.runtimeDescriptorArray == VK_TRUE},
            {"descriptorBindingPartiallyBound", f12.descriptorBindingPartiallyBound == VK_TRUE},
            {"descriptorBindingVariableDescriptorCount", f12.descriptorBindingVariableDescriptorCount == VK_TRUE},
            {"descriptorBindingSampledImageUpdateAfterBind", f12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE},
            {"shaderSampledImageArrayNonUniformIndexing", f12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE},
            {"timelineSemaphore", f12.timelineSemaphore == VK_TRUE},
            {"hostQueryReset", f12.hostQueryReset == VK_TRUE},
            {"drawIndirectCount", f12.drawIndirectCount == VK_TRUE},
            {"scalarBlockLayout", f12.scalarBlockLayout == VK_TRUE},
            {"shaderFloat16", f12.shaderFloat16 == VK_TRUE}};
        // The device enables only bufferDeviceAddress from Vulkan 1.2, and only with ray queries.
        features["vulkan12Enabled"] = {{"bufferDeviceAddress", device.SupportsRayQuery()}};
    }
    if (v13) {
        features["vulkan13Supported"] = {{"dynamicRendering", f13.dynamicRendering == VK_TRUE},
                                         {"synchronization2", f13.synchronization2 == VK_TRUE},
                                         {"maintenance4", f13.maintenance4 == VK_TRUE}};
    }
    report["features"] = std::move(features);

    Json rt = {{"rayQuerySupported", rayQueryExt && rqFeatures.rayQuery == VK_TRUE},
               {"rayQueryEnabled", device.SupportsRayQuery()},
               {"accelerationStructureSupported", asExt && asFeatures.accelerationStructure == VK_TRUE},
               {"rayTracingPipelineSupported", rtPipelineExt && rtFeatures.rayTracingPipeline == VK_TRUE},
               {"rayTracingPipelineEnabled", false}};
    if (asExt) {
        rt["maxGeometryCount"] = asProps.maxGeometryCount;
        rt["maxInstanceCount"] = asProps.maxInstanceCount;
        rt["maxPrimitiveCount"] = asProps.maxPrimitiveCount;
        rt["minScratchOffsetAlignment"] = asProps.minAccelerationStructureScratchOffsetAlignment;
    }
    if (rtPipelineExt) {
        rt["maxRayRecursionDepth"] = rtProps.maxRayRecursionDepth;
        rt["shaderGroupHandleSize"] = rtProps.shaderGroupHandleSize;
    }
    report["rayTracing"] = std::move(rt);

    const VkPhysicalDeviceLimits& l = props.limits;
    Json bindless = {{"maxPerStageDescriptorSampledImages", l.maxPerStageDescriptorSampledImages},
                     {"maxDescriptorSetSampledImages", l.maxDescriptorSetSampledImages}};
    if (v12) {
        bindless["descriptorIndexingSupported"] = f12.descriptorIndexing == VK_TRUE;
        bindless["descriptorIndexingEnabled"] = false;
        bindless["maxUpdateAfterBindDescriptorsInAllPools"] = props12.maxUpdateAfterBindDescriptorsInAllPools;
        bindless["maxPerStageDescriptorUpdateAfterBindSampledImages"] =
            props12.maxPerStageDescriptorUpdateAfterBindSampledImages;
        bindless["maxDescriptorSetUpdateAfterBindSampledImages"] = props12.maxDescriptorSetUpdateAfterBindSampledImages;
    }
    report["bindless"] = std::move(bindless);

    Json compute = {{"maxWorkGroupCount", {l.maxComputeWorkGroupCount[0], l.maxComputeWorkGroupCount[1],
                                           l.maxComputeWorkGroupCount[2]}},
                    {"maxWorkGroupSize", {l.maxComputeWorkGroupSize[0], l.maxComputeWorkGroupSize[1],
                                          l.maxComputeWorkGroupSize[2]}},
                    {"maxWorkGroupInvocations", l.maxComputeWorkGroupInvocations},
                    {"maxSharedMemoryBytes", l.maxComputeSharedMemorySize},
                    {"graphicsQueueHasCompute",
                     device.graphicsFamily < familyCount &&
                         (families[device.graphicsFamily].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0},
                    {"asyncComputeQueueUsed", false}};
    if (v12) compute["subgroupSize"] = props11.subgroupSize;
    report["compute"] = std::move(compute);

    report["timestamps"] = {
        {"periodNs", l.timestampPeriod},
        {"computeAndGraphics", l.timestampComputeAndGraphics == VK_TRUE},
        {"graphicsQueueValidBits",
         device.graphicsFamily < familyCount ? families[device.graphicsFamily].timestampValidBits : 0u}};

    report["limits"] = {{"maxImageDimension2D", l.maxImageDimension2D},
                        {"maxImageDimension3D", l.maxImageDimension3D},
                        {"maxImageArrayLayers", l.maxImageArrayLayers},
                        {"maxBoundDescriptorSets", l.maxBoundDescriptorSets},
                        {"maxPerStageDescriptorStorageBuffers", l.maxPerStageDescriptorStorageBuffers},
                        {"maxPushConstantsSize", l.maxPushConstantsSize},
                        {"maxMemoryAllocationCount", l.maxMemoryAllocationCount},
                        {"maxSamplerAllocationCount", l.maxSamplerAllocationCount},
                        {"maxUniformBufferRange", l.maxUniformBufferRange},
                        {"maxStorageBufferRange", l.maxStorageBufferRange},
                        {"maxSamplerAnisotropy", l.maxSamplerAnisotropy},
                        {"maxColorAttachments", l.maxColorAttachments},
                        {"maxDrawIndirectCount", l.maxDrawIndirectCount},
                        {"framebufferColorSampleCounts", l.framebufferColorSampleCounts},
                        {"minUniformBufferOffsetAlignment", l.minUniformBufferOffsetAlignment},
                        {"bufferImageGranularity", l.bufferImageGranularity},
                        {"nonCoherentAtomSize", l.nonCoherentAtomSize}};

    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd, &memory);
    Json heaps = Json::array();
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        heaps.push_back({{"index", i},
                         {"sizeBytes", memory.memoryHeaps[i].size},
                         {"deviceLocal", (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0}});
    }
    Json types = Json::array();
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags f = memory.memoryTypes[i].propertyFlags;
        types.push_back({{"index", i},
                         {"heap", memory.memoryTypes[i].heapIndex},
                         {"deviceLocal", (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0},
                         {"hostVisible", (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0},
                         {"hostCoherent", (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0},
                         {"hostCached", (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0}});
    }
    report["memory"] = {{"heaps", std::move(heaps)}, {"types", std::move(types)}};
    return report;
}

Json DescribeRendererState(const EngineFrameRenderer& renderer, bool detailed)
{
    Json state;
    const VulkanDevice* device = renderer.GetDevice();
    if (!renderer.IsInitialized() || !device) return {{"available", false}};
    state["available"] = true;
    state["device"] = DescribeDeviceCapabilities(*device, detailed);
    if (const VulkanSwapchain* swapchain = renderer.GetSwapchain()) {
        state["swapchain"] = {{"width", swapchain->extent.width},
                              {"height", swapchain->extent.height},
                              {"format", static_cast<int>(swapchain->format)},
                              {"imageCount", swapchain->images.size()},
                              {"presentMode", PresentModeName(swapchain->presentMode)}};
    }
    const GpuPassTimer& timer = renderer.GpuTimer();
    state["gpuTiming"] = {{"enabled", timer.Enabled()},
                          {"periodNs", timer.PeriodNanoseconds()},
                          {"validBits", timer.ValidBits()},
                          {"method", "per-swapchain-image timestamp ranges read without waiting"}};
    state["visibilityMode"] = VisibilityModeName(renderer.GetVisibilityMode());
    state["instancing"] = renderer.GetInstancingEnabled();
    state["shadowCulling"] = VisibilityModeName(renderer.GetShadowCullingMode());
    Json views = Json::array();
    for (const EngineFrameRenderer::ShadowViewStats& view : renderer.LastShadowViews()) {
        using Kind = EngineFrameRenderer::ShadowViewStats::Kind;
        views.push_back({{"kind", view.kind == Kind::Cascade ? "cascade" : view.kind == Kind::Spot ? "spot" : "pointFace"},
                         {"index", view.index},
                         {"tile", view.tile},
                         {"eligibleRecords", view.eligibleRecords},
                         {"keptRecords", view.keptRecords},
                         {"culledRecords", view.eligibleRecords - view.keptRecords},
                         {"submittedInstances", view.submittedInstances},
                         {"batches", view.batches},
                         {"fallbackRecords", view.fallbackRecords},
                         {"boxesTested", view.boxesTested},
                         {"triangles", view.triangles},
                         {"queryMs", view.queryMs},
                         {"batchMs", view.batchMs}});
    }
    state["shadowViews"] = std::move(views);
    state["memory"] = DescribeMemory(*device, detailed);
    state["renderedFrames"] = renderer.RenderedFrameCount();
    const FrameStats& stats = renderer.GetLastFrameStats();
    state["lastFrame"] = ToJson(stats.sample);
    state["lastFrame"]["meshDraws"] = stats.drawCalls;
    state["lastFrame"]["entitiesSkipped"] = stats.entitiesSkipped;
    state["renderScene"] = {{"syncs", stats.renderScene.syncs},
                            {"objects", stats.renderScene.objects},
                            {"lights", stats.renderScene.lights},
                            {"transformsTracked", stats.renderScene.transformsTracked},
                            {"lastSyncMs", stats.renderScene.syncMs},
                            {"lastFullRebuildMs", stats.renderScene.lastFullRebuildMs},
                            {"lastFullRebuildObjects", stats.renderScene.lastFullRebuildObjects},
                            {"totalCreated", stats.renderScene.totalCreated},
                            {"totalDestroyed", stats.renderScene.totalDestroyed},
                            {"memoryBytes", stats.renderScene.memoryBytes}};
    if (const FrameSample* gpu = renderer.FrameHistory().Find(renderer.LatestGpuFrame())) {
        state["lastGpuFrame"] = ToJson(*gpu);
    }
    const EngineFrameRenderer::PipelinePreparationInfo prepare = renderer.GetPipelinePreparationInfo();
    state["pipelinePreparation"] = {{"enabled", prepare.enabled},
                                    {"threads", prepare.threads},
                                    {"passes", prepare.passes},
                                    {"totalMs", prepare.totalMs},
                                    {"buildMs", prepare.buildMs},
                                    {"longestSetMs", prepare.longestSetMs},
                                    {"longestSetFrame", prepare.longestSetFrame}};
    const RenderCosts& costs = Costs();
    state["costs"] = {{"graphicsPipelines", ToJson(costs.graphicsPipelines)},
                      {"computePipelines", ToJson(costs.computePipelines)},
                      {"shaderModules", ToJson(costs.shaderModules)},
                      {"pipelineCacheFeedback",
                       {{"available", costs.pipelineFeedback.load()},
                        {"hits", costs.pipelineCacheHits.load()},
                        {"misses", costs.pipelineCacheMisses.load()}}},
                      {"textureLoads", ToJson(costs.textureLoads)},
                      {"meshUploads", ToJson(costs.meshUploads)},
                      {"pipelineCache", device ? device->pipelineCacheStatus : std::string()}};
    return state;
}

Json SummarizeRendererProfile(const EngineFrameRenderer& renderer, uint64_t firstFrame, uint64_t frameCount)
{
    const std::vector<FrameSample> samples = renderer.FrameHistory().Collect(firstFrame, frameCount);
    auto column = [&](auto field) {
        std::vector<float> values;
        values.reserve(samples.size());
        for (const FrameSample& s : samples) values.push_back(static_cast<float>(field(s)));
        return SummarizeTimes(std::move(values));
    };
    Json out = {{"firstFrame", firstFrame}, {"requestedFrames", frameCount}, {"frames", samples.size()}};
    out["cpuFrameMs"] = ToJson(column([](const FrameSample& s) { return s.cpuFrameMs; }));
    out["cpuWaitMs"] = ToJson(column([](const FrameSample& s) { return s.cpuWaitMs; }));
    out["cpuPrepareMs"] = ToJson(column([](const FrameSample& s) { return s.cpuPrepareMs; }));
    out["cpuRecordMs"] = ToJson(column([](const FrameSample& s) { return s.cpuRecordMs; }));
    out["cpuSubmitMs"] = ToJson(column([](const FrameSample& s) { return s.cpuSubmitMs; }));
    out["frameIntervalMs"] = ToJson(column([](const FrameSample& s) { return s.frameIntervalMs; }));
    out["gpuFrameMs"] = ToJson(column([](const FrameSample& s) { return s.gpuFrameMs; }));
    Json passes = Json::object();
    for (size_t i = 0; i < kGpuPassCount; ++i) {
        const TimeSummary pass = column([i](const FrameSample& s) { return s.gpuPassMs[i]; });
        if (pass.count) passes[GpuPassName(static_cast<GpuPass>(i))] = ToJson(pass);
    }
    out["gpuPassMs"] = std::move(passes);
    out["draws"] = ToJson(column([](const FrameSample& s) { return s.draws; }));
    out["dispatches"] = ToJson(column([](const FrameSample& s) { return s.dispatches; }));
    out["accelerationStructureBuilds"] =
        ToJson(column([](const FrameSample& s) { return s.accelerationStructureBuilds; }));
    out["indexedTriangles"] = ToJson(column([](const FrameSample& s) { return static_cast<double>(s.indexedTriangles); }));
    out["uploadBytes"] = ToJson(column([](const FrameSample& s) { return static_cast<double>(s.uploadBytes); }));
    out["resourceUploadBytes"] =
        ToJson(column([](const FrameSample& s) { return static_cast<double>(s.resourceUploadBytes); }));
    out["renderScene"] = {
        {"syncMs", ToJson(column([](const FrameSample& s) { return s.sceneSyncMs; }))},
        {"objects", ToJson(column([](const FrameSample& s) { return s.sceneObjects; }))},
        {"created", ToJson(column([](const FrameSample& s) { return s.sceneCreated; }))},
        {"destroyed", ToJson(column([](const FrameSample& s) { return s.sceneDestroyed; }))},
        {"transformChanged", ToJson(column([](const FrameSample& s) { return s.sceneTransformChanged; }))},
        {"contentChanged", ToJson(column([](const FrameSample& s) { return s.sceneContentChanged; }))},
        {"posesChanged", ToJson(column([](const FrameSample& s) { return s.scenePosesChanged; }))},
        {"memoryBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.sceneMemoryBytes); }))}};
    const VisibilityMode mode =
        samples.empty() ? VisibilityMode::Off : static_cast<VisibilityMode>(samples.back().visibilityMode);
    out["visibility"] = {
        {"mode", VisibilityModeName(mode)},
        {"candidates", ToJson(column([](const FrameSample& s) { return s.visibilityCandidates; }))},
        {"eligible", ToJson(column([](const FrameSample& s) { return s.visibilityEligible; }))},
        {"visible", ToJson(column([](const FrameSample& s) { return s.visibilityEligible - s.visibilityCulled; }))},
        {"culled", ToJson(column([](const FrameSample& s) { return s.visibilityCulled; }))},
        {"fallback", ToJson(column([](const FrameSample& s) { return s.visibilityFallback; }))},
        {"boxesTested", ToJson(column([](const FrameSample& s) { return s.visibilityBoxesTested; }))},
        {"queryMs", ToJson(column([](const FrameSample& s) { return s.visibilityQueryMs; }))},
        {"spatialUpdateMs", ToJson(column([](const FrameSample& s) { return s.spatialUpdateMs; }))},
        {"spatialBuildMs", ToJson(column([](const FrameSample& s) { return s.spatialBuildMs; }))},
        {"spatialTreeObjects", ToJson(column([](const FrameSample& s) { return s.spatialTreeObjects; }))},
        {"spatialListObjects", ToJson(column([](const FrameSample& s) { return s.spatialListObjects; }))},
        {"spatialMemoryBytes",
         ToJson(column([](const FrameSample& s) { return static_cast<double>(s.spatialMemoryBytes); }))},
        {"mainDraws", ToJson(column([](const FrameSample& s) { return s.mainDraws; }))},
        {"mainTriangles", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.mainTriangles); }))},
        {"mainDrawsBeforeCulling", ToJson(column([](const FrameSample& s) { return s.mainDraws + s.mainCulledDraws; }))},
        {"mainTrianglesBeforeCulling", ToJson(column([](const FrameSample& s) {
             return static_cast<double>(s.mainTriangles + s.mainCulledTriangles);
         }))}};
    out["instancing"] = {
        {"enabled", !samples.empty() && samples.back().instancing},
        {"mainInstances", ToJson(column([](const FrameSample& s) { return s.mainInstances; }))},
        {"mainBatches", ToJson(column([](const FrameSample& s) { return s.mainBatches; }))},
        {"mainInstancedBatches", ToJson(column([](const FrameSample& s) { return s.mainInstancedBatches; }))},
        {"mainLargestBatch", ToJson(column([](const FrameSample& s) { return s.mainLargestBatch; }))},
        {"translucentDraws", ToJson(column([](const FrameSample& s) { return s.translucentDraws; }))},
        {"shadowInstances", ToJson(column([](const FrameSample& s) { return s.shadowInstances; }))},
        {"shadowBatches", ToJson(column([](const FrameSample& s) { return s.shadowBatches; }))},
        {"uniqueMaterials", ToJson(column([](const FrameSample& s) { return s.uniqueMaterials; }))},
        {"materialCapacity", ToJson(column([](const FrameSample& s) { return s.materialCapacity; }))},
        {"materialOverflow", ToJson(column([](const FrameSample& s) { return s.materialOverflow; }))},
        {"instanceOverflow", ToJson(column([](const FrameSample& s) { return s.instanceOverflow; }))},
        {"pipelineBinds", ToJson(column([](const FrameSample& s) { return s.pipelineBinds; }))},
        {"descriptorBinds", ToJson(column([](const FrameSample& s) { return s.descriptorBinds; }))},
        {"rowsWritten", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.instanceRowsWritten); }))},
        {"uploadBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.instanceUploadBytes); }))},
        {"bufferBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.instanceBufferBytes); }))},
        {"batchBuildMs", ToJson(column([](const FrameSample& s) { return s.batchBuildMs; }))},
        {"mainPrepareMs", ToJson(column([](const FrameSample& s) { return s.mainPrepareMs; }))},
        {"mainBatchMs", ToJson(column([](const FrameSample& s) { return s.mainBatchMs; }))},
        {"uploadMs", ToJson(column([](const FrameSample& s) { return s.instanceUploadMs; }))}};
    out["materials"] = {
        {"cache", !samples.empty() && samples.back().materialCache},
        {"entries", ToJson(column([](const FrameSample& s) { return s.uniqueMaterials; }))},
        {"ids", ToJson(column([](const FrameSample& s) { return s.materialIds; }))},
        {"recordHits", ToJson(column([](const FrameSample& s) { return s.materialRecordHits; }))},
        {"recordMisses", ToJson(column([](const FrameSample& s) { return s.materialRecordMisses; }))},
        {"sharedMisses", ToJson(column([](const FrameSample& s) { return s.materialSharedMisses; }))},
        {"entriesUploaded", ToJson(column([](const FrameSample& s) { return s.materialEntriesUploaded; }))},
        {"uploadBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.materialUploadBytes); }))},
        {"resolveMs", ToJson(column([](const FrameSample& s) { return s.materialResolveMs; }))},
        {"syncMs", ToJson(column([](const FrameSample& s) { return s.materialSyncMs; }))},
        {"registryBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.materialRegistryBytes); }))},
        {"cacheBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.materialCacheBytes); }))},
        {"identities", ToJson(column([](const FrameSample& s) { return s.materialIdentities; }))},
        {"identityBytes",
         ToJson(column([](const FrameSample& s) { return static_cast<double>(s.materialIdentityBytes); }))},
        {"graphPrograms", ToJson(column([](const FrameSample& s) { return s.graphPrograms; }))},
        {"pipelineCreateMs", ToJson(column([](const FrameSample& s) { return s.pipelineCreateMs; }))},
        {"pipelinePrepareMs", ToJson(column([](const FrameSample& s) { return s.pipelinePrepareMs; }))},
        {"parameterUploadBytes",
         ToJson(column([](const FrameSample& s) { return static_cast<double>(s.parameterUploadBytes); }))},
        {"parameterBufferBytes",
         ToJson(column([](const FrameSample& s) { return static_cast<double>(s.parameterBufferBytes); }))}};
    if (!samples.empty()) {
        // Totals since the renderer started: the last frame's minus the one before the first is what the profiled
        // frames did (the first frame's own changes included).
        const FrameSample* before = samples.front().frame > 0 ? renderer.FrameHistory().Find(samples.front().frame - 1) : nullptr;
        const FrameSample& first = before ? *before : samples.front();
        const FrameSample& last = samples.back();
        out["materials"]["changes"] = {
            {"programLoads", last.programLoadsTotal - first.programLoadsTotal},
            {"programReuses", last.programReusesTotal - first.programReusesTotal},
            {"pipelinesCreated", last.pipelinesCreatedTotal - first.pipelinesCreatedTotal},
            {"pipelinesPrepared", last.pipelinesPreparedTotal - first.pipelinesPreparedTotal},
            {"pipelinesLate", last.pipelinesLateTotal - first.pipelinesLateTotal},
            {"pipelinesDrawTime", last.pipelinesDrawTimeTotal - first.pipelinesDrawTimeTotal},
            {"pipelinesRetired", last.pipelinesRetiredTotal - first.pipelinesRetiredTotal},
            {"invalidations", last.invalidationsTotal - first.invalidationsTotal},
            {"materialInvalidations", last.materialInvalidationsTotal - first.materialInvalidationsTotal},
            {"recordsInvalidated", last.recordsInvalidatedTotal - first.recordsInvalidatedTotal}};
    }
    // The slowest frames and what they built: frame numbers to look up in the log, and whether pipeline work explains
    // the spike. Frames that built pipelines are listed even when they were not among the slowest.
    {
        std::vector<const FrameSample*> order;
        order.reserve(samples.size());
        for (const FrameSample& s : samples) order.push_back(&s);
        std::sort(order.begin(), order.end(),
                  [](const FrameSample* a, const FrameSample* b) { return a->cpuFrameMs > b->cpuFrameMs; });
        auto describe = [](const FrameSample& s) {
            return Json{{"frame", s.frame},
                        {"cpuFrameMs", s.cpuFrameMs},
                        {"gpuFrameMs", s.gpuFrameMs},
                        {"pipelineCreateMs", s.pipelineCreateMs},
                        {"pipelinePrepareMs", s.pipelinePrepareMs}};
        };
        Json spikes = Json::array();
        for (size_t i = 0; i < order.size() && i < 5; ++i) spikes.push_back(describe(*order[i]));
        Json building = Json::array();
        for (const FrameSample& s : samples) {
            if ((s.pipelineCreateMs > 0.0f || s.pipelinePrepareMs >= 1.0f) && building.size() < 32) {
                building.push_back(describe(s));
            }
        }
        out["spikes"] = std::move(spikes);
        out["pipelineFrames"] = std::move(building);
    }
    out["shadowCulling"] = {
        {"mode", samples.empty() ? "off" : VisibilityModeName(static_cast<VisibilityMode>(samples.back().shadowCullingMode))},
        {"views", ToJson(column([](const FrameSample& s) { return s.shadowViews; }))},
        {"casters", ToJson(column([](const FrameSample& s) { return s.shadowCasters; }))},
        {"collectedCasters", ToJson(column([](const FrameSample& s) { return s.shadowCollectedRecords; }))},
        {"eligibleRecords", ToJson(column([](const FrameSample& s) { return s.shadowEligibleRecords; }))},
        {"keptRecords", ToJson(column([](const FrameSample& s) { return s.shadowKeptRecords; }))},
        {"culledRecords", ToJson(column([](const FrameSample& s) { return s.shadowEligibleRecords - s.shadowKeptRecords; }))},
        {"submittedInstances", ToJson(column([](const FrameSample& s) { return s.shadowInstances; }))},
        {"batches", ToJson(column([](const FrameSample& s) { return s.shadowBatches; }))},
        {"fallback", ToJson(column([](const FrameSample& s) { return s.shadowFallback; }))},
        {"draws", ToJson(column([](const FrameSample& s) { return s.shadowDraws; }))},
        {"triangles", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.shadowTriangles); }))},
        {"collectMs", ToJson(column([](const FrameSample& s) { return s.shadowCollectMs; }))},
        {"queryMs", ToJson(column([](const FrameSample& s) { return s.shadowQueryMs; }))},
        {"batchMs", ToJson(column([](const FrameSample& s) { return s.shadowBatchMs; }))},
        {"recordMs", ToJson(column([](const FrameSample& s) { return s.shadowRecordMs; }))},
        {"memoryBytes", ToJson(column([](const FrameSample& s) { return static_cast<double>(s.shadowCullMemoryBytes); }))}};
    uint64_t peak = 0, used = 0;
    for (const FrameSample& s : samples) {
        peak = std::max(peak, s.vmaBytes);
        used = std::max(used, s.vmaUsedBytes);
    }
    out["peakVmaBytes"] = peak;
    out["peakVmaUsedBytes"] = used;
    return out;
}

void LogDeviceCapabilities(const VulkanDevice& device)
{
    const Json report = DescribeDeviceCapabilities(device, false);
    const Json& s = report["selected"];
    std::cout << "[RenderDiagnostics] Device " << s.value("name", "") << " (" << s.value("type", "")
              << ", Vulkan " << s.value("apiVersion", "") << ", driver " << s.value("driverVersion", "")
              << ") rayQuery supported=" << report["rayTracing"]["rayQuerySupported"]
              << " enabled=" << report["rayTracing"]["rayQueryEnabled"]
              << " rtPipeline supported=" << report["rayTracing"]["rayTracingPipelineSupported"]
              << " timestampPeriodNs=" << report["timestamps"]["periodNs"] << "\n";
    std::cout << "[RenderDiagnostics] Capabilities " << report.dump() << std::endl;
}

} // namespace Hephaestus
