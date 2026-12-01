#include "GraphicsSettingsMenu.h"

#include "UIButton.h"
#include "UIFont.h"
#include "UICanvas.h"
#include "UIPanel.h"
#include "UIScreen.h"
#include "UISystem.h"
#include "UIText.h"

#include <algorithm>

namespace Hephaestus::HephaestusUI {

namespace {

constexpr float kWidth = 760.0f;
constexpr float kRowHeight = 64.0f;
constexpr float kTitleHeight = 80.0f;

UIStyle ButtonStyle(UIColor background) {
    UIStyle style;
    style.backgroundColor = background;
    style.cornerRadius = 6.0f;
    style.textColor = UIColor::White();
    style.fontSize = 26.0f;
    style.textAlignment = UITextAlignment::Center;
    return style;
}

void StyleButton(UIButton& button) {
    button.SetNormalStyle(ButtonStyle({0.18f, 0.20f, 0.26f, 1.0f}));
    button.SetHoveredStyle(ButtonStyle({0.26f, 0.30f, 0.40f, 1.0f}));
    button.SetPressedStyle(ButtonStyle({0.32f, 0.38f, 0.52f, 1.0f}));
    UIStyle focused = ButtonStyle({0.26f, 0.30f, 0.40f, 1.0f});
    focused.borderColor = {0.95f, 0.75f, 0.30f, 1.0f};
    focused.borderWidth = 3.0f;
    button.SetFocusedStyle(focused);
}

UIText* AddText(UIElement& parent, const std::string& text, UIVec2 position, UIVec2 size, UITextAlignment align,
                float points = 26.0f) {
    auto label = std::make_unique<UIText>(text);
    UIFont font;
    font.SetPointSize(points);
    label->SetFont(font);
    label->SetPosition(position);
    label->SetSize(size);
    label->SetAlignment(align);
    return static_cast<UIText*>(parent.AddChild(std::move(label)));
}

UIButton* AddButton(UIElement& parent, const std::string& text, UIVec2 position, UIVec2 size, std::function<void()> onClick) {
    auto button = std::make_unique<UIButton>(text);
    button->SetPosition(position);
    button->SetSize(size);
    StyleButton(*button);
    button->SetOnClicked(std::move(onClick));
    return static_cast<UIButton*>(parent.AddChild(std::move(button)));
}

} // namespace

void GraphicsSettingsMenu::Open(UISystem& system, UIVec2 layoutSize, std::vector<GraphicsSettingsRow> rows) {
    Close(system);
    m_Rows = std::move(rows);
    m_Screen = std::make_shared<UIScreen>("EngineGraphicsSettings");
    m_Screen->SetViewportSize(layoutSize);
    UICanvas* canvas = m_Screen->GetRootCanvas();
    if (!canvas) return;

    const float height = kTitleHeight + kRowHeight * static_cast<float>(m_Rows.size() + 1) + 40.0f;
    auto panel = std::make_unique<UIPanel>();
    UIStyle panelStyle;
    panelStyle.backgroundColor = {0.06f, 0.07f, 0.10f, 0.94f};
    panelStyle.cornerRadius = 10.0f;
    panel->SetLocalStyle(panelStyle);
    panel->SetPosition({(layoutSize.x - kWidth) * 0.5f, std::max(20.0f, (layoutSize.y - height) * 0.5f)});
    panel->SetSize({kWidth, height});
    UIElement& root = *canvas->AddChild(std::move(panel));

    AddText(root, "Graphics", {0.0f, 16.0f}, {kWidth, 48.0f}, UITextAlignment::Center, 36.0f);
    m_Values.clear();
    m_Focusable.clear();
    for (size_t i = 0; i < m_Rows.size(); ++i) {
        const float y = kTitleHeight + kRowHeight * static_cast<float>(i);
        AddText(root, m_Rows[i].label, {32.0f, y + 12.0f}, {300.0f, 40.0f}, UITextAlignment::Left);
        AddButton(root, "<", {340.0f, y + 8.0f}, {48.0f, 48.0f}, [this, i] { Change(i, -1); });
        m_Values.push_back(AddText(root, std::string(), {392.0f, y + 12.0f}, {280.0f, 40.0f}, UITextAlignment::Center));
        m_Focusable.push_back(AddButton(root, ">", {676.0f, y + 8.0f}, {48.0f, 48.0f}, [this, i] { Change(i, +1); }));
        Change(i, 0);
    }
    const float closeY = kTitleHeight + kRowHeight * static_cast<float>(m_Rows.size()) + 12.0f;
    m_Focusable.push_back(AddButton(root, "Close", {(kWidth - 200.0f) * 0.5f, closeY}, {200.0f, 52.0f},
                                    [this] { m_CloseRequested = true; }));
    m_Focus = 0;
    m_CloseRequested = false;
    ShowFocus();
    system.AddScreen(m_Screen);
}

void GraphicsSettingsMenu::Close(UISystem& system) {
    if (m_Screen) system.RemoveScreen(m_Screen);
    m_Screen.reset();
    m_Values.clear();
    m_Focusable.clear();
    m_CloseRequested = false;
}

void GraphicsSettingsMenu::Change(size_t row, int delta) {
    if (row >= m_Rows.size() || m_Rows[row].options.empty()) return;
    GraphicsSettingsRow& r = m_Rows[row];
    const int count = static_cast<int>(r.options.size());
    const int next = ((r.selected + delta) % count + count) % count;
    const bool changed = next != r.selected;
    r.selected = next;
    if (row < m_Values.size() && m_Values[row]) m_Values[row]->SetText(r.options[static_cast<size_t>(next)]);
    if (changed && r.onChange) r.onChange(next);
}

void GraphicsSettingsMenu::ShowFocus() {
    for (size_t i = 0; i < m_Focusable.size(); ++i) {
        if (m_Focusable[i]) m_Focusable[i]->SetFocused(i == m_Focus);
    }
}

bool GraphicsSettingsMenu::Navigate(int dy, int dx, bool confirm) {
    if (!m_Screen || m_Focusable.empty()) return m_CloseRequested;
    if (dy != 0) {
        const int count = static_cast<int>(m_Focusable.size());
        m_Focus = static_cast<size_t>(((static_cast<int>(m_Focus) + dy) % count + count) % count);
        ShowFocus();
    }
    if (dx != 0 && m_Focus < m_Rows.size()) Change(m_Focus, dx);
    if (confirm && m_Focus == m_Rows.size()) m_CloseRequested = true;
    return m_CloseRequested;
}

} // namespace Hephaestus::HephaestusUI
