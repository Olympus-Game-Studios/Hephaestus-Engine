#pragma once

#include "../Gfx/FrameScene.h"
#include "../Gfx/ProbeBake.h"

#include <cstddef>
#include <cstdint>

class Scene;

namespace Hephaestus {

class EngineFrameRenderer;
struct FrameRenderConfig;
struct RenderCamera;

void BuildFrameScene(Scene& scene, const FrameRenderConfig& config, FrameScene& out);
void BuildFrameSceneResources(Scene& scene, FrameScene& out);

bool RenderSceneFrame(EngineFrameRenderer& renderer, Scene* scene, const RenderCamera& camera,
                      const FrameRenderConfig& config, float deltaTime);
size_t PrepareSceneResources(EngineFrameRenderer& renderer, Scene& scene, const FrameRenderConfig& config,
                             size_t from = 0, double budgetMs = 1.0e30);
void PumpSceneResources(EngineFrameRenderer& renderer, Scene* scene, const FrameRenderConfig& config);
ProbeBakeGeometry CollectProbeBakeGeometry(EngineFrameRenderer& renderer, Scene& scene);

} // namespace Hephaestus
