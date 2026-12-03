#include "HUIOverlay.h"

#include "VulkanHUIRenderer.h"
#include "../../../Gfx/EngineFrameRenderer.h"
#include "../../../Gfx/VulkanSwapchain.h"

#include <memory>

namespace Hephaestus::HephaestusUI {

VulkanHUIRenderer* AttachHUIOverlay(EngineFrameRenderer& renderer)
{
    return static_cast<VulkanHUIRenderer*>(renderer.SetOverlayRenderer(std::make_unique<VulkanHUIRenderer>()));
}

void SubmitHUICommands(EngineFrameRenderer& renderer, const std::vector<UIDrawCommand>& commands)
{
    auto* overlay = dynamic_cast<VulkanHUIRenderer*>(renderer.GetOverlayRenderer());
    const VulkanSwapchain* swapchain = renderer.GetSwapchain();
    if (!overlay || !swapchain) return;
    overlay->SetViewportSize({static_cast<float>(swapchain->extent.width), static_cast<float>(swapchain->extent.height)});
    overlay->SetDrawCommands(commands);
}

} // namespace Hephaestus::HephaestusUI
