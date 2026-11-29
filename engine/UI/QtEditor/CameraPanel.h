#pragma once

#if HEPHAESTUS_EDITOR_QT_UI

#include <QWidget>

#include <entt/entt.hpp>

#include <functional>
#include <vector>

class QGridLayout;
class QLabel;
class QScrollArea;

namespace Hephaestus {
namespace QtEditor {

class QtEditorEngine;

// Every camera in the level with a live view through it, lit and post-processed as in Play, for framing shots
// while animating. Clicking a camera selects it; double-clicking fills the panel with it (Escape or another
// double-click goes back). Views are only drawn while the panel is visible.
class CameraPanel : public QWidget
{
public:
    CameraPanel(std::function<QtEditorEngine*()> engine, QWidget* parent = nullptr);

    /// Asks for this frame's views and shows the pictures that came back; call once per rendered frame.
    void OnFrameRendered();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Card {
        entt::entity camera = entt::null;
        QWidget* frame = nullptr;
        QLabel* image = nullptr;
        QLabel* name = nullptr;
        QLabel* active = nullptr;
    };

    void Rebuild(const std::vector<entt::entity>& cameras);
    void Layout();
    QSize ImageSize() const; // device-independent pixels, 16:9
    void FocusCamera(entt::entity camera);

    std::function<QtEditorEngine*()> m_engine;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_grid = nullptr;
    QGridLayout* m_gridLayout = nullptr;
    QWidget* m_empty = nullptr;
    std::vector<Card> m_cards;
    entt::entity m_focus = entt::null; // the one camera filling the panel, if any
    size_t m_nextCard = 0; // round-robin start when there are more cameras than views per frame
    bool m_requested = false;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI
