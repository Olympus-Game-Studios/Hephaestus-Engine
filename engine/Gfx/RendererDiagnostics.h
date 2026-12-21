#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>

class VulkanDevice;

namespace Hephaestus {

class EngineFrameRenderer;

/// Adapters, the selected device's supported and enabled features and extensions, limits, queues and memory.
/// includeExtensionNames adds every available extension name (long).
nlohmann::json DescribeDeviceCapabilities(const VulkanDevice& device, bool includeExtensionNames);

/// Device capabilities, swapchain, live VMA memory, the latest frames and cumulative load/pipeline costs.
/// detailed walks every VMA allocation to split texture and buffer bytes (slow; diagnostics only).
nlohmann::json DescribeRendererState(const EngineFrameRenderer& renderer, bool detailed);

/// Percentiles over frames [firstFrame, firstFrame + frameCount) still held by the renderer's history.
nlohmann::json SummarizeRendererProfile(const EngineFrameRenderer& renderer, uint64_t firstFrame,
                                        uint64_t frameCount);

/// One startup log line per selected device, plus a compact capability summary.
void LogDeviceCapabilities(const VulkanDevice& device);

} // namespace Hephaestus
