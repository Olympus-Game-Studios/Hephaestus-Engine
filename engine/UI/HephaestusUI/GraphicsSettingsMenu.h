#pragma once

#include "UIStyle.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Hephaestus::HephaestusUI {

class UIButton;
class UIScreen;
class UISystem;
class UIText;

/// The engine's own graphics settings screen for packaged games, so players can change quality and upscaling
/// without the game shipping its own menu. Each row cycles through its options with arrow buttons, the mouse or
/// the keyboard/gamepad (Navigate); a change is applied and saved by the row's callback straight away.
struct GraphicsSettingsRow {
    std::string label;
    std::vector<std::string> options;
    int selected = 0;
    std::function<void(int)> onChange;
};

class GraphicsSettingsMenu {
public:
    void Open(UISystem& system, UIVec2 layoutSize, std::vector<GraphicsSettingsRow> rows);
    void Close(UISystem& system);
    [[nodiscard]] bool IsOpen() const { return m_Screen != nullptr; }

    /// Keyboard or gamepad: dy moves between rows (and the Close button after the last), dx changes the focused
    /// row's option; confirm on Close closes. True when the menu asks to be closed.
    bool Navigate(int dy, int dx, bool confirm);

    [[nodiscard]] const std::vector<GraphicsSettingsRow>& Rows() const { return m_Rows; }

private:
    void Change(size_t row, int delta);
    void ShowFocus();

    std::shared_ptr<UIScreen> m_Screen;
    std::vector<GraphicsSettingsRow> m_Rows;
    std::vector<UIText*> m_Values;
    std::vector<UIButton*> m_Focusable;  // a row's right arrow per row, then Close
    size_t m_Focus = 0;
    bool m_CloseRequested = false;
};

} // namespace Hephaestus::HephaestusUI
