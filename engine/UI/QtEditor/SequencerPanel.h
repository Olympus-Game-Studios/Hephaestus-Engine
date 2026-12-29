#pragma once

/**
 * @file SequencerPanel.h
 * @brief The Sequencer: Hephaestus's animation workspace. A toolbar (sequence, transport, Auto Key, snapping),
 *        the track list and four views of the same animation (Sequence, Dope Sheet, Curves, Layers), and a key
 *        bar that shows Basic settings with Advanced ones a click away.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "SequencerDocument.h"

#include <QWidget>

#include <functional>
#include <map>

class QAction;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QLineEdit;
class QScrollBar;
class QStackedWidget;
class QTabBar;
class QVBoxLayout;
class QMenu;
class QToolButton;

namespace Hephaestus {
class EditorContext;

namespace QtEditor {

class SequencerLayout;
class SequencerCurveView;
class SequencerKeyView;
class SequencerLayerView;
class SequencerRuler;
class SequencerTrackList;

class SequencerPanel : public QWidget
{
    Q_OBJECT
public:
    SequencerPanel(std::function<EditorContext*()> context, std::function<bool()> isPlaying, QWidget* parent = nullptr);

    SequencerDocument* Document() const { return m_doc; }
    /// The editor selection changed: an entity with a Timeline opens it; any other becomes the keying target.
    void SetSelection(entt::entity selected);
    /// Puts the scene back as it was before previewing (before Play and scene changes).
    void EndPreview();
    /// Called with an entity the Sequencer wants selected in the editor (clicking a binding).
    std::function<void(entt::entity)> onSelectEntity;
    /// Called after the Sequencer adds components, so the Inspector and Outliner refresh.
    std::function<void()> onComponentsChanged;
    /// Asks for a project file: (title, filter, save) -> portable path or empty.
    std::function<QString(const QString&, const QString&, bool)> chooseAssetFile;

    enum class View { Sequence, DopeSheet, Curves, Layers };
    void ShowView(View view);
    /// The Quick Animate menu for an entity (also on the Outliner and viewport context menus).
    void PopulateQuickAnimateMenu(QMenu* menu, entt::entity entity);

    /// Sequencer actions by id, for rebinding shortcuts and for tests.
    QAction* Action(const QString& id) const;

private:
    void BuildToolbar(QVBoxLayout* root);
    void BuildKeyBar(QVBoxLayout* root);
    void BuildShortcuts();
    void ShowShortcutDialog();
    void RefreshToolbar();
    void RefreshKeyBar();
    void RefreshScroll();
    void ShowSequenceMenu();
    void ShowAddTrackMenu();
    void StepFrames(int frames);
    void JumpToKey(int direction);
    void ShowMessage(const QString& text);
    void MakeClipFromSelection();
    void AddCinematicMenu(QMenu& menu, Scene* scene);
    QToolButton* m_record = nullptr;

    std::function<EditorContext*()> m_context;
    SequencerDocument* m_doc = nullptr;
    SequencerLayout* m_layout = nullptr;
    entt::entity m_selected = entt::null;

    QFrame* m_frame = nullptr;
    QToolButton* m_sequenceButton = nullptr;
    QToolButton* m_play = nullptr;
    QToolButton* m_loop = nullptr;
    QToolButton* m_autoKey = nullptr;
    QToolButton* m_snap = nullptr;
    QToolButton* m_advanced = nullptr;
    QLabel* m_recordingBadge = nullptr;
    QLabel* m_previewBadge = nullptr;
    QDoubleSpinBox* m_timeSpin = nullptr;
    QDoubleSpinBox* m_lengthSpin = nullptr;
    QToolButton* m_keyButton = nullptr;
    QComboBox* m_units = nullptr;
    QTabBar* m_tabs = nullptr;
    QLineEdit* m_search = nullptr;
    QToolButton* m_convert = nullptr;
    QToolButton* m_create = nullptr;

    SequencerTrackList* m_trackList = nullptr;
    SequencerRuler* m_ruler = nullptr;
    QStackedWidget* m_stack = nullptr;
    SequencerKeyView* m_sequenceView = nullptr;
    SequencerKeyView* m_dopeSheet = nullptr;
    SequencerCurveView* m_curves = nullptr;
    SequencerLayerView* m_layers = nullptr;
    QScrollBar* m_scroll = nullptr;

    QWidget* m_keyBar = nullptr;
    QLabel* m_keyLabel = nullptr;
    QDoubleSpinBox* m_keyTime = nullptr;
    QDoubleSpinBox* m_keyValue = nullptr;
    QComboBox* m_interpolation = nullptr;
    QWidget* m_advancedKey = nullptr;
    QComboBox* m_tangentMode = nullptr;
    QDoubleSpinBox* m_inSlope = nullptr;
    QDoubleSpinBox* m_outSlope = nullptr;
    // Event-like keys: a function, clip or text; a cross-fade; an effect's action and burst.
    QLineEdit* m_keyText = nullptr;
    QDoubleSpinBox* m_keyFade = nullptr;
    QComboBox* m_effectAction = nullptr;
    QDoubleSpinBox* m_keyNumber = nullptr;
    QLabel* m_message = nullptr;
    bool m_updating = false;

    std::map<QString, QAction*> m_actions;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
