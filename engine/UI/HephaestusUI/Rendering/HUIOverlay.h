#pragma once

#include "../UIRenderer.h"

#include <vector>

namespace Hephaestus {
class Renderer;
}

namespace Hephaestus::HephaestusUI {

class VulkanHUIRenderer;

VulkanHUIRenderer* AttachHUIOverlay(Renderer& renderer);
void SubmitHUICommands(Renderer& renderer, const std::vector<UIDrawCommand>& commands);

} // namespace Hephaestus::HephaestusUI
