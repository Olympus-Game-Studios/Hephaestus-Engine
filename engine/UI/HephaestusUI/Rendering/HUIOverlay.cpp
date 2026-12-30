#include "HUIOverlay.h"

#include "VulkanHUIRenderer.h"
#include "../../../Render/Renderer.h"

#include <memory>

namespace Hephaestus::HephaestusUI {

VulkanHUIRenderer* AttachHUIOverlay(Renderer& renderer)
{
    return static_cast<VulkanHUIRenderer*>(renderer.SetOverlayRenderer(std::make_unique<VulkanHUIRenderer>()));
}

void SubmitHUICommands(Renderer& renderer, const std::vector<UIDrawCommand>& commands)
{
    auto* overlay = dynamic_cast<VulkanHUIRenderer*>(renderer.GetOverlayRenderer());
    if (overlay) overlay->SetDrawCommands(commands); // it draws at the size of the renderer's target
}

} // namespace Hephaestus::HephaestusUI
