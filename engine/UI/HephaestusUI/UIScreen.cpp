#include "UIScreen.h"

#include "UICanvas.h"
#include "UICanvasTargets.h"
#include "UIElement.h"
#include "UIRenderer.h"

#include "../../Gfx/RenderTargets.h"

namespace Hephaestus::HephaestusUI {

UIScreen::UIScreen(std::string name)
    : m_Name(std::move(name)),
      m_RootCanvas(std::make_unique<UICanvas>()) {
    m_RootCanvas->SetPosition({0.0f, 0.0f});
    m_RootCanvas->SetSize(m_ViewportSize);
    m_RootCanvas->SetInteractable(false);
}

UIScreen::~UIScreen() {
    RemoveTarget();
}

bool UIScreen::SetRenderTarget(const std::string& imageId, uint32_t width, uint32_t height, bool everyFrame) {
    if (!imageId.empty() && (width == 0 || height == 0 || width > 4096 || height > 4096)) {
        return false;
    }
    if (imageId != m_TargetId) {
        RemoveTarget();
    }
    m_TargetId = imageId;
    if (m_TargetId.empty()) {
        return true;
    }
    m_TargetWidth = width;
    m_TargetHeight = height;
    m_TargetEveryFrame = everyFrame;
    m_TargetDirty = true;
    RenderTargetRequest request;
    request.width = width;
    request.height = height;
    request.ui = true;
    RenderTargetRequests::Instance().Set(m_TargetId, request);
    SetViewportSize({static_cast<float>(width), static_cast<float>(height)});
    return true;
}

void UIScreen::RemoveTarget() {
    if (m_TargetId.empty()) return;
    RenderTargetRequests::Instance().Remove(m_TargetId);
    UICanvasTargets::Instance().Remove(m_TargetId);
    m_TargetId.clear();
}

void UIScreen::PublishTarget() {
    if (!m_Visible || !(m_TargetEveryFrame || m_TargetDirty)) return;
    UIRenderer renderer; // scale 1: one layout unit per target pixel
    Draw(renderer);
    UICanvasTargets::Instance().Publish(m_TargetId, m_TargetWidth, m_TargetHeight, renderer.GetDrawCommands());
    m_TargetDirty = false;
}

void UIScreen::SetViewportSize(const UIVec2& viewportSize) {
    m_ViewportSize = IsRenderTarget() ? UIVec2{static_cast<float>(m_TargetWidth), static_cast<float>(m_TargetHeight)}
                                      : viewportSize;
    if (m_RootCanvas) {
        m_RootCanvas->SetSize(m_ViewportSize);
    }
}

void UIScreen::Update(const UIContext& context, const std::vector<UIMouseEvent>& mouseEvents) {
    if (!m_Active || !m_RootCanvas) {
        return;
    }

    if (IsRenderTarget()) {
        m_RootCanvas->SetSize(m_ViewportSize);
        m_RootCanvas->UpdateLayout();
        PublishTarget();
        return;
    }
    m_RootCanvas->SetSize(context.GetLayoutSize());

    for (const UIMouseEvent& event : mouseEvents) {
        switch (event.type) {
        case UIMouseEventType::Move:
            m_InputRouter.RouteMouseMove(*this, event.position);
            break;
        case UIMouseEventType::Press:
            m_InputRouter.RouteMousePress(*this, event.position, event.button);
            break;
        case UIMouseEventType::Release:
            m_InputRouter.RouteMouseRelease(*this, event.position, event.button);
            break;
        }
    }

    m_RootCanvas->UpdateLayout();
}

void UIScreen::Draw(UIRenderer& renderer) const {
    if (!m_Visible || !m_RootCanvas) {
        return;
    }
    m_RootCanvas->Draw(renderer);
}

UIElement* UIScreen::HitTest(const UIVec2& position) {
    if (!m_RootCanvas) {
        return nullptr;
    }
    return m_RootCanvas->HitTest(position);
}

} // namespace Hephaestus::HephaestusUI
