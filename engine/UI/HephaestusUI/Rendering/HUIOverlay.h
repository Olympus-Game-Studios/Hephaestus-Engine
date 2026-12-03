#pragma once

#include "../UIRenderer.h"

#include <vector>

namespace Hephaestus {
class EngineFrameRenderer;
}

namespace Hephaestus::HephaestusUI {

class VulkanHUIRenderer;

VulkanHUIRenderer* AttachHUIOverlay(EngineFrameRenderer& renderer);
void SubmitHUICommands(EngineFrameRenderer& renderer, const std::vector<UIDrawCommand>& commands);

} // namespace Hephaestus::HephaestusUI
