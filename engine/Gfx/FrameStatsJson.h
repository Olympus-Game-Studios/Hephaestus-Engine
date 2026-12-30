#pragma once

#include "../Render/Renderer.h"

#include <nlohmann/json.hpp>

namespace Hephaestus {

// The last frame's statistics as the render.stats tool of the editor and the packaged game reports them.
// renderer.get_stats and renderer.profile have everything else.
inline nlohmann::json FrameStatsJson(const Renderer& renderer)
{
    const FrameSample& s = renderer.GetLastFrameStats().sample;
    nlohmann::json json = {
        {"frameIntervalMs", s.frameIntervalMs},
        {"cpuWaitMs", s.cpuWaitMs},
        {"cpuRenderMs", s.cpuPrepareMs + s.cpuRecordMs},
        {"cpuPresentMs", s.cpuSubmitMs},
        {"sceneSyncMs", s.sceneSyncMs},
        {"drawCalls", s.draws},
        {"triangles", s.indexedTriangles},
        {"meshesCulled", s.visibilityCulled},
        {"meshesReduced", s.meshesReduced},
        {"trianglesSaved", s.trianglesSaved},
        {"entitiesSkipped", renderer.GetLastFrameStats().entitiesSkipped},
        {"pointLights", s.pointLights},
        {"spotLights", s.spotLights},
        {"areaLights", s.areaLights},
        {"emissiveLights", s.emissiveLights},
        {"lightsDropped", s.lightsDropped},
        {"localShadowTiles", s.localShadowTiles},
        {"localShadowTilesCached", s.localShadowTilesCached},
        {"gpuMemoryUsedMB", static_cast<double>(s.vmaBytes) / (1024.0 * 1024.0)},
        {"gpuMemoryBudgetMB", static_cast<double>(s.vmaBudgetBytes) / (1024.0 * 1024.0)},
        {"renderer", renderer.Profile().id},
        {"quality", QualityToJson(renderer.GetQuality())},
        {"sceneWidth", s.sceneWidth},
        {"sceneHeight", s.sceneHeight},
        {"upscaler", renderer.GetUpscalingStatus().upscaler},
        {"gpuMs", nullptr},  // timestamps not supported or not collected yet
    };
    if (const FrameSample* gpu = renderer.LatestGpuSample(); gpu && gpu->gpuFrameMs >= 0.0f) {
        nlohmann::json passes = {{"total", gpu->gpuFrameMs}};
        for (size_t i = 0; i < kGpuPassCount; ++i) {
            if (gpu->gpuPassMs[i] >= 0.0f) passes[GpuPassName(static_cast<GpuPass>(i))] = gpu->gpuPassMs[i];
        }
        json["gpuMs"] = std::move(passes);
    }
    return json;
}

} // namespace Hephaestus
