#if HEPHAESTUS_EDITOR_QT_UI

#include "SequencerPanel.h"

#include "SequencerViews.h"

#include "../../Animation/AnimationLibrary.h"
#include "../../Animation/Timeline.h"
#include "../../Audio/AudioEngine.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/CharacterComponent.h"
#include "../../Scene/Components.h"
#include "../../Scene/Scene.h"

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QCursor>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace Hephaestus {
namespace QtEditor {

namespace {

struct ShortcutInfo {
    const char* id;
    const char* label;
    const char* defaultKeys;
};

// Sequencer shortcuts, active while the Sequencer has focus; each can be rebound (Sequencer menu > Shortcuts).
const ShortcutInfo kShortcuts[] = {
    {"play", "Play / pause", "Space"},
    {"stop", "Stop and put the scene back", "Esc"},
    {"key", "Key the selected object", "K"},
    {"autoKey", "Auto Key on / off", "Shift+K"},
    {"prevFrame", "Previous frame", "Left"},
    {"nextFrame", "Next frame", "Right"},
    {"prevKey", "Previous key", "["},
    {"nextKey", "Next key", "]"},
    {"start", "Go to start", "Home"},
    {"end", "Go to end", "End"},
    {"delete", "Delete keys or tracks", "Del"},
    {"copy", "Copy keys", "Ctrl+C"},
    {"paste", "Paste keys at the playhead", "Ctrl+V"},
    {"frame", "Frame all", "F"},
    {"viewSequence", "Sequence view", "1"},
    {"viewDope", "Dope Sheet", "2"},
    {"viewCurves", "Curves", "3"},
    {"viewLayers", "Layers", "4"},
    {"snap", "Snapping on / off", "Ctrl+Shift+S"},
    {"units", "Seconds / frames", "T"},
    {"duplicate", "Duplicate keys", "Ctrl+D"},
    {"marker", "Add a marker at the playhead", "M"},
    {"split", "Split the clip under the playhead", "S"},
};

QToolButton* ToolButton(QWidget* parent, const QString& text, const QString& tip, bool checkable = false)
{
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    return b;
}

} // namespace

SequencerPanel::SequencerPanel(std::function<EditorContext*()> context, std::function<bool()> isPlaying, QWidget* parent)
    : QWidget(parent)
    , m_context(std::move(context))
{
    m_doc = new SequencerDocument(m_context, std::move(isPlaying), this);
    m_layout = new SequencerLayout(m_doc, this);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    // The frame turns red while Auto Key records, so recording is never a surprise.
    m_frame = new QFrame(this);
    m_frame->setObjectName(QStringLiteral("SequencerFrame"));
    outer->addWidget(m_frame);
    auto* root = new QVBoxLayout(m_frame);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(2);

    BuildToolbar(root);

    auto* splitter = new QSplitter(Qt::Horizontal, m_frame);
    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(0);
    m_search = new QLineEdit(left);
    m_search->setPlaceholderText(tr("Search tracks"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedHeight(28);
    leftLayout->addWidget(m_search);
    m_trackList = new SequencerTrackList(m_layout, left);
    leftLayout->addWidget(m_trackList, 1);

    auto* right = new QWidget(splitter);
    auto* rightLayout = new QGridLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);
    m_ruler = new SequencerRuler(m_layout, right);
    m_stack = new QStackedWidget(right);
    m_sequenceView = new SequencerKeyView(m_layout, SequencerKeyView::Mode::Sequence, m_stack);
    m_dopeSheet = new SequencerKeyView(m_layout, SequencerKeyView::Mode::DopeSheet, m_stack);
    m_curves = new SequencerCurveView(m_layout, m_stack);
    m_layers = new SequencerLayerView(m_layout, m_stack);
    m_sequenceView->onChooseAnimationFile = [this](const QString& title, bool) {
        return chooseAssetFile ? chooseAssetFile(title, tr("Sequences (*.hesequence)"), false) : QString();
    };
    m_sequenceView->onChooseSoundFile = [this]() {
        return chooseAssetFile ? chooseAssetFile(tr("Sound"), tr("Sounds (*.wav *.mp3 *.flac *.ogg)"), false) : QString();
    };
    m_sequenceView->onEnterShot = [this](uint32_t track, size_t index) {
        if (m_doc->EnterShot(track, index)) ShowMessage(tr("Editing the shot; choose Back to the Sequence in the sequence menu to return."));
    };
    m_stack->addWidget(m_sequenceView);
    m_stack->addWidget(m_dopeSheet);
    m_stack->addWidget(m_curves);
    m_stack->addWidget(m_layers);
    m_scroll = new QScrollBar(Qt::Vertical, right);
    rightLayout->addWidget(m_ruler, 0, 0);
    rightLayout->addWidget(m_stack, 1, 0);
    rightLayout->addWidget(m_scroll, 1, 1);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({280, 800});
    root->addWidget(splitter, 1);

    BuildKeyBar(root);
    BuildShortcuts();

    m_layers->chooseClipFile = [this]() {
        return chooseAssetFile ? chooseAssetFile(tr("Clip for the layer"), tr("Animation clips (*.heanim)"), false) : QString();
    };
    m_trackList->onMakeClip = [this]() { MakeClipFromSelection(); };
    m_trackList->onSelectEntity = [this](entt::entity e) {
        if (onSelectEntity && e != entt::null) onSelectEntity(e);
    };
    connect(m_search, &QLineEdit::textChanged, m_layout, &SequencerLayout::SetFilter);
    connect(m_scroll, &QScrollBar::valueChanged, m_layout, &SequencerLayout::SetScrollY);
    connect(m_layout, &SequencerLayout::changed, this, [this]() { RefreshScroll(); });
    connect(m_doc, &SequencerDocument::stateChanged, this, [this]() { RefreshToolbar(); });
    connect(m_doc, &SequencerDocument::timeChanged, this, [this]() { RefreshToolbar(); RefreshKeyBar(); });
    connect(m_doc, &SequencerDocument::selectionChanged, this, [this]() { RefreshKeyBar(); });
    connect(m_doc, &SequencerDocument::assetChanged, this, [this]() {
        RefreshToolbar();
        RefreshKeyBar();
    });
    connect(m_doc, &SequencerDocument::opened, this, [this]() {
        RefreshToolbar();
        m_layout->FrameRange(0.0, m_doc->Duration(), m_stack->width());
        if (onComponentsChanged) onComponentsChanged();
    });
    connect(m_doc, &SequencerDocument::message, this, [this](const QString& text) { ShowMessage(text); });

    ShowView(View::DopeSheet);
    RefreshToolbar();
    RefreshKeyBar();
}

QAction* SequencerPanel::Action(const QString& id) const
{
    const auto it = m_actions.find(id);
    return it == m_actions.end() ? nullptr : it->second;
}

void SequencerPanel::BuildToolbar(QVBoxLayout* root)
{
    auto* bar = new QHBoxLayout();
    bar->setSpacing(2);
    m_sequenceButton = ToolButton(m_frame, tr("No sequence"), tr("What the Sequencer edits: open, create or save a sequence asset"));
    m_sequenceButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_sequenceButton->setPopupMode(QToolButton::InstantPopup);
    m_sequenceButton->setMinimumWidth(180);
    connect(m_sequenceButton, &QToolButton::clicked, this, [this]() { ShowSequenceMenu(); });
    bar->addWidget(m_sequenceButton);

    m_create = ToolButton(m_frame, tr("Create Sequence"), tr("Add a Timeline to the selected object and start animating it"));
    m_create->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_create, &QToolButton::clicked, this, [this]() {
        if (m_doc->CreateTimelineOn(m_selected) && onComponentsChanged) onComponentsChanged();
    });
    bar->addWidget(m_create);
    m_convert = ToolButton(m_frame, tr("Use Sequencer tracks"),
                           tr("This Timeline has tracks made in the old Timeline panel. Move them into the Sequencer; they play "
                              "exactly as before."));
    m_convert->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_convert, &QToolButton::clicked, this, [this]() { m_doc->ConvertLegacyTracks(); });
    bar->addWidget(m_convert);
    bar->addSpacing(8);

    auto* start = ToolButton(m_frame, QStringLiteral("⏮"), tr("Go to start (Home)"));
    auto* prevKey = ToolButton(m_frame, QStringLiteral("◆◀"), tr("Previous key ([)"));
    m_play = ToolButton(m_frame, QStringLiteral("▶"), tr("Play / pause (Space)"), true);
    auto* stop = ToolButton(m_frame, QStringLiteral("■"), tr("Stop and put the scene back as it was (Esc)"));
    auto* nextKey = ToolButton(m_frame, QStringLiteral("▶◆"), tr("Next key (])"));
    auto* end = ToolButton(m_frame, QStringLiteral("⏭"), tr("Go to end (End)"));
    m_loop = ToolButton(m_frame, QStringLiteral("⟲"), tr("Loop playback"), true);
    m_loop->setChecked(true);
    for (QToolButton* b : {start, prevKey, m_play, stop, nextKey, end, m_loop}) bar->addWidget(b);
    connect(start, &QToolButton::clicked, this, [this]() { m_doc->SetTime(0.0); });
    connect(end, &QToolButton::clicked, this, [this]() { m_doc->SetTime(m_doc->Duration()); });
    connect(prevKey, &QToolButton::clicked, this, [this]() { JumpToKey(-1); });
    connect(nextKey, &QToolButton::clicked, this, [this]() { JumpToKey(1); });
    connect(m_play, &QToolButton::toggled, this, [this](bool on) { m_doc->SetPlaying(on); });
    connect(stop, &QToolButton::clicked, this, [this]() {
        m_doc->SetPlaying(false);
        m_doc->EndPreview();
        ShowMessage(tr("The scene is back as it was; the animation is unchanged."));
    });
    connect(m_loop, &QToolButton::toggled, this, [this](bool on) { m_doc->SetLooping(on); });

    m_timeSpin = new QDoubleSpinBox(m_frame);
    m_timeSpin->setRange(0.0, 36000.0);
    m_timeSpin->setDecimals(3);
    m_timeSpin->setKeyboardTracking(false);
    m_timeSpin->setToolTip(tr("Playhead"));
    m_timeSpin->setMinimumWidth(80);
    connect(m_timeSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        if (m_updating) return;
        m_doc->SetTime(m_doc->ShowFrames() ? v / m_doc->FrameRate() : v);
    });
    m_units = new QComboBox(m_frame);
    m_units->addItem(tr("seconds"));
    m_units->addItem(tr("frames"));
    m_units->setToolTip(tr("Show time in seconds or frames (T)"));
    connect(m_units, qOverload<int>(&QComboBox::activated), this, [this](int i) { m_doc->SetShowFrames(i == 1); });
    bar->addWidget(m_timeSpin);
    m_lengthSpin = new QDoubleSpinBox(m_frame);
    m_lengthSpin->setRange(0.001, 36000.0);
    m_lengthSpin->setDecimals(3);
    m_lengthSpin->setKeyboardTracking(false);
    m_lengthSpin->setPrefix(tr("Length "));
    m_lengthSpin->setToolTip(tr("How long the sequence (or the open shot) is. You can also drag its end in the time ruler."));
    m_lengthSpin->setMinimumWidth(128);
    connect(m_lengthSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        if (m_updating) return;
        m_doc->SetDuration(m_doc->ShowFrames() ? v / m_doc->FrameRate() : v);
    });
    bar->addWidget(m_lengthSpin);
    bar->addWidget(m_units);
    bar->addSpacing(8);

    // Adding keys: one button, keying the whole transform by default; its menu keys parts of it or what is animated.
    m_keyButton = ToolButton(m_frame, tr("◆ Key"),
                             tr("Key the selected object's position, rotation and scale at the playhead (K keys what is "
                                "already animated). The arrow keys one part. Or turn on Auto Key and just move it."));
    m_keyButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_keyButton->setPopupMode(QToolButton::MenuButtonPopup);
    auto keyNow = [this](std::vector<std::string> properties) {
        if (m_selected == entt::null) {
            ShowMessage(tr("Select an object first, then key it."));
            return;
        }
        m_doc->KeyProperties(m_selected, properties);
    };
    connect(m_keyButton, &QToolButton::clicked, this, [keyNow]() {
        keyNow({"Transform.position", "Transform.rotation", "Transform.scale"});
    });
    auto* keyMenu = new QMenu(m_keyButton);
    keyMenu->addAction(tr("Key Transform (position, rotation and scale)"), this,
                       [keyNow]() { keyNow({"Transform.position", "Transform.rotation", "Transform.scale"}); });
    keyMenu->addAction(tr("Key Position"), this, [keyNow]() { keyNow({"Transform.position"}); });
    keyMenu->addAction(tr("Key Rotation"), this, [keyNow]() { keyNow({"Transform.rotation"}); });
    keyMenu->addAction(tr("Key Scale"), this, [keyNow]() { keyNow({"Transform.scale"}); });
    keyMenu->addSeparator();
    keyMenu->addAction(tr("Key Everything Animated (K)"), this, [this]() { m_doc->KeySelection(); });
    m_keyButton->setMenu(keyMenu);
    bar->addWidget(m_keyButton);

    m_autoKey = ToolButton(m_frame, tr("● Auto Key"),
                           tr("While on, every change you make to the selected object (gizmo or Inspector) becomes a key at "
                              "the playhead (Shift+K)"),
                           true);
    m_autoKey->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_autoKey, &QToolButton::toggled, this, [this](bool on) { m_doc->SetAutoKey(on); });
    bar->addWidget(m_autoKey);
    m_record = ToolButton(m_frame, tr("⏺ Record"),
                          tr("Record the selected object as you move it (or gameplay, in Play) into keys, smoothed and reduced; "
                             "press again to stop. The ⋯ menu records the viewport camera into a camera."),
                          true);
    m_record->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_record, &QToolButton::toggled, this, [this](bool on) {
        if (on == m_doc->Recording()) return;
        if (on) {
            if (!m_doc->StartRecording({m_selected})) {
                const QSignalBlocker block(m_record);
                m_record->setChecked(false);
                ShowMessage(tr("Select an object (and open its sequence) to record it."));
            }
        } else {
            m_doc->StopRecording();
        }
    });
    bar->addWidget(m_record);
    m_recordingBadge = new QLabel(tr("RECORDING"), m_frame);
    m_recordingBadge->setStyleSheet(QStringLiteral("QLabel { background: #d93b3b; color: white; padding: 2px 6px; border-radius: 3px; font-weight: bold; }"));
    m_recordingBadge->setToolTip(tr("Auto Key is on: edits to the selected object become keys."));
    bar->addWidget(m_recordingBadge);
    m_previewBadge = new QLabel(tr("PREVIEW"), m_frame);
    m_previewBadge->setStyleSheet(QStringLiteral("QLabel { background: #e8873a; color: #1a1a1a; padding: 2px 6px; border-radius: 3px; font-weight: bold; }"));
    m_previewBadge->setToolTip(tr("The scene shows the animation at the playhead. Saving keeps the scene as authored; "
                                  "Stop (Esc) puts it back."));
    bar->addWidget(m_previewBadge);

    m_snap = ToolButton(m_frame, tr("Snap"), tr("Snap keys and the playhead to frames (Ctrl+Shift+S; hold Shift while dragging to "
                                                "turn it off for a moment)"),
                        true);
    m_snap->setChecked(true);
    m_snap->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_snap, &QToolButton::toggled, this, [this](bool on) { m_doc->SetSnapping(on); });
    bar->addWidget(m_snap);
    bar->addStretch(1);

    auto* addTrack = ToolButton(m_frame, tr("+ Track"), tr("Add a track for the selected object"));
    addTrack->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(addTrack, &QToolButton::clicked, this, [this]() { ShowAddTrackMenu(); });
    bar->addWidget(addTrack);
    auto* quick = ToolButton(m_frame, tr("Quick Animate"), tr("Ready-made motion for the selected object, as ordinary keys you can edit"));
    quick->setToolButtonStyle(Qt::ToolButtonTextOnly);
    quick->setPopupMode(QToolButton::InstantPopup);
    auto* quickMenu = new QMenu(quick);
    connect(quickMenu, &QMenu::aboutToShow, this, [this, quickMenu]() {
        quickMenu->clear();
        PopulateQuickAnimateMenu(quickMenu, m_selected);
    });
    quick->setMenu(quickMenu);
    bar->addWidget(quick);

    m_tabs = new QTabBar(m_frame);
    m_tabs->addTab(tr("Sequence"));
    m_tabs->addTab(tr("Dope Sheet"));
    m_tabs->addTab(tr("Curves"));
    m_tabs->addTab(tr("Layers"));
    m_tabs->setTabToolTip(0, tr("Tracks as bars: move and retime whole tracks (1)"));
    m_tabs->setTabToolTip(1, tr("Every key: select, move, copy and retime keys (2)"));
    m_tabs->setTabToolTip(2, tr("Values over time: shape curves with tangents (3)"));
    m_tabs->setTabToolTip(3, tr("Clips layered over the tracks (4)"));
    m_tabs->setDrawBase(false);
    connect(m_tabs, &QTabBar::currentChanged, this, [this](int i) { ShowView(static_cast<View>(i)); });
    bar->addWidget(m_tabs);
    m_advanced = ToolButton(m_frame, tr("Advanced"), tr("Show tangent and weight settings for selected keys"), true);
    m_advanced->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_advanced, &QToolButton::toggled, this, [this](bool on) {
        m_layout->SetAdvanced(on);
        RefreshKeyBar();
    });
    bar->addWidget(m_advanced);
    auto* more = ToolButton(m_frame, QStringLiteral("⋯"), tr("More"));
    more->setPopupMode(QToolButton::InstantPopup);
    auto* moreMenu = new QMenu(more);
    moreMenu->addAction(tr("Keyboard Shortcuts..."), this, [this]() { ShowShortcutDialog(); });
    QAction* trail = moreMenu->addAction(tr("Show Motion Trail"));
    trail->setCheckable(true);
    trail->setChecked(m_doc->ShowMotionTrail());
    trail->setToolTip(tr("Draw the selected object's path over the sequence in the viewport, a tick per frame and a dot at each key"));
    connect(trail, &QAction::toggled, this, [this](bool on) { m_doc->SetShowMotionTrail(on); });
    moreMenu->addAction(tr("Record Viewport Camera into Selected Camera"), this, [this]() {
        EditorContext* ctx = m_context ? m_context() : nullptr;
        Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
        if (!scene || !scene->GetRegistry().valid(m_selected) || !scene->GetRegistry().all_of<CameraComponent>(m_selected)) {
            ShowMessage(tr("Select a camera first."));
            return;
        }
        if (m_doc->StartRecording({}, m_selected)) {
            const QSignalBlocker block(m_record);
            m_record->setChecked(true);
            ShowMessage(tr("Fly the viewport: the camera follows it and is recorded. Press Record to stop."));
        }
    });
    moreMenu->addAction(tr("Recording Settings..."), this, [this]() {
        bool ok = false;
        const double smoothing = QInputDialog::getDouble(this, tr("Recording"), tr("Smoothing (0 keeps every wobble, 1 is strong)"),
                                                         m_doc->recordSmoothing, 0.0, 1.0, 2, &ok);
        if (!ok) return;
        const double tolerance = QInputDialog::getDouble(this, tr("Recording"), tr("Key reduction tolerance (how far keys may stray)"),
                                                         m_doc->recordTolerance, 0.0, 100.0, 4, &ok);
        if (!ok) return;
        m_doc->recordSmoothing = static_cast<float>(smoothing);
        m_doc->recordTolerance = static_cast<float>(tolerance);
    });
    moreMenu->addAction(tr("Frame Rate..."), this, [this]() {
        bool ok = false;
        const double fps = QInputDialog::getDouble(this, tr("Frame rate"), tr("Frames per second (for snapping and frame display)"),
                                                   m_doc->FrameRate(), 1.0, 240.0, 3, &ok);
        if (ok) m_doc->Edit(tr("Frame rate"), [&](AnimationAsset& a) { a.frameRate = fps; return true; });
    });
    moreMenu->addAction(tr("Sequence Length..."), this, [this]() {
        if (!m_doc->IsOpen()) return;
        bool ok = false;
        const double length = QInputDialog::getDouble(this, tr("Sequence length"), tr("Seconds"), m_doc->Duration(), 0.001, 36000.0, 3, &ok);
        if (ok) m_doc->SetDuration(length);
    });
    moreMenu->addSeparator();
    moreMenu->addAction(tr("Insert Time at Playhead..."), this, [this]() {
        bool ok = false;
        const double amount = QInputDialog::getDouble(this, tr("Insert time"), tr("Seconds to insert; everything after the playhead moves later"),
                                                      1.0, 0.001, 3600.0, 3, &ok);
        if (ok) {
            const double at = m_doc->SnapTime(m_doc->Time());
            m_doc->Edit(tr("Insert time"), [&](AnimationAsset& a) { AnimationEdit::InsertTime(a, at, amount); return true; });
        }
    });
    moreMenu->addAction(tr("Remove Time..."), this, [this]() {
        const AnimationAsset& asset = m_doc->Asset();
        double from = m_doc->SnapTime(m_doc->Time()), to = from + 1.0;
        if (asset.rangeEnd > asset.rangeStart) {
            from = asset.rangeStart;
            to = asset.rangeEnd;
        } else {
            bool ok = false;
            const double amount = QInputDialog::getDouble(this, tr("Remove time"), tr("Seconds to remove after the playhead; later keys move earlier"),
                                                          1.0, 0.001, 3600.0, 3, &ok);
            if (!ok) return;
            to = from + amount;
        }
        m_doc->Edit(tr("Remove time"), [&](AnimationAsset& a) {
            AnimationEdit::RemoveTime(a, from, to);
            a.rangeStart = a.rangeEnd = 0.0;
            return true;
        });
    })->setToolTip(tr("Removes the playback range if one is set, else an amount after the playhead"));
    moreMenu->addAction(tr("Trim Selected Tracks to Range"), this, [this]() {
        const AnimationAsset& asset = m_doc->Asset();
        if (asset.rangeEnd <= asset.rangeStart || m_doc->SelectedTracks().empty()) {
            ShowMessage(tr("Set a playback range (right-click the ruler) and select tracks to trim."));
            return;
        }
        const std::vector<uint32_t> tracks(m_doc->SelectedTracks().begin(), m_doc->SelectedTracks().end());
        m_doc->Edit(tr("Trim tracks"), [&](AnimationAsset& a) { AnimationEdit::TrimTracks(a, tracks, a.rangeStart, a.rangeEnd); return true; });
    });
    more->setMenu(moreMenu);
    bar->addWidget(more);
    root->addLayout(bar);
}

void SequencerPanel::BuildKeyBar(QVBoxLayout* root)
{
    m_keyBar = new QWidget(m_frame);
    auto* bar = new QHBoxLayout(m_keyBar);
    bar->setContentsMargins(4, 0, 4, 0);
    m_keyLabel = new QLabel(m_keyBar);
    bar->addWidget(m_keyLabel);
    m_keyTime = new QDoubleSpinBox(m_keyBar);
    m_keyTime->setRange(0.0, 36000.0);
    m_keyTime->setDecimals(3);
    m_keyTime->setKeyboardTracking(false);
    m_keyTime->setPrefix(tr("at "));
    m_keyValue = new QDoubleSpinBox(m_keyBar);
    m_keyValue->setRange(-1e9, 1e9);
    m_keyValue->setDecimals(4);
    m_keyValue->setKeyboardTracking(false);
    m_keyValue->setPrefix(tr("value "));
    m_interpolation = new QComboBox(m_keyBar);
    m_interpolation->addItem(tr("Smooth"), static_cast<int>(CurveInterpolation::Cubic));
    m_interpolation->addItem(tr("Linear"), static_cast<int>(CurveInterpolation::Linear));
    m_interpolation->addItem(tr("Step"), static_cast<int>(CurveInterpolation::Constant));
    m_interpolation->setToolTip(tr("How the value moves on to the next key"));
    bar->addWidget(m_keyTime);
    bar->addWidget(m_keyValue);
    bar->addWidget(m_interpolation);
    m_advancedKey = new QWidget(m_keyBar);
    auto* adv = new QHBoxLayout(m_advancedKey);
    adv->setContentsMargins(0, 0, 0, 0);
    m_tangentMode = new QComboBox(m_advancedKey);
    m_tangentMode->addItem(tr("Auto clamped"), static_cast<int>(TangentMode::AutoClamped));
    m_tangentMode->addItem(tr("Auto"), static_cast<int>(TangentMode::Auto));
    m_tangentMode->addItem(tr("User"), static_cast<int>(TangentMode::User));
    m_tangentMode->addItem(tr("Broken"), static_cast<int>(TangentMode::Broken));
    m_tangentMode->setToolTip(tr("Auto clamped never overshoots the keys; User and Broken keep the tangents you set"));
    m_inSlope = new QDoubleSpinBox(m_advancedKey);
    m_outSlope = new QDoubleSpinBox(m_advancedKey);
    for (QDoubleSpinBox* s : {m_inSlope, m_outSlope}) {
        s->setRange(-1e6, 1e6);
        s->setDecimals(4);
        s->setKeyboardTracking(false);
    }
    m_inSlope->setPrefix(tr("in "));
    m_outSlope->setPrefix(tr("out "));
    adv->addWidget(m_tangentMode);
    adv->addWidget(m_inSlope);
    adv->addWidget(m_outSlope);
    bar->addWidget(m_advancedKey);
    m_keyText = new QLineEdit(m_keyBar);
    m_keyText->setMinimumWidth(140);
    m_keyFade = new QDoubleSpinBox(m_keyBar);
    m_keyFade->setRange(0.0, 60.0);
    m_keyFade->setDecimals(2);
    m_keyFade->setPrefix(tr("blend "));
    m_keyFade->setSuffix(tr(" s"));
    m_keyFade->setToolTip(tr("Cross-fade from the clip before (0 cuts)"));
    m_keyFade->setKeyboardTracking(false);
    m_effectAction = new QComboBox(m_keyBar);
    m_effectAction->addItem(tr("Play"), static_cast<int>(EffectAction::Play));
    m_effectAction->addItem(tr("Stop"), static_cast<int>(EffectAction::Stop));
    m_effectAction->addItem(tr("Burst"), static_cast<int>(EffectAction::Burst));
    m_keyNumber = new QDoubleSpinBox(m_keyBar);
    m_keyNumber->setRange(-1e9, 1e9);
    m_keyNumber->setDecimals(0);
    m_keyNumber->setKeyboardTracking(false);
    for (QWidget* w : {static_cast<QWidget*>(m_keyText), static_cast<QWidget*>(m_keyFade), static_cast<QWidget*>(m_effectAction),
                       static_cast<QWidget*>(m_keyNumber)}) {
        bar->addWidget(w);
    }
    bar->addStretch(1);
    m_message = new QLabel(m_keyBar);
    m_message->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholder-text); }"));
    bar->addWidget(m_message);
    root->addWidget(m_keyBar);

    auto keys = [this]() { return m_doc->SelectedKeys(); };
    connect(m_keyTime, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, keys](double v) {
        if (m_updating || keys().size() != 1) return;
        const auto k = keys().front();
        const double from = AnimationEdit::LaneTimes(m_doc->Asset().tracks[k.track], k.lane)[k.index];
        std::vector<AnimationEdit::KeyRef> moved;
        m_doc->Edit(tr("Key time"), [&](AnimationAsset& a) { moved = AnimationEdit::MoveKeys(a, {k}, v - from, 0.0f); return true; });
        m_doc->SetSelectedKeys(moved);
    });
    connect(m_keyValue, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, keys](double v) {
        if (m_updating || keys().size() != 1) return;
        const auto k = keys().front();
        m_doc->Edit(tr("Key value"), [&](AnimationAsset& a) {
            if (!AnimationEdit::IsCurveLane(a.tracks[k.track], k.lane)) return false;
            AnimationCurve& c = a.tracks[k.track].curves[k.lane];
            c.keys[k.index].value = static_cast<float>(v);
            c.Normalize();
            return true;
        });
    });
    connect(m_interpolation, qOverload<int>(&QComboBox::activated), this, [this, keys](int) {
        const auto mode = static_cast<CurveInterpolation>(m_interpolation->currentData().toInt());
        m_doc->Edit(tr("Interpolation"), [&](AnimationAsset& a) { AnimationEdit::SetInterpolation(a, keys(), mode); return true; });
    });
    connect(m_tangentMode, qOverload<int>(&QComboBox::activated), this, [this, keys](int) {
        const auto mode = static_cast<TangentMode>(m_tangentMode->currentData().toInt());
        m_doc->Edit(tr("Tangent mode"), [&](AnimationAsset& a) { AnimationEdit::SetTangentMode(a, keys(), mode); return true; });
    });
    // One event-like key: its text, cross-fade, effect action or number.
    auto editEventKey = [this, keys](const QString& label, const std::function<void(AnimationTrack&, size_t)>& fn) {
        if (m_updating || keys().size() != 1 || keys().front().lane != AnimationEdit::kEventLane) return;
        const auto k = keys().front();
        m_doc->Edit(label, [&](AnimationAsset& a) {
            fn(a.tracks[k.track], k.index);
            return true;
        });
    };
    connect(m_keyText, &QLineEdit::editingFinished, this, [this, editEventKey]() {
        const std::string text = m_keyText->text().toStdString();
        editEventKey(tr("Edit key"), [&](AnimationTrack& t, size_t i) {
            if (t.kind == AnimationTrackKind::Event) t.events[i].function = text;
            else if (t.kind == AnimationTrackKind::CharacterClip) t.clips[i].clip = text;
            else if (t.kind == AnimationTrackKind::Discrete) t.discrete[i].text = text;
        });
    });
    connect(m_keyFade, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, editEventKey](double v) {
        editEventKey(tr("Cross-fade"), [&](AnimationTrack& t, size_t i) {
            if (t.kind == AnimationTrackKind::CharacterClip) t.clips[i].crossFade = static_cast<float>(v);
        });
    });
    connect(m_effectAction, qOverload<int>(&QComboBox::activated), this, [this, editEventKey](int) {
        const auto action = static_cast<EffectAction>(m_effectAction->currentData().toInt());
        editEventKey(tr("Effect action"), [&](AnimationTrack& t, size_t i) {
            if (t.kind == AnimationTrackKind::Effect) t.effects[i].action = action;
        });
    });
    connect(m_keyNumber, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, editEventKey](double v) {
        editEventKey(tr("Edit key"), [&](AnimationTrack& t, size_t i) {
            if (t.kind == AnimationTrackKind::Effect) t.effects[i].burst = static_cast<int>(v);
            else if (t.kind == AnimationTrackKind::Discrete) t.discrete[i].value = static_cast<float>(v);
        });
    });
    for (QDoubleSpinBox* s : {m_inSlope, m_outSlope}) {
        connect(s, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, keys](double) {
            if (m_updating || keys().size() != 1) return;
            const auto k = keys().front();
            m_doc->Edit(tr("Tangent"), [&](AnimationAsset& a) {
                if (!AnimationEdit::IsCurveLane(a.tracks[k.track], k.lane)) return false;
                CurveKey& key = a.tracks[k.track].curves[k.lane].keys[k.index];
                if (key.tangentMode != TangentMode::Broken) key.tangentMode = TangentMode::User;
                key.inSlope = static_cast<float>(m_inSlope->value());
                key.outSlope = key.tangentMode == TangentMode::Broken ? static_cast<float>(m_outSlope->value()) : key.inSlope;
                return true;
            });
        });
    }
}

void SequencerPanel::BuildShortcuts()
{
    QSettings settings;
    for (const ShortcutInfo& info : kShortcuts) {
        auto* action = new QAction(tr(info.label), this);
        const QString id = QString::fromLatin1(info.id);
        action->setShortcut(QKeySequence(settings.value(QStringLiteral("Sequencer/Shortcuts/") + id, QString::fromLatin1(info.defaultKeys)).toString()));
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        addAction(action);
        m_actions[id] = action;
    }
    auto on = [this](const char* id, auto fn) { connect(m_actions[QString::fromLatin1(id)], &QAction::triggered, this, fn); };
    on("play", [this]() { m_play->toggle(); });
    on("stop", [this]() {
        m_doc->SetPlaying(false);
        m_doc->EndPreview();
    });
    on("key", [this]() { m_doc->KeySelection(); });
    on("autoKey", [this]() { m_autoKey->toggle(); });
    on("prevFrame", [this]() { StepFrames(-1); });
    on("nextFrame", [this]() { StepFrames(1); });
    on("prevKey", [this]() { JumpToKey(-1); });
    on("nextKey", [this]() { JumpToKey(1); });
    on("start", [this]() { m_doc->SetTime(0.0); });
    on("end", [this]() { m_doc->SetTime(m_doc->Duration()); });
    on("delete", [this]() { m_doc->DeleteSelection(); });
    on("copy", [this]() { m_doc->CopySelection(); });
    on("paste", [this]() { m_doc->Paste(); });
    on("frame", [this]() {
        if (m_stack->currentWidget() == m_curves) m_curves->FrameCurves();
        else m_layout->FrameRange(0.0, m_doc->Duration(), m_stack->width());
    });
    on("viewSequence", [this]() { ShowView(View::Sequence); });
    on("viewDope", [this]() { ShowView(View::DopeSheet); });
    on("viewCurves", [this]() { ShowView(View::Curves); });
    on("viewLayers", [this]() { ShowView(View::Layers); });
    on("snap", [this]() { m_snap->toggle(); });
    on("units", [this]() { m_doc->SetShowFrames(!m_doc->ShowFrames()); });
    on("duplicate", [this]() {
        const auto keys = m_doc->SelectedKeys();
        std::vector<AnimationEdit::KeyRef> copies;
        m_doc->Edit(tr("Duplicate keys"), [&](AnimationAsset& a) {
            copies = AnimationEdit::DuplicateKeys(a, keys, 1.0 / m_doc->FrameRate());
            return !copies.empty();
        });
        m_doc->SetSelectedKeys(copies);
    });
    on("split", [this]() { m_sequenceView->SplitAtPlayhead(); });
    on("marker", [this]() {
        const double time = m_doc->SnapTime(m_doc->Time());
        m_doc->Edit(tr("Add marker"), [&](AnimationAsset& a) {
            a.markers.push_back({time, "Marker " + std::to_string(a.markers.size() + 1)});
            std::sort(a.markers.begin(), a.markers.end(), [](const AnimationMarker& x, const AnimationMarker& y) { return x.time < y.time; });
            return true;
        });
    });
}

void SequencerPanel::ShowShortcutDialog()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Sequencer shortcuts"));
    auto* form = new QFormLayout(&dialog);
    std::map<QString, QKeySequenceEdit*> edits;
    for (const ShortcutInfo& info : kShortcuts) {
        const QString id = QString::fromLatin1(info.id);
        auto* edit = new QKeySequenceEdit(m_actions[id]->shortcut(), &dialog);
        form->addRow(tr(info.label), edit);
        edits[id] = edit;
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dialog, [&]() {
        for (const ShortcutInfo& info : kShortcuts) edits[QString::fromLatin1(info.id)]->setKeySequence(QKeySequence(QString::fromLatin1(info.defaultKeys)));
    });
    if (dialog.exec() != QDialog::Accepted) return;
    QSettings settings;
    for (const auto& [id, edit] : edits) {
        m_actions[id]->setShortcut(edit->keySequence());
        settings.setValue(QStringLiteral("Sequencer/Shortcuts/") + id, edit->keySequence().toString());
    }
}

void SequencerPanel::ShowView(View view)
{
    const int index = static_cast<int>(view);
    m_stack->setCurrentIndex(index);
    if (m_tabs->currentIndex() != index) {
        const QSignalBlocker block(m_tabs);
        m_tabs->setCurrentIndex(index);
    }
    m_ruler->setVisible(view != View::Layers);
    if (view == View::Curves) QTimer::singleShot(0, m_curves, [this]() { m_curves->FrameCurves(); });
}

void SequencerPanel::SetSelection(entt::entity selected)
{
    m_selected = selected;
    m_doc->SetEditorSelection(selected);
    EditorContext* ctx = m_context ? m_context() : nullptr;
    Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
    // Selecting an object with a Timeline opens it; other objects stay keyable in the open sequence.
    if (scene && scene->GetRegistry().valid(selected) && scene->GetRegistry().all_of<TimelineComponent>(selected)) {
        m_doc->Open(selected);
    } else if (!m_doc->IsOpen()) {
        m_doc->Close();
    }
    RefreshToolbar();
}

void SequencerPanel::EndPreview()
{
    m_doc->EndPreview();
}

void SequencerPanel::RefreshToolbar()
{
    m_updating = true;
    const bool open = m_doc->IsOpen();
    m_sequenceButton->setText(m_doc->Title() + QStringLiteral("  ▾"));
    EditorContext* ctx = m_context ? m_context() : nullptr;
    Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
    m_create->setVisible(!open && scene && scene->GetRegistry().valid(m_selected));
    m_convert->setVisible(open && m_doc->HasLegacyTracks());
    if (m_play->isChecked() != m_doc->Playing()) m_play->setChecked(m_doc->Playing());
    m_play->setText(m_doc->Playing() ? QStringLiteral("⏸") : QStringLiteral("▶"));
    m_loop->setChecked(m_doc->Looping());
    m_autoKey->setChecked(m_doc->AutoKey());
    if (m_record) {
        const QSignalBlocker block(m_record);
        m_record->setChecked(m_doc->Recording());
    }
    m_snap->setChecked(m_doc->Snapping());
    m_units->setCurrentIndex(m_doc->ShowFrames() ? 1 : 0);
    m_timeSpin->setDecimals(m_doc->ShowFrames() ? 0 : 3);
    m_timeSpin->setValue(m_doc->ShowFrames() ? std::round(m_doc->Time() * m_doc->FrameRate()) : m_doc->Time());
    m_lengthSpin->setDecimals(m_doc->ShowFrames() ? 0 : 3);
    m_lengthSpin->setSuffix(m_doc->ShowFrames() ? tr(" f") : tr(" s"));
    m_lengthSpin->setValue(m_doc->ShowFrames() ? std::round(m_doc->Duration() * m_doc->FrameRate()) : m_doc->Duration());
    m_recordingBadge->setVisible(m_doc->AutoKey());
    m_previewBadge->setVisible(m_doc->Previewing() && !m_doc->AutoKey());
    const QString frameStyle = m_doc->AutoKey() ? QStringLiteral("QFrame#SequencerFrame { border: 2px solid #d93b3b; }")
                                                : QStringLiteral("QFrame#SequencerFrame { border: 2px solid transparent; }");
    if (m_frame->styleSheet() != frameStyle) m_frame->setStyleSheet(frameStyle); // styles every widget in the panel again
    for (QWidget* w : {static_cast<QWidget*>(m_play), static_cast<QWidget*>(m_timeSpin), static_cast<QWidget*>(m_lengthSpin),
                       static_cast<QWidget*>(m_autoKey)}) w->setEnabled(open);
    m_updating = false;
}

void SequencerPanel::RefreshKeyBar()
{
    m_updating = true;
    const auto& keys = m_doc->SelectedKeys();
    const AnimationAsset& asset = m_doc->Asset();
    const bool one = keys.size() == 1 && keys.front().track < asset.tracks.size();
    const bool curve = one && AnimationEdit::IsCurveLane(asset.tracks[keys.front().track], keys.front().lane);
    m_keyLabel->setText(keys.empty() ? tr("No keys selected") : tr("%n key(s)", nullptr, static_cast<int>(keys.size())));
    m_keyTime->setVisible(one);
    m_keyValue->setVisible(curve);
    m_interpolation->setVisible(!keys.empty());
    m_advancedKey->setVisible(m_layout->Advanced() && curve);
    const AnimationTrack* eventTrack = one && !curve ? &asset.tracks[keys.front().track] : nullptr;
    const size_t ei = one ? keys.front().index : 0;
    const AnimationTrackKind ek = eventTrack ? eventTrack->kind : AnimationTrackKind::Property;
    m_keyText->setVisible(eventTrack && (ek == AnimationTrackKind::Event || ek == AnimationTrackKind::CharacterClip ||
                                         (ek == AnimationTrackKind::Discrete && AnimatablePropertyRegistry::Instance().Find(eventTrack->property) &&
                                          AnimatablePropertyRegistry::Instance().Find(eventTrack->property)->kind == AnimValueKind::String)));
    m_keyFade->setVisible(eventTrack && ek == AnimationTrackKind::CharacterClip);
    m_effectAction->setVisible(eventTrack && ek == AnimationTrackKind::Effect);
    m_keyNumber->setVisible(eventTrack && (ek == AnimationTrackKind::Effect || (ek == AnimationTrackKind::Discrete && !m_keyText->isVisible())));
    m_interpolation->setVisible(!keys.empty() && !eventTrack);
    if (eventTrack) {
        if (ek == AnimationTrackKind::Event) {
            m_keyText->setPlaceholderText(tr("function to call"));
            m_keyText->setText(QString::fromStdString(eventTrack->events[ei].function));
        } else if (ek == AnimationTrackKind::CharacterClip) {
            m_keyText->setPlaceholderText(tr("clip"));
            m_keyText->setText(QString::fromStdString(eventTrack->clips[ei].clip));
            m_keyFade->setValue(eventTrack->clips[ei].crossFade);
        } else if (ek == AnimationTrackKind::Effect) {
            m_effectAction->setCurrentIndex(m_effectAction->findData(static_cast<int>(eventTrack->effects[ei].action)));
            m_keyNumber->setPrefix(tr("burst "));
            m_keyNumber->setValue(eventTrack->effects[ei].burst);
        } else {
            m_keyText->setText(QString::fromStdString(eventTrack->discrete[ei].text));
            m_keyNumber->setPrefix(tr("value "));
            m_keyNumber->setValue(eventTrack->discrete[ei].value);
        }
    }
    if (one) {
        const auto& k = keys.front();
        m_keyTime->setValue(AnimationEdit::LaneTimes(asset.tracks[k.track], k.lane)[k.index]);
        if (curve) {
            const CurveKey& key = asset.tracks[k.track].curves[k.lane].keys[k.index];
            m_keyValue->setValue(key.value);
            m_interpolation->setCurrentIndex(m_interpolation->findData(static_cast<int>(key.interpolation)));
            m_tangentMode->setCurrentIndex(m_tangentMode->findData(static_cast<int>(key.tangentMode)));
            m_inSlope->setValue(key.inSlope);
            m_outSlope->setValue(key.outSlope);
            m_outSlope->setEnabled(key.tangentMode == TangentMode::Broken);
        }
    }
    m_updating = false;
}

void SequencerPanel::RefreshScroll()
{
    const QSignalBlocker block(m_scroll);
    const int page = std::max(1, m_stack->height());
    m_scroll->setRange(0, std::max(0, m_layout->ContentHeight() - page + m_layout->RowHeight()));
    m_scroll->setPageStep(page);
    m_scroll->setValue(m_layout->ScrollY());
    m_scroll->setVisible(m_layout->ContentHeight() > page);
}

void SequencerPanel::StepFrames(int frames)
{
    m_doc->SetPlaying(false);
    const double fps = m_doc->FrameRate();
    m_doc->SetTime(std::max(0.0, (std::round(m_doc->Time() * fps) + frames) / fps));
}

void SequencerPanel::JumpToKey(int direction)
{
    const AnimationAsset& asset = m_doc->Asset();
    const double now = m_doc->Time();
    double best = direction > 0 ? 1e30 : -1e30;
    for (const AnimationTrack& track : asset.tracks) {
        for (int lane : AnimationEdit::Lanes(track)) {
            for (double t : AnimationEdit::LaneTimes(track, lane)) {
                if (direction > 0 && t > now + 1e-4) best = std::min(best, t);
                if (direction < 0 && t < now - 1e-4) best = std::max(best, t);
            }
        }
    }
    if (std::fabs(best) < 1e29) {
        m_doc->SetPlaying(false);
        m_doc->SetTime(best);
    }
}

void SequencerPanel::ShowMessage(const QString& text)
{
    m_message->setText(text);
    QTimer::singleShot(6000, m_message, [label = m_message, text]() {
        if (label->text() == text) label->clear();
    });
}

void SequencerPanel::ShowSequenceMenu()
{
    QMenu menu(this);
    const bool open = m_doc->IsOpen();
    TimelineComponent* timeline = m_doc->Timeline();
    if (m_doc->InShot()) {
        menu.addAction(tr("‹ Back to the Sequence"), this, [this]() { m_doc->ExitShot(); });
        menu.exec(m_sequenceButton->mapToGlobal(QPoint(0, m_sequenceButton->height())));
        return;
    }
    QAction* own = menu.addAction(tr("Edit this Timeline's own sequence"), this, [this]() { m_doc->UseEmbedded(); });
    own->setEnabled(open);
    own->setCheckable(true);
    own->setChecked(open && m_doc->GetSource() == SequencerDocument::Source::Embedded);
    if (timeline && !timeline->animationPath.empty()) {
        QAction* file = menu.addAction(tr("Edit %1").arg(QString::fromStdString(timeline->animationPath)), this, [this, timeline]() {
            m_doc->UseFile(QString::fromStdString(timeline->animationPath));
        });
        file->setCheckable(true);
        file->setChecked(m_doc->GetSource() == SequencerDocument::Source::File);
    }
    menu.addSeparator();
    menu.addAction(tr("Save as Reusable Asset..."), this, [this]() {
        const QString path = chooseAssetFile ? chooseAssetFile(tr("Save animation as"), tr("Sequence (*.hesequence);;Clip for one object (*.heanim)"), true)
                                             : QString();
        if (path.isEmpty()) return;
        QString error;
        if (!m_doc->UseFile(path, &error)) ShowMessage(error);
        else ShowMessage(tr("This Timeline now plays %1; other Timelines can play it too.").arg(path));
    })->setEnabled(open);
    menu.addAction(tr("Play an Existing Asset..."), this, [this]() {
        const QString path = chooseAssetFile ? chooseAssetFile(tr("Animation to play"), tr("Animations (*.hesequence *.heanim)"), false) : QString();
        if (!path.isEmpty()) m_doc->UseFile(path);
    })->setEnabled(open);
    if (timeline && !timeline->animationPath.empty()) {
        menu.addAction(tr("Stop Playing the Asset"), this, [this]() {
            m_doc->Edit(tr("Stop playing asset"), [&](AnimationAsset&) {
                m_doc->Timeline()->animationPath.clear();
                m_doc->Timeline()->bindingOverrides.clear();
                return true;
            });
            m_doc->UseEmbedded();
        });
    }
    menu.exec(m_sequenceButton->mapToGlobal(QPoint(0, m_sequenceButton->height())));
}

void SequencerPanel::AddCinematicMenu(QMenu& menu, Scene* scene)
{
    QMenu* cine = menu.addMenu(tr("Cinematic"));
    const bool open = m_doc->IsOpen();
    const double time = m_doc->SnapTime(m_doc->Time());
    const bool cameraSelected = scene && scene->GetRegistry().valid(m_selected) && scene->GetRegistry().all_of<CameraComponent>(m_selected);
    // A cut to the selected camera: its view from the playhead on, blending from the last view when asked.
    auto addCut = [this, scene, time](double blend) {
        m_doc->Edit(blend > 0.0 ? tr("Add camera blend") : tr("Add camera cut"), [&](AnimationAsset& a) {
            if (a.kind != AnimationAssetKind::Sequence) return false;
            const uint32_t slot = AnimationEdit::BindEntity(a, *scene, Entity(m_selected, scene), Entity(m_doc->Owner(), scene));
            const uint32_t track = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::CameraCut, 0, {}, {});
            auto& cuts = a.tracks[track].cuts;
            cuts.erase(std::remove_if(cuts.begin(), cuts.end(), [&](const CameraCutKey& k) { return std::fabs(k.time - time) < 5e-4; }), cuts.end());
            cuts.push_back({time, slot, blend});
            std::stable_sort(cuts.begin(), cuts.end(), [](const CameraCutKey& x, const CameraCutKey& y) { return x.time < y.time; });
            return true;
        });
        ShowView(View::Sequence);
    };
    QAction* cut = cine->addAction(tr("Cut to Selected Camera at Playhead"), this, [addCut]() { addCut(0.0); });
    cut->setEnabled(open && cameraSelected);
    cut->setToolTip(tr("From here on, the view comes from the selected camera"));
    QAction* blend = cine->addAction(tr("Blend to Selected Camera at Playhead..."), this, [this, addCut]() {
        bool ok = false;
        const double seconds = QInputDialog::getDouble(this, tr("Camera blend"), tr("Seconds to move from the last view"), 1.0, 0.05, 60.0, 2, &ok);
        if (ok) addCut(seconds);
    });
    blend->setEnabled(open && cameraSelected);
    if (!cameraSelected) cine->addAction(tr("(select a camera to cut to it)"))->setEnabled(false);
    cine->addSeparator();
    cine->addAction(tr("Sound at Playhead..."), this, [this, time]() {
        const QString path = chooseAssetFile ? chooseAssetFile(tr("Sound to place"), tr("Sounds (*.wav *.mp3 *.flac *.ogg)"), false) : QString();
        if (path.isEmpty()) return;
        std::vector<float> peaks;
        double length = 0.0;
        AudioEngine::ReadWaveform(AnimationLibrary::Resolve(path.toStdString()), 0.05, peaks, length);
        m_doc->Edit(tr("Add sound"), [&](AnimationAsset& a) {
            const uint32_t track = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::Audio, 0, {}, {});
            AudioSection s;
            s.time = time;
            s.length = length > 0.0 ? length : 5.0;
            s.sound = path.toStdString();
            auto& list = a.tracks[track].audio;
            list.push_back(s);
            std::stable_sort(list.begin(), list.end(), [](const AudioSection& x, const AudioSection& y) { return x.time < y.time; });
            a.duration = std::max(a.duration, s.End());
            return true;
        });
        ShowView(View::Sequence);
    })->setEnabled(open);
    cine->addAction(tr("Title at Playhead..."), this, [this, time]() {
        bool ok = false;
        const QString text = QInputDialog::getMultiLineText(this, tr("Title"), tr("Text on screen"), {}, &ok);
        if (!ok || text.isEmpty()) return;
        m_doc->Edit(tr("Add title"), [&](AnimationAsset& a) {
            const uint32_t track = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::Title, 0, {}, {});
            TitleSection s;
            s.time = time;
            s.text = text.toStdString();
            auto& list = a.tracks[track].titles;
            list.push_back(s);
            std::stable_sort(list.begin(), list.end(), [](const TitleSection& x, const TitleSection& y) { return x.time < y.time; });
            a.duration = std::max(a.duration, s.End());
            return true;
        });
        ShowView(View::Sequence);
    })->setEnabled(open);
    // Places a shot's sequence on the Shots track at the playhead; returns its track and index there.
    auto placeShot = [this, time](const QString& path, double length, uint32_t& track, uint32_t& index) {
        return m_doc->Edit(tr("Add shot"), [&](AnimationAsset& a) {
            track = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::Shots, 0, {}, {});
            AnimationSection s;
            s.time = time;
            s.length = length;
            s.clipPath = path.toStdString();
            s.name = QFileInfo(path).baseName().toStdString();
            auto& list = a.tracks[track].sections;
            list.push_back(s);
            std::stable_sort(list.begin(), list.end(), [](const AnimationSection& x, const AnimationSection& y) { return x.time < y.time; });
            index = static_cast<uint32_t>(std::find_if(list.begin(), list.end(), [&](const AnimationSection& x) {
                                              return x.time == s.time && x.clipPath == s.clipPath;
                                          }) - list.begin());
            a.duration = std::max(a.duration, s.End());
            return true;
        });
    };
    cine->addAction(tr("New Shot at Playhead..."), this, [this, placeShot]() {
        const QString path = chooseAssetFile ? chooseAssetFile(tr("New shot"), tr("Sequence (*.hesequence)"), true) : QString();
        if (path.isEmpty()) return;
        // An empty shot in the sequence's own frame rate and letterbox, opened at once to add its cameras and motion.
        AnimationAsset shot;
        shot.kind = AnimationAssetKind::Sequence;
        shot.name = QFileInfo(path).baseName().toStdString();
        shot.duration = 5.0;
        shot.frameRate = m_doc->Asset().frameRate;
        shot.letterbox = m_doc->Asset().letterbox;
        std::string error;
        if (!AnimationLibrary::Save(path.toStdString(), shot, error)) {
            ShowMessage(tr("Could not save the shot: %1").arg(QString::fromStdString(error)));
            return;
        }
        uint32_t track = 0, index = 0;
        if (!placeShot(path, shot.duration, track, index)) return;
        ShowView(View::Sequence);
        if (m_doc->EnterShot(track, index)) ShowMessage(tr("Editing the new shot; choose Back to the Sequence in the sequence menu to return."));
    })->setEnabled(open);
    cine->addAction(tr("Shot from File..."), this, [this, placeShot]() {
        const QString path = chooseAssetFile ? chooseAssetFile(tr("Shot to place"), tr("Sequences (*.hesequence)"), false) : QString();
        if (path.isEmpty()) return;
        const auto shot = AnimationLibrary::Load(path.toStdString());
        uint32_t track = 0, index = 0;
        placeShot(path, shot ? std::max(shot->duration, 0.1) : 5.0, track, index);
        ShowView(View::Sequence);
    })->setEnabled(open);
    cine->addSeparator();
    QMenu* letterbox = cine->addMenu(tr("Letterbox"));
    for (const auto& [name, aspect] : {std::pair<QString, float>{tr("None"), 0.0f}, {tr("1.85:1 (widescreen)"), 1.85f}, {tr("2.39:1 (scope)"), 2.39f}}) {
        QAction* a = letterbox->addAction(name);
        a->setCheckable(true);
        a->setChecked(std::fabs(m_doc->Asset().letterbox - aspect) < 1e-3);
        const float value = aspect;
        connect(a, &QAction::triggered, this, [this, value]() {
            m_doc->Edit(tr("Letterbox"), [&](AnimationAsset& asset) { asset.letterbox = value; return true; });
        });
    }
    letterbox->setEnabled(open);
    auto scenePath = [this](const QString& title, std::string AnimationAsset::*field) {
        const QString path = chooseAssetFile ? chooseAssetFile(title, tr("Scenes (*.hescene *.scene *.json)"), false) : QString();
        m_doc->Edit(title, [&](AnimationAsset& asset) { asset.*field = path.toStdString(); return true; });
    };
    cine->addAction(m_doc->Asset().nextScene.empty() ? tr("Scene to Load When It Ends...")
                                                     : tr("Scene to Load When It Ends: %1").arg(QString::fromStdString(m_doc->Asset().nextScene)),
                    this, [scenePath]() { scenePath(tr("Scene to load when it ends (Cancel for none)"), &AnimationAsset::nextScene); })
        ->setEnabled(open);
    cine->addAction(m_doc->Asset().skipScene.empty() ? tr("Scene to Load When Skipped...")
                                                     : tr("Scene to Load When Skipped: %1").arg(QString::fromStdString(m_doc->Asset().skipScene)),
                    this, [scenePath]() { scenePath(tr("Scene to load when skipped (Cancel for the same as when it ends)"), &AnimationAsset::skipScene); })
        ->setEnabled(open);
    if (TimelineComponent* timeline = m_doc->Timeline()) {
        cine->addSeparator();
        auto flag = [this](const QString& label, bool TimelineComponent::*field, bool value) {
            m_doc->Edit(label, [&](AnimationAsset&) { m_doc->Timeline()->*field = value; return true; });
        };
        QAction* block = cine->addAction(tr("Players Watch (gameplay input is ignored)"));
        block->setCheckable(true);
        block->setChecked(timeline->blockInput);
        connect(block, &QAction::toggled, this, [flag](bool on) { flag(tr("Cinematic input"), &TimelineComponent::blockInput, on); });
        QAction* skip = cine->addAction(tr("Players Can Skip It"));
        skip->setCheckable(true);
        skip->setChecked(timeline->skippable);
        connect(skip, &QAction::toggled, this, [flag](bool on) { flag(tr("Skippable"), &TimelineComponent::skippable, on); });
    }
}

void SequencerPanel::ShowAddTrackMenu()
{
    EditorContext* ctx = m_context ? m_context() : nullptr;
    Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
    QMenu menu(this);
    if (m_doc->IsOpen()) {
        AddCinematicMenu(menu, scene);
        menu.addSeparator();
    }
    if (!scene || !scene->GetRegistry().valid(m_selected)) {
        menu.addAction(tr("Select an object to add its tracks"))->setEnabled(false);
        menu.exec(QCursor::pos());
        return;
    }
    Entity entity(m_selected, scene);
    // Properties grouped by component; a new track starts with a key of the current value at the playhead.
    std::map<std::string, QMenu*> groups;
    for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
        AnimValue v{};
        std::string text;
        const bool has = p->kind == AnimValueKind::String ? (p->getText && p->getText(entity, text)) : (p->get && p->get(entity, v));
        if (!has) continue;
        QMenu*& group = groups[p->component];
        if (!group) group = menu.addMenu(QString::fromStdString(p->component));
        const std::string name = p->component + "." + p->path;
        group->addAction(QString::fromStdString(p->displayName), this, [this, name]() { m_doc->ToggleKey(m_selected, name); });
    }
    menu.addSeparator();
    auto addKeyed = [this](AnimationTrackKind kind, const std::function<void(AnimationTrack&, double)>& firstKey, const QString& label) {
        if (!m_doc->IsOpen() && !m_doc->CreateTimelineOn(m_selected)) return;
        const double time = m_doc->SnapTime(m_doc->Time());
        m_doc->Edit(label, [&](AnimationAsset& a) {
            uint32_t slot = 0;
            if (a.kind == AnimationAssetKind::Sequence) {
                Scene* s = m_doc->GetScene();
                slot = AnimationEdit::BindEntity(a, *s, Entity(m_selected, s), Entity(m_doc->Owner(), s));
            } else if (m_selected != m_doc->Owner()) {
                return false;
            }
            AnimationTrack track;
            track.kind = kind;
            track.slot = slot;
            firstKey(track, time);
            a.tracks.push_back(track);
            return true;
        });
    };
    // Motion: follow a path, look at or orbit another object (picked from the scene).
    QMenu* motion = menu.addMenu(tr("Motion"));
    auto addMotion = [this, scene](MotionKind kind) {
        QStringList names;
        std::vector<entt::entity> handles;
        for (auto [handle, tag] : scene->GetRegistry().view<TagComponent>().each()) {
            if (handle == m_selected) continue;
            if (kind == MotionKind::FollowPath && !scene->GetRegistry().all_of<PathComponent>(handle)) continue;
            names << QString::fromStdString(tag.tag);
            handles.push_back(handle);
        }
        if (names.isEmpty()) {
            ShowMessage(kind == MotionKind::FollowPath ? tr("Add a Path component to an object first; its children are the path's points.")
                                                       : tr("There is no other object to use."));
            return;
        }
        bool ok = false;
        const QString title = kind == MotionKind::FollowPath ? tr("Follow which path?")
                            : kind == MotionKind::LookAt   ? tr("Look at what?")
                            : kind == MotionKind::Chase    ? tr("Chase what?")
                                                           : tr("Orbit what?");
        const QString chosen = QInputDialog::getItem(this, title, title, names, 0, false, &ok);
        if (!ok) return;
        const entt::entity target = handles[static_cast<size_t>(names.indexOf(chosen))];
        if (!m_doc->IsOpen() && !m_doc->CreateTimelineOn(m_selected)) return;
        const double time = m_doc->SnapTime(m_doc->Time());
        m_doc->Edit(tr("Add motion"), [&](AnimationAsset& a) {
            if (a.kind != AnimationAssetKind::Sequence) return false;
            const uint32_t slot = AnimationEdit::BindEntity(a, *scene, Entity(m_selected, scene), Entity(m_doc->Owner(), scene));
            const uint32_t targetSlot = AnimationEdit::BindEntity(a, *scene, Entity(target, scene), Entity(m_doc->Owner(), scene));
            AnimationTrack t;
            t.kind = AnimationTrackKind::Motion;
            t.slot = slot;
            t.motion.kind = kind;
            t.motion.target = targetSlot;
            // Follow Path runs the whole path over the next five seconds; Orbit goes once round in ten.
            if (kind == MotionKind::FollowPath) {
                t.curves[0].SetKey(time, 0.0f, CurveInterpolation::Cubic);
                t.curves[0].SetKey(time + 5.0, 1.0f, CurveInterpolation::Cubic);
            } else if (kind == MotionKind::Orbit) {
                t.curves[0].SetKey(time, 0.0f, CurveInterpolation::Linear);
                t.curves[0].SetKey(time + 10.0, 360.0f, CurveInterpolation::Linear);
            } else if (kind == MotionKind::Chase) {
                // Behind and above, scaled to the target: a classic chase shot to adjust in the track's settings.
                float size = 20.0f; // an object without a mesh of its own (a ship made of parts): a ship-sized guess
                auto& registry = scene->GetRegistry();
                if (const auto* mesh = registry.try_get<MeshRendererComponent>(target); mesh && registry.all_of<TransformComponent>(target)) {
                    const AABB box = mesh->GetWorldBounds(registry.get<TransformComponent>(target).GetLocalMatrix());
                    size = std::max(1.0f, vlen(vsub(box.max, box.min)));
                }
                t.motion.offset = {-1.2f * size, 0.35f * size, 0.0f};
                t.motion.lookAhead = 0.25f * size;
            }
            a.tracks.push_back(t);
            a.duration = std::max(a.duration, AnimationEdit::LastKeyTime(a));
            return true;
        });
        ShowView(View::Sequence);
    };
    motion->addAction(tr("Follow Path..."), this, [addMotion]() { addMotion(MotionKind::FollowPath); });
    motion->addAction(tr("Look At..."), this, [addMotion]() { addMotion(MotionKind::LookAt); });
    motion->addAction(tr("Orbit..."), this, [addMotion]() { addMotion(MotionKind::Orbit); });
    motion->addAction(tr("Chase..."), this, [addMotion]() { addMotion(MotionKind::Chase); });
    if (entity.HasComponent<CameraComponent>()) {
        motion->addSeparator();
        motion->addAction(tr("Camera Shake"), this, [this, scene]() {
            if (!m_doc->IsOpen() && !m_doc->CreateTimelineOn(m_selected)) return;
            // Noise on position and rotation, keyed at their current values if they have no keys yet.
            const double time = m_doc->SnapTime(m_doc->Time());
            m_doc->Edit(tr("Camera shake"), [&](AnimationAsset& a) {
                Entity camera(m_selected, scene);
                uint32_t slot = 0;
                if (a.kind == AnimationAssetKind::Sequence) slot = AnimationEdit::BindEntity(a, *scene, camera, Entity(m_doc->Owner(), scene));
                std::string error;
                for (const char* name : {"Transform.position", "Transform.rotation"}) {
                    const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(name);
                    const auto keyed = AnimationEdit::KeyCurrentValue(a, slot, {}, camera, *p, time, error);
                    if (!keyed) return false;
                    const bool rotation = std::string(name) == "Transform.rotation";
                    for (int c = 0; c < 3; ++c) {
                        a.tracks[keyed->track].curves[c].modifiers.push_back(
                            {CurveModifierType::Noise, rotation ? 0.6f : 0.04f, rotation ? 7.0f : 9.0f, static_cast<float>(c * 13 + 1), 0.5f});
                    }
                }
                return true;
            });
            ShowMessage(tr("Camera shake added as Noise modifiers on its position and rotation: change them from the track menu."));
        });
    }
    menu.addSeparator();
    menu.addAction(tr("Clip (reusable animation) from File..."), this, [this]() {
        const QString path = chooseAssetFile ? chooseAssetFile(tr("Clip to place"), tr("Animation clips (*.heanim)"), false) : QString();
        if (path.isEmpty()) return;
        if (!m_doc->IsOpen() && !m_doc->CreateTimelineOn(m_selected)) return;
        const double time = m_doc->SnapTime(m_doc->Time());
        m_doc->Edit(tr("Add clip"), [&](AnimationAsset& a) {
            uint32_t slot = 0;
            if (a.kind == AnimationAssetKind::Sequence) {
                Scene* s = m_doc->GetScene();
                slot = AnimationEdit::BindEntity(a, *s, Entity(m_selected, s), Entity(m_doc->Owner(), s));
            }
            AnimationSection section;
            section.time = time;
            section.clipPath = path.toStdString();
            AnimationEdit::AddSection(a, slot, std::move(section));
            return true;
        });
        ShowView(View::Sequence);
    });
    menu.addAction(tr("Make Reusable Clip from Selected Tracks..."), this, [this]() { MakeClipFromSelection(); })
        ->setEnabled(!m_doc->SelectedTracks().empty());
    menu.addSeparator();
    menu.addAction(tr("Event (call a script function)..."), this, [this, addKeyed]() {
        bool ok = false;
        const QString function = QInputDialog::getText(this, tr("Event"), tr("Function to call on the object's script"), QLineEdit::Normal, {}, &ok);
        if (!ok || function.isEmpty()) return;
        addKeyed(AnimationTrackKind::Event, [&](AnimationTrack& t, double time) { t.events.push_back({time, function.toStdString(), false}); },
                 tr("Add event track"));
    });
    if (entity.HasComponent<ParticleEmitterComponent>()) {
        menu.addAction(tr("Effect (play, stop or burst particles)"), this, [addKeyed, this]() {
            addKeyed(AnimationTrackKind::Effect, [](AnimationTrack& t, double time) { t.effects.push_back({time, EffectAction::Play, 0}); },
                     tr("Add effect track"));
        });
    }
    if (entity.HasComponent<CharacterComponent>()) {
        QMenu* clips = menu.addMenu(tr("Character clip"));
        for (const auto& clip : entity.GetComponent<CharacterComponent>().clips) {
            const std::string name = clip.name;
            clips->addAction(QString::fromStdString(name), this, [addKeyed, name, this]() {
                addKeyed(AnimationTrackKind::CharacterClip, [&](AnimationTrack& t, double time) { t.clips.push_back({time, name, 0.25f}); },
                         tr("Add clip track"));
            });
        }
        if (clips->isEmpty()) clips->addAction(tr("(the character has no clips loaded)"))->setEnabled(false);
    }
    menu.exec(QCursor::pos());
}

void SequencerPanel::MakeClipFromSelection()
{
    const std::vector<uint32_t> tracks(m_doc->SelectedTracks().begin(), m_doc->SelectedTracks().end());
    if (tracks.empty()) {
        ShowMessage(tr("Select the tracks to make into a clip."));
        return;
    }
    // Saved as a .heanim it can be placed on other objects and in other sequences; Cancel keeps it in this one.
    const QString path = chooseAssetFile ? chooseAssetFile(tr("Save the clip (Cancel keeps it inside this sequence)"),
                                                           tr("Animation clips (*.heanim)"), true)
                                         : QString();
    std::string error;
    m_doc->Edit(tr("Make clip"), [&](AnimationAsset& a) {
        std::shared_ptr<const AnimationAsset> clip;
        const auto track = AnimationEdit::MakeClipFromTracks(a, tracks, path.isEmpty() ? std::string("Clip") : QFileInfo(path).baseName().toStdString(),
                                                             &clip, error);
        if (!track) return false;
        if (!path.isEmpty() && clip) {
            if (!AnimationLibrary::Save(path.toStdString(), *clip, error)) return false;
            for (AnimationSection& s : a.tracks[*track].sections) {
                if (s.clip == clip) {
                    s.clip.reset();
                    s.clipPath = path.toStdString();
                }
            }
        }
        return true;
    });
    if (!error.empty()) ShowMessage(QString::fromStdString(error));
    m_doc->SetSelectedTracks({});
    ShowView(View::Sequence);
}

void SequencerPanel::PopulateQuickAnimateMenu(QMenu* menu, entt::entity entity)
{
    using AnimationEdit::QuickAnimation;
    struct Item { QuickAnimation kind; const char* tip; };
    const Item items[] = {
        {QuickAnimation::FlyBy, "Flies past from one side to the other, banking as it goes"},
        {QuickAnimation::Orbit, "Circles around where it is now, facing the way it travels"},
        {QuickAnimation::Spin, "One full turn, repeating"},
        {QuickAnimation::Bob, "Gently up and down, repeating"},
        {QuickAnimation::Pulse, "Grows a little and back, repeating"},
        {QuickAnimation::Fade, "Fades its material (or light) out"},
        {QuickAnimation::Flicker, "Its light flickers, repeating"},
    };
    EditorContext* ctx = m_context ? m_context() : nullptr;
    Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
    const bool valid = scene && scene->GetRegistry().valid(entity);
    for (const Item& item : items) {
        QAction* action = menu->addAction(QString::fromUtf8(AnimationEdit::QuickAnimationName(item.kind)), this, [this, entity, kind = item.kind]() {
            QString error;
            if (m_doc->QuickAnimate(entity, kind, &error)) {
                ShowMessage(tr("%1 added as keys; edit them like any others.").arg(QString::fromUtf8(AnimationEdit::QuickAnimationName(kind))));
                if (onComponentsChanged) onComponentsChanged();
            } else if (!error.isEmpty()) {
                ShowMessage(error);
            }
        });
        action->setToolTip(tr(item.tip));
        action->setStatusTip(tr(item.tip));
        if (!valid) action->setEnabled(false);
        else if (item.kind == QuickAnimation::Flicker) action->setEnabled(scene->GetRegistry().all_of<LightComponent>(entity));
        else if (item.kind == QuickAnimation::Fade)
            action->setEnabled(scene->GetRegistry().any_of<LightComponent, MaterialComponent>(entity));
    }
    menu->setToolTipsVisible(true);
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
