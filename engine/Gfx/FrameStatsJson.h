#pragma once

#include "EngineFrameRenderer.h"
#include "VulkanDevice.h"

#include <nlohmann/json.hpp>

namespace Hephaestus {

// The renderer's last-frame statistics as reported by the editor's and the packaged game's render.stats tool.
inline nlohmann::json FrameStatsJson(const EngineFrameRenderer& renderer)
{
    const FrameStats& s = renderer.GetLastFrameStats();
    uint64_t usedBytes = 0, budgetBytes = 0;
    renderer.GetGpuMemory(usedBytes, budgetBytes);
    nlohmann::json json = {
        {"frameIntervalMs", s.frameIntervalMs},
        {"cpuWaitMs", s.cpuWaitMs},
        {"cpuRenderMs", s.cpuRenderMs},
        {"cpuPresentMs", s.cpuPresentMs},
        {"drawCalls", s.drawCalls},
        {"triangles", s.triangles},
        {"meshesCulled", s.meshesCulled},
        {"meshesReduced", s.meshesReduced},
        {"trianglesSaved", s.trianglesSaved},
        {"lodPixelError", renderer.GetMeshLodPixelError()},
        {"entitiesSkipped", s.entitiesSkipped},
        {"pointLights", s.pointLights},
        {"spotLights", s.spotLights},
        {"lightsDropped", s.lightsDropped},
        {"localShadowTiles", s.localShadowTiles},
        {"gpuMemoryUsedMB", static_cast<double>(usedBytes) / (1024.0 * 1024.0)},
        {"gpuMemoryBudgetMB", static_cast<double>(budgetBytes) / (1024.0 * 1024.0)},
        {"quality", RenderQualityName(renderer.GetRenderQuality())},
        {"upscaler", renderer.UpscalerInUse()},
        {"device", renderer.GetDevice() ? renderer.GetDevice()->DescribeCapabilities() : std::string()},
    };
    if (s.gpu.valid) {
        json["gpuMs"] = {{"total", s.gpu.totalMs}, {"sunShadows", s.gpu.shadowMs}, {"rayTracing", s.gpu.rayTracingMs},
                         {"localShadows", s.gpu.localShadowMs}, {"probeVolume", s.gpu.probeVolumeMs},
                         {"scene", s.gpu.sceneMs}, {"temporal", s.gpu.temporalMs}, {"overlays", s.gpu.overlayMs}};
    } else {
        json["gpuMs"] = nullptr;  // timestamps not supported or not collected yet
    }
    return json;
}

} // namespace Hephaestus
