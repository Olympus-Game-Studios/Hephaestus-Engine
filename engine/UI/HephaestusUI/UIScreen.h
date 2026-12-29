#pragma once

#include "UIContext.h"
#include "UIInputRouter.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Hephaestus::HephaestusUI {

class UICanvas;
class UIElement;
class UIRenderer;

class UIScreen {
public:
    explicit UIScreen(std::string name);
    ~UIScreen();

    UIScreen(const UIScreen&) = delete;
    UIScreen& operator=(const UIScreen&) = delete;

    [[nodiscard]] const std::string& GetName() const { return m_Name; }
    [[nodiscard]] bool IsActive() const { return m_Active; }
    [[nodiscard]] bool IsVisible() const { return m_Visible; }

    void SetActive(bool active) { m_Active = active; }
    void SetVisible(bool visible) { m_Visible = visible; }

    void SetViewportSize(const UIVec2& viewportSize);
    [[nodiscard]] const UIVec2& GetViewportSize() const { return m_ViewportSize; }

    [[nodiscard]] UICanvas* GetRootCanvas() const { return m_RootCanvas.get(); }

    /**
     * Draws this screen off-screen into the render target `imageId` instead of onto the screen: width x height
     * pixels, laid out one layout unit per pixel, with no mouse input. The UI shows it as an image with that id and
     * a material texture path equal to the id samples it. With everyFrame it is redrawn every frame; otherwise it is
     * drawn at the next update and again after each call. An empty id puts the screen back on the screen. False (and
     * nothing changed) for a size outside 1 to 4096.
     */
    bool SetRenderTarget(const std::string& imageId, uint32_t width, uint32_t height, bool everyFrame);
    [[nodiscard]] const std::string& GetRenderTargetId() const { return m_TargetId; }
    [[nodiscard]] bool IsRenderTarget() const { return !m_TargetId.empty(); }

    void Update(const UIContext& context, const std::vector<UIMouseEvent>& mouseEvents);
    void Draw(UIRenderer& renderer) const;

    [[nodiscard]] UIElement* HitTest(const UIVec2& position);
    [[nodiscard]] UIInputRouter& GetInputRouter() { return m_InputRouter; }

private:
    std::string m_Name;
    bool m_Active = true;
    bool m_Visible = true;
    UIVec2 m_ViewportSize = {};

    void PublishTarget();
    void RemoveTarget();

    std::string m_TargetId;
    uint32_t m_TargetWidth = 0;
    uint32_t m_TargetHeight = 0;
    bool m_TargetEveryFrame = false;
    bool m_TargetDirty = false;

    std::unique_ptr<UICanvas> m_RootCanvas;
    UIInputRouter m_InputRouter;
};

} // namespace Hephaestus::HephaestusUI
