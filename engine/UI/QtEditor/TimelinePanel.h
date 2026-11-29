#pragma once

#if HEPHAESTUS_EDITOR_QT_UI

#include "../../Core/Math.h"

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include <entt/entt.hpp>

#include <functional>
#include <unordered_map>

class Scene;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QToolButton;

namespace Hephaestus {
class EditorContext;
struct TimelineComponent;
enum class TimelineTrackType;

namespace QtEditor {

class TimelineTrackView;

// Edits the Timeline component of the selected entity (it stays on that timeline while other entities are
// selected, so they can be added as track targets): a ruler and playhead to scrub, one row of keys per track,
// and an editor for the selected key. Scrubbing and Play preview the scene; Stop puts previewed entities back.
// Preview poses transforms and characters only; events and effects fire in Play.
class TimelinePanel : public QWidget
{
    Q_OBJECT
public:
    TimelinePanel(std::function<EditorContext*()> context, std::function<bool()> isPlaying, QWidget* parent = nullptr);

    /// The editor selection changed: an entity with a timeline opens it, any other becomes the target for new tracks.
    void SetSelection(entt::entity selected);
    /// Puts entities the preview moved back where they were; call before Play and before the scene changes.
    void EndPreview();
    /// Called after the panel adds a component, so the inspector and outliner can refresh.
    std::function<void()> onComponentsChanged;

private:
    friend class TimelineTrackView;
    struct Pose { Vec3 position, rotation, scale; };

    EditorContext* Context() const;
    Scene* ActiveScene() const;
    TimelineComponent* CurrentTimeline() const;
    void Refresh();
    void RefreshKeyEditor();
    void SetTime(float time, bool preview = true);
    void Preview();
    void Edit(const char* label);
    void AddTrack(TimelineTrackType type);
    void AddKey(bool undoStep = true);
    void DeleteSelection();
    void Select(int track, int key);
    void ShowTrackMenu(int track, const QPoint& globalPos);
    void Tick();
    entt::entity TargetOf(int track) const;

    std::function<EditorContext*()> m_context;
    std::function<bool()> m_isPlaying;
    entt::entity m_owner = entt::null;
    entt::entity m_selected = entt::null;
    Scene* m_ownerScene = nullptr;
    float m_time = 0.0f;
    int m_track = -1;
    int m_key = -1;
    bool m_playingPreview = false;
    std::unordered_map<entt::entity, Pose> m_restore;
    Scene* m_restoreScene = nullptr;
    QTimer m_timer;
    QElapsedTimer m_clock;
    bool m_updating = false;

    QLabel* m_title = nullptr;
    QPushButton* m_addTimeline = nullptr;
    QToolButton* m_play = nullptr;
    QToolButton* m_stop = nullptr;
    QDoubleSpinBox* m_timeSpin = nullptr;
    QToolButton* m_addTrack = nullptr;
    QToolButton* m_addKey = nullptr;
    QToolButton* m_delete = nullptr;
    TimelineTrackView* m_view = nullptr;

    QWidget* m_keyEditor = nullptr;
    QLabel* m_keyLabel = nullptr;
    QDoubleSpinBox* m_keyTime = nullptr;
    QComboBox* m_ease = nullptr;
    QSpinBox* m_smoothing = nullptr;
    QPushButton* m_setTransform = nullptr;
    QComboBox* m_clip = nullptr;
    QDoubleSpinBox* m_fade = nullptr;
    QLineEdit* m_function = nullptr;
    QComboBox* m_action = nullptr;
    QSpinBox* m_count = nullptr;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
