#if HEPHAESTUS_EDITOR_QT_UI

#include "TimelinePanel.h"

#include "EditorTheme.h"
#include "EditorUndoCommand.h"
#include "../InspectorSelectionModel.h"
#include "../../Animation/Timeline.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/CharacterComponent.h"
#include "../../Scene/Components.h"
#include "../../Scene/Entity.h"
#include "../../Scene/Scene.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace Hephaestus {
namespace QtEditor {

namespace {
constexpr int kHeaderWidth = 180;
constexpr int kRulerHeight = 22;
constexpr int kRowHeight = 24;
constexpr int kKeyHitRadius = 6;

QColor TrackColor(TimelineTrackType type)
{
    switch (type) {
    case TimelineTrackType::Animation: return QColor(0x6c, 0x9b, 0xe8);
    case TimelineTrackType::Event: return QColor(0xe8, 0xc5, 0x47);
    case TimelineTrackType::Effect: return QColor(0xa9, 0x56, 0xd0);
    default: return QColor(0x4c, 0xc0, 0x8a);
    }
}

std::string EntityName(Scene& scene, entt::entity entity)
{
    auto& reg = scene.GetRegistry();
    return reg.valid(entity) && reg.all_of<TagComponent>(entity) ? reg.get<TagComponent>(entity).tag : std::string();
}
} // namespace

// The ruler, track headers and keys. Fits the timeline's length to its width.
class TimelineTrackView : public QWidget
{
public:
    explicit TimelineTrackView(TimelinePanel* panel, QWidget* parent) : QWidget(parent), m_panel(panel)
    {
        setFocusPolicy(Qt::ClickFocus);
        setMouseTracking(false);
        setAccessibleName(tr("Timeline tracks"));
    }

    void UpdateHeight()
    {
        const TimelineComponent* timeline = m_panel->CurrentTimeline();
        const int rows = timeline ? static_cast<int>(timeline->tracks.size()) : 0;
        setMinimumHeight(kRulerHeight + std::max(1, rows) * kRowHeight + 4);
        update();
    }

protected:
    float Duration() const
    {
        const TimelineComponent* timeline = m_panel->CurrentTimeline();
        return timeline ? std::max(0.1f, timeline->duration) : 1.0f;
    }
    float PixelsPerSecond() const { return std::max(1.0f, (width() - kHeaderWidth - 14) / Duration()); }
    int XAt(float time) const { return kHeaderWidth + 6 + static_cast<int>(std::lround(time * PixelsPerSecond())); }
    float TimeAt(int x) const { return std::clamp((x - kHeaderWidth - 6) / PixelsPerSecond(), 0.0f, Duration()); }
    int TrackAt(int y) const { return y < kRulerHeight ? -1 : (y - kRulerHeight) / kRowHeight; }

    int KeyAt(int track, int x) const
    {
        const TimelineComponent* timeline = m_panel->CurrentTimeline();
        if (!timeline || track < 0 || track >= static_cast<int>(timeline->tracks.size())) return -1;
        const auto& keys = timeline->tracks[track].keys;
        for (int i = static_cast<int>(keys.size()) - 1; i >= 0; --i) {
            if (std::abs(XAt(keys[i].time) - x) <= kKeyHitRadius) return i;
        }
        return -1;
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QPalette& pal = palette();
        p.fillRect(rect(), pal.color(QPalette::Base));
        TimelineComponent* timeline = m_panel->CurrentTimeline();
        if (!timeline) {
            p.setPen(pal.color(QPalette::PlaceholderText));
            p.drawText(rect(), Qt::AlignCenter,
                       tr("Select an entity with a Timeline component, or add one with Add Component > Timeline."));
            return;
        }
        Scene* scene = m_panel->ActiveScene();
        const float duration = Duration();

        // Ruler: a label every step that leaves 60 px between labels.
        p.fillRect(QRect(0, 0, width(), kRulerHeight), pal.color(QPalette::AlternateBase));
        float step = 0.1f;
        for (float candidate : { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f, 300.0f }) {
            step = candidate;
            if (candidate * PixelsPerSecond() >= 60.0f) break;
        }
        p.setPen(pal.color(QPalette::Mid));
        for (float t = 0.0f; t <= duration + 1e-4f; t += step) {
            const int x = XAt(t);
            p.drawLine(x, kRulerHeight - 6, x, height());
            p.setPen(pal.color(QPalette::Text));
            p.drawText(QRect(x + 3, 0, 60, kRulerHeight - 4), Qt::AlignLeft | Qt::AlignVCenter,
                       QString::number(t, 'g', 4) + QStringLiteral("s"));
            p.setPen(pal.color(QPalette::Mid));
        }

        for (int i = 0; i < static_cast<int>(timeline->tracks.size()); ++i) {
            const TimelineTrack& track = timeline->tracks[i];
            const QRect row(0, kRulerHeight + i * kRowHeight, width(), kRowHeight);
            if (i == m_panel->m_track) {
                p.fillRect(row, pal.color(QPalette::Highlight).darker(250));
            } else if (i % 2) {
                p.fillRect(row, pal.color(QPalette::AlternateBase));
            }
            const entt::entity target = m_panel->TargetOf(i);
            const bool missing = !scene || target == entt::null;
            QString name = track.target.empty() ? tr("(this entity)") : QString::fromStdString(track.target);
            p.setPen(missing ? QColor(0xe0, 0x5a, 0x5a) : track.muted ? pal.color(QPalette::PlaceholderText)
                                                                       : pal.color(QPalette::Text));
            p.fillRect(QRect(0, row.top() + 4, 4, kRowHeight - 8), TrackColor(track.type));
            const QString label = name + QStringLiteral("  ") + tr(TimelineTrackTypeName(track.type)) +
                                  (track.muted ? tr(" (muted)") : QString()) + (missing ? tr(" (missing)") : QString());
            p.drawText(QRect(10, row.top(), kHeaderWidth - 14, kRowHeight), Qt::AlignLeft | Qt::AlignVCenter,
                       p.fontMetrics().elidedText(label, Qt::ElideMiddle, kHeaderWidth - 14));
            p.setPen(pal.color(QPalette::Mid));
            p.drawLine(0, row.bottom(), width(), row.bottom());

            for (int k = 0; k < static_cast<int>(track.keys.size()); ++k) {
                const TimelineKey& key = track.keys[k];
                const QPointF c(XAt(key.time), row.center().y() + 0.5);
                const bool selected = i == m_panel->m_track && k == m_panel->m_key;
                QPainterPath diamond;
                diamond.moveTo(c.x(), c.y() - 6);
                diamond.lineTo(c.x() + 6, c.y());
                diamond.lineTo(c.x(), c.y() + 6);
                diamond.lineTo(c.x() - 6, c.y());
                diamond.closeSubpath();
                p.setPen(QPen(selected ? pal.color(QPalette::HighlightedText) : QColor(0, 0, 0, 160), selected ? 2 : 1));
                p.setBrush(selected ? TrackColor(track.type).lighter(140) : TrackColor(track.type));
                p.drawPath(diamond);
                QString text;
                if (track.type == TimelineTrackType::Effect) {
                    text = tr(TimelineEffectActionName(key.action));
                } else if (track.type != TimelineTrackType::Transform) {
                    text = QString::fromStdString(key.text);
                }
                if (!text.isEmpty()) {
                    p.setPen(pal.color(QPalette::Text));
                    p.drawText(QPointF(c.x() + 9, c.y() + 4), text);
                }
            }
        }
        p.setPen(pal.color(QPalette::Mid));
        p.drawLine(kHeaderWidth, 0, kHeaderWidth, height());

        const int x = XAt(m_panel->m_time);
        p.setPen(QPen(QColor(0xe8, 0x87, 0x3a), 2));
        p.drawLine(x, 0, x, height());
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        TimelineComponent* timeline = m_panel->CurrentTimeline();
        if (!timeline) return;
        const QPoint pos = event->position().toPoint();
        const int track = TrackAt(pos.y());
        const bool onTrack = track >= 0 && track < static_cast<int>(timeline->tracks.size());
        if (event->button() == Qt::RightButton) {
            if (onTrack) {
                m_panel->Select(track, KeyAt(track, pos.x()));
                m_panel->ShowTrackMenu(track, event->globalPosition().toPoint());
            }
            return;
        }
        if (event->button() != Qt::LeftButton) return;
        if (pos.x() < kHeaderWidth) {
            if (onTrack) m_panel->Select(track, -1);
            return;
        }
        const int key = onTrack ? KeyAt(track, pos.x()) : -1;
        if (key >= 0) {
            m_panel->Select(track, key);
            m_dragKey = true;
            m_dragMoved = false;
            return;
        }
        if (onTrack) m_panel->Select(track, -1);
        m_scrubbing = true;
        m_panel->SetTime(TimeAt(pos.x()));
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int x = event->position().toPoint().x();
        if (m_scrubbing) {
            m_panel->SetTime(TimeAt(x));
            return;
        }
        TimelineComponent* timeline = m_panel->CurrentTimeline();
        if (!m_dragKey || !timeline || m_panel->m_track < 0 || m_panel->m_key < 0) return;
        if (!m_dragMoved) {
            m_panel->Edit("Move timeline key");
            m_dragMoved = true;
        }
        timeline = m_panel->CurrentTimeline();
        auto& keys = timeline->tracks[m_panel->m_track].keys;
        if (m_panel->m_key >= static_cast<int>(keys.size())) return;
        keys[m_panel->m_key].time = std::round(TimeAt(x) * 100.0f) / 100.0f;
        update();
    }

    void mouseReleaseEvent(QMouseEvent*) override
    {
        m_scrubbing = false;
        if (m_dragKey && m_dragMoved) {
            // Re-sort and keep the moved key selected.
            TimelineComponent* timeline = m_panel->CurrentTimeline();
            if (timeline && m_panel->m_track >= 0 && m_panel->m_track < static_cast<int>(timeline->tracks.size())) {
                auto& track = timeline->tracks[m_panel->m_track];
                if (m_panel->m_key < static_cast<int>(track.keys.size())) {
                    const TimelineKey moved = track.keys[m_panel->m_key];
                    track.keys.erase(track.keys.begin() + m_panel->m_key);
                    const auto at = std::upper_bound(track.keys.begin(), track.keys.end(), moved.time,
                                                     [](float t, const TimelineKey& k) { return t < k.time; });
                    const int index = static_cast<int>(at - track.keys.begin());
                    track.keys.insert(at, moved);
                    m_panel->Select(m_panel->m_track, index);
                }
            }
            m_panel->Preview();
        }
        m_dragKey = false;
        m_dragMoved = false;
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        TimelineComponent* timeline = m_panel->CurrentTimeline();
        const QPoint pos = event->position().toPoint();
        const int track = TrackAt(pos.y());
        if (!timeline || pos.x() < kHeaderWidth || track < 0 || track >= static_cast<int>(timeline->tracks.size())) return;
        if (KeyAt(track, pos.x()) >= 0) return;
        m_panel->Select(track, -1);
        m_panel->SetTime(TimeAt(pos.x()));
        m_panel->AddKey();
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            m_panel->DeleteSelection();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    TimelinePanel* m_panel;
    bool m_scrubbing = false;
    bool m_dragKey = false;
    bool m_dragMoved = false;
};

TimelinePanel::TimelinePanel(std::function<EditorContext*()> context, std::function<bool()> isPlaying, QWidget* parent)
    : QWidget(parent)
    , m_context(std::move(context))
    , m_isPlaying(std::move(isPlaying))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    auto* bar = new QHBoxLayout();
    m_title = new QLabel(this);
    m_addTimeline = new QPushButton(Theme::Icon(QStringLiteral("plus")), tr("Add Timeline"), this);
    m_addTimeline->setToolTip(tr("Add a Timeline component to the selected entity"));
    m_play = new QToolButton(this);
    m_play->setIcon(Theme::Icon(QStringLiteral("play"), Theme::IconTone::Success));
    m_play->setCheckable(true);
    m_play->setToolTip(tr("Preview: play the timeline in the editor (transforms and characters)"));
    m_stop = new QToolButton(this);
    m_stop->setIcon(Theme::Icon(QStringLiteral("stop")));
    m_stop->setToolTip(tr("Stop the preview and put previewed entities back"));
    m_timeSpin = new QDoubleSpinBox(this);
    m_timeSpin->setDecimals(2);
    m_timeSpin->setSingleStep(0.1);
    m_timeSpin->setSuffix(tr(" s"));
    m_timeSpin->setAccessibleName(tr("Playhead time"));
    m_addTrack = new QToolButton(this);
    m_addTrack->setText(tr("Add Track"));
    m_addTrack->setIcon(Theme::Icon(QStringLiteral("plus")));
    m_addTrack->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_addTrack->setPopupMode(QToolButton::InstantPopup);
    m_addTrack->setToolTip(tr("Add a track for the selected entity (or this timeline's entity)"));
    auto* trackMenu = new QMenu(m_addTrack);
    trackMenu->addAction(tr("Transform"), this, [this]() { AddTrack(TimelineTrackType::Transform); });
    trackMenu->addAction(tr("Animation (character clip)"), this, [this]() { AddTrack(TimelineTrackType::Animation); });
    trackMenu->addAction(tr("Event (script function)"), this, [this]() { AddTrack(TimelineTrackType::Event); });
    trackMenu->addAction(tr("Effect (particles)"), this, [this]() { AddTrack(TimelineTrackType::Effect); });
    m_addTrack->setMenu(trackMenu);
    m_addKey = new QToolButton(this);
    m_addKey->setText(tr("Key"));
    m_addKey->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_addKey->setToolTip(tr("Add a key at the playhead on the selected track (a transform key records where the target is now)"));
    m_delete = new QToolButton(this);
    m_delete->setIcon(Theme::Icon(QStringLiteral("trash")));
    m_delete->setToolTip(tr("Delete the selected key, or the selected track"));
    bar->addWidget(m_title, 1);
    bar->addWidget(m_addTimeline);
    bar->addWidget(m_play);
    bar->addWidget(m_stop);
    bar->addWidget(m_timeSpin);
    bar->addWidget(m_addTrack);
    bar->addWidget(m_addKey);
    bar->addWidget(m_delete);
    layout->addLayout(bar);

    m_view = new TimelineTrackView(this, this);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(m_view);
    layout->addWidget(scroll, 1);

    m_keyEditor = new QWidget(this);
    auto* keyLayout = new QHBoxLayout(m_keyEditor);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    m_keyLabel = new QLabel(m_keyEditor);
    m_keyTime = new QDoubleSpinBox(m_keyEditor);
    m_keyTime->setDecimals(2);
    m_keyTime->setSingleStep(0.1);
    m_keyTime->setSuffix(tr(" s"));
    m_keyTime->setAccessibleName(tr("Key time"));
    m_ease = new QComboBox(m_keyEditor);
    for (TimelineEase ease : { TimelineEase::Linear, TimelineEase::Smooth, TimelineEase::Step }) {
        m_ease->addItem(tr(TimelineEaseName(ease)), static_cast<int>(ease));
    }
    m_ease->setToolTip(tr("How the transform moves on to the next key"));
    m_smoothing = new QSpinBox(m_keyEditor);
    m_smoothing->setRange(0, 100);
    m_smoothing->setPrefix(tr("Smoothing "));
    m_smoothing->setSuffix(tr("%"));
    m_smoothing->setAccessibleName(tr("Track smoothing"));
    m_smoothing->setToolTip(tr("Smooths this track's whole path: 0 follows the keys, 50 is a smooth curve through "
                               "every key, 100 moves straight from the first key to the last. The keys are kept."));
    m_setTransform = new QPushButton(tr("Set to Current Transform"), m_keyEditor);
    m_clip = new QComboBox(m_keyEditor);
    m_clip->setEditable(true);
    m_clip->setMinimumContentsLength(14);
    m_clip->setToolTip(tr("Character clip to play"));
    m_fade = new QDoubleSpinBox(m_keyEditor);
    m_fade->setRange(0.0, 10.0);
    m_fade->setDecimals(2);
    m_fade->setSingleStep(0.1);
    m_fade->setPrefix(tr("Crossfade "));
    m_fade->setSuffix(tr(" s"));
    m_function = new QLineEdit(m_keyEditor);
    m_function->setPlaceholderText(tr("Function on the target's script"));
    m_action = new QComboBox(m_keyEditor);
    for (TimelineEffectAction action : { TimelineEffectAction::Play, TimelineEffectAction::Stop, TimelineEffectAction::Burst }) {
        m_action->addItem(tr(TimelineEffectActionName(action)), static_cast<int>(action));
    }
    m_count = new QSpinBox(m_keyEditor);
    m_count->setRange(0, 100000);
    m_count->setPrefix(tr("Count "));
    m_count->setToolTip(tr("Particles for Burst; 0 uses the emitter's own burst"));
    for (QWidget* widget : std::initializer_list<QWidget*>{ m_keyLabel, m_keyTime, m_ease, m_smoothing, m_setTransform, m_clip, m_fade,
                                                            m_function, m_action, m_count }) {
        keyLayout->addWidget(widget);
    }
    keyLayout->addStretch(1);
    layout->addWidget(m_keyEditor);

    auto editKey = [this](const char* label, const std::function<void(TimelineKey&)>& change) {
        if (m_updating) return;
        TimelineComponent* timeline = CurrentTimeline();
        if (!timeline || m_track < 0 || m_key < 0) return;
        Edit(label);
        timeline = CurrentTimeline();
        auto& keys = timeline->tracks[m_track].keys;
        if (m_key >= static_cast<int>(keys.size())) return;
        change(keys[m_key]);
        Preview();
        m_view->update();
    };

    connect(m_addTimeline, &QPushButton::clicked, this, [this]() {
        EditorContext* ctx = Context();
        Scene* scene = ActiveScene();
        if (!ctx || !scene || !scene->GetRegistry().valid(m_selected)) return;
        EditorUndoManager::PushSnapshot(ctx, "Add Timeline");
        BatchAddComponent(*scene, { m_selected }, "Timeline");
        ctx->MarkDirty();
        SetSelection(m_selected);
        if (onComponentsChanged) onComponentsChanged();
    });
    connect(m_play, &QToolButton::toggled, this, [this](bool on) {
        m_playingPreview = on;
        if (on) {
            const TimelineComponent* timeline = CurrentTimeline();
            if (timeline && m_time >= timeline->duration) SetTime(0.0f);
            m_clock.restart();
        }
    });
    connect(m_stop, &QToolButton::clicked, this, [this]() {
        m_play->setChecked(false);
        EndPreview();
        m_time = 0.0f;
        Refresh();
    });
    connect(m_timeSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (!m_updating) SetTime(static_cast<float>(v));
    });
    connect(m_addKey, &QToolButton::clicked, this, [this]() { AddKey(); });
    connect(m_delete, &QToolButton::clicked, this, &TimelinePanel::DeleteSelection);
    connect(m_keyTime, &QDoubleSpinBox::editingFinished, this, [this, editKey]() {
        const float time = static_cast<float>(m_keyTime->value());
        editKey("Move timeline key", [&](TimelineKey& key) { key.time = time; });
        if (TimelineComponent* timeline = CurrentTimeline(); timeline && m_track >= 0) {
            auto& track = timeline->tracks[m_track];
            Timeline::SortKeys(track);
            for (int i = 0; i < static_cast<int>(track.keys.size()); ++i) {
                if (track.keys[i].time == time) m_key = i;
            }
            Refresh();
        }
    });
    connect(m_ease, &QComboBox::activated, this, [this, editKey](int index) {
        const auto ease = static_cast<TimelineEase>(m_ease->itemData(index).toInt());
        editKey("Edit timeline key", [&](TimelineKey& key) { key.ease = ease; });
    });
    connect(m_smoothing, &QSpinBox::editingFinished, this, [this]() {
        TimelineComponent* timeline = CurrentTimeline();
        if (m_updating || !timeline || m_track < 0) return;
        const float smoothing = static_cast<float>(m_smoothing->value());
        if (timeline->tracks[m_track].smoothing == smoothing) return;
        Edit("Smooth timeline track");
        CurrentTimeline()->tracks[m_track].smoothing = smoothing;
        Preview();
    });
    connect(m_setTransform, &QPushButton::clicked, this, [this, editKey]() {
        Scene* scene = ActiveScene();
        const entt::entity target = TargetOf(m_track);
        if (!scene || target == entt::null || !scene->GetRegistry().all_of<TransformComponent>(target)) return;
        const TransformComponent transform = scene->GetRegistry().get<TransformComponent>(target);
        editKey("Key transform", [&](TimelineKey& key) {
            key.position = transform.position;
            key.rotation = transform.rotation;
            key.scale = transform.scale;
        });
        m_restore.erase(target); // the pose it has now is the one the user wants to keep
    });
    auto setClip = [this, editKey]() {
        const std::string text = m_clip->currentText().trimmed().toStdString();
        editKey("Edit timeline key", [&](TimelineKey& key) { key.text = text; });
    };
    connect(m_clip, &QComboBox::activated, this, setClip);
    connect(m_clip->lineEdit(), &QLineEdit::editingFinished, this, setClip);
    connect(m_fade, &QDoubleSpinBox::editingFinished, this, [this, editKey]() {
        const float fade = static_cast<float>(m_fade->value());
        editKey("Edit timeline key", [&](TimelineKey& key) { key.value = fade; });
    });
    connect(m_function, &QLineEdit::editingFinished, this, [this, editKey]() {
        const std::string text = m_function->text().trimmed().toStdString();
        editKey("Edit timeline key", [&](TimelineKey& key) { key.text = text; });
    });
    connect(m_action, &QComboBox::activated, this, [this, editKey](int index) {
        const auto action = static_cast<TimelineEffectAction>(m_action->itemData(index).toInt());
        editKey("Edit timeline key", [&](TimelineKey& key) { key.action = action; });
    });
    connect(m_count, &QSpinBox::editingFinished, this, [this, editKey]() {
        const float count = static_cast<float>(m_count->value());
        editKey("Edit timeline key", [&](TimelineKey& key) { key.value = count; });
    });

    m_timer.setInterval(16);
    connect(&m_timer, &QTimer::timeout, this, &TimelinePanel::Tick);
    m_timer.start();
    m_clock.start();
    Refresh();
}

EditorContext* TimelinePanel::Context() const
{
    return m_context ? m_context() : nullptr;
}

Scene* TimelinePanel::ActiveScene() const
{
    EditorContext* ctx = Context();
    return ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
}

TimelineComponent* TimelinePanel::CurrentTimeline() const
{
    Scene* scene = ActiveScene();
    if (!scene || scene != m_ownerScene) return nullptr;
    auto& reg = scene->GetRegistry();
    return reg.valid(m_owner) ? reg.try_get<TimelineComponent>(m_owner) : nullptr;
}

entt::entity TimelinePanel::TargetOf(int track) const
{
    Scene* scene = ActiveScene();
    const TimelineComponent* timeline = CurrentTimeline();
    if (!scene || !timeline || track < 0 || track >= static_cast<int>(timeline->tracks.size())) return entt::null;
    Entity target = Timeline::ResolveTarget(*scene, Entity(m_owner, scene), timeline->tracks[track]);
    return target ? static_cast<entt::entity>(target) : entt::null;
}

void TimelinePanel::SetSelection(entt::entity selected)
{
    Scene* scene = ActiveScene();
    m_selected = selected;
    if (scene && scene->GetRegistry().valid(selected) && scene->GetRegistry().all_of<TimelineComponent>(selected) &&
        (selected != m_owner || scene != m_ownerScene)) {
        EndPreview();
        m_owner = selected;
        m_ownerScene = scene;
        m_track = -1;
        m_key = -1;
        m_time = 0.0f;
    }
    Refresh();
}

void TimelinePanel::Refresh()
{
    Scene* scene = ActiveScene();
    TimelineComponent* timeline = CurrentTimeline();
    const bool playing = m_isPlaying && m_isPlaying();
    m_updating = true;
    if (timeline) {
        m_title->setText(tr("Timeline: %1").arg(QString::fromStdString(EntityName(*scene, m_owner))));
        m_timeSpin->setRange(0.0, timeline->duration);
        m_timeSpin->setValue(m_time);
        if (m_track >= static_cast<int>(timeline->tracks.size())) m_track = -1;
        if (m_track < 0 || m_key >= static_cast<int>(timeline->tracks[m_track].keys.size())) m_key = -1;
    } else {
        m_title->setText(tr("No timeline selected"));
        m_track = m_key = -1;
    }
    const bool selectedHasTimeline = scene && scene->GetRegistry().valid(m_selected) &&
                                     scene->GetRegistry().all_of<TimelineComponent>(m_selected);
    m_addTimeline->setVisible(!playing && scene && scene->GetRegistry().valid(m_selected) && !selectedHasTimeline);
    const bool editable = timeline && !playing;
    for (QWidget* widget : std::initializer_list<QWidget*>{ m_play, m_stop, m_timeSpin, m_addTrack, m_delete }) {
        widget->setEnabled(editable);
    }
    m_addKey->setEnabled(editable && m_track >= 0);
    m_delete->setEnabled(editable && m_track >= 0);
    m_updating = false;
    RefreshKeyEditor();
    m_view->UpdateHeight();
}

void TimelinePanel::RefreshKeyEditor()
{
    TimelineComponent* timeline = CurrentTimeline();
    const bool hasKey = timeline && m_track >= 0 && m_key >= 0 && !(m_isPlaying && m_isPlaying());
    m_keyEditor->setVisible(hasKey);
    if (!hasKey) return;
    const TimelineTrack& track = timeline->tracks[m_track];
    const TimelineKey& key = track.keys[m_key];
    m_updating = true;
    m_keyLabel->setText(tr("%1 key").arg(tr(TimelineTrackTypeName(track.type))));
    m_keyTime->setRange(0.0, timeline->duration);
    m_keyTime->setValue(key.time);
    const bool transform = track.type == TimelineTrackType::Transform;
    const bool animation = track.type == TimelineTrackType::Animation;
    const bool event = track.type == TimelineTrackType::Event;
    const bool effect = track.type == TimelineTrackType::Effect;
    m_ease->setVisible(transform);
    m_smoothing->setVisible(transform);
    m_setTransform->setVisible(transform);
    m_clip->setVisible(animation);
    m_fade->setVisible(animation);
    m_function->setVisible(event);
    m_action->setVisible(effect);
    m_count->setVisible(effect);
    m_ease->setCurrentIndex(m_ease->findData(static_cast<int>(key.ease)));
    m_smoothing->setValue(static_cast<int>(std::lround(track.smoothing)));
    m_action->setCurrentIndex(m_action->findData(static_cast<int>(key.action)));
    m_count->setValue(static_cast<int>(key.value));
    m_fade->setValue(key.value);
    m_function->setText(QString::fromStdString(key.text));
    if (animation) {
        m_clip->clear();
        Scene* scene = ActiveScene();
        const entt::entity target = TargetOf(m_track);
        if (scene && target != entt::null && scene->GetRegistry().all_of<CharacterComponent>(target)) {
            for (const AnimationClip& clip : scene->GetRegistry().get<CharacterComponent>(target).clips) {
                m_clip->addItem(QString::fromStdString(clip.name.empty() ? clip.id : clip.name));
            }
        }
        m_clip->setCurrentText(QString::fromStdString(key.text));
    }
    m_updating = false;
}

void TimelinePanel::Select(int track, int key)
{
    m_track = track;
    m_key = key;
    Refresh();
}

void TimelinePanel::SetTime(float time, bool preview)
{
    const TimelineComponent* timeline = CurrentTimeline();
    if (!timeline) return;
    m_time = std::clamp(time, 0.0f, std::max(0.0f, timeline->duration));
    m_updating = true;
    m_timeSpin->setValue(m_time);
    m_updating = false;
    if (preview) Preview();
    m_view->update();
}

void TimelinePanel::Preview()
{
    Scene* scene = ActiveScene();
    TimelineComponent* timeline = CurrentTimeline();
    if (!scene || !timeline || (m_isPlaying && m_isPlaying())) return;
    if (m_restoreScene != scene) {
        m_restore.clear();
        m_restoreScene = scene;
    }
    auto& reg = scene->GetRegistry();
    for (int i = 0; i < static_cast<int>(timeline->tracks.size()); ++i) {
        if (timeline->tracks[i].type != TimelineTrackType::Transform) continue;
        const entt::entity target = TargetOf(i);
        if (target == entt::null || !reg.all_of<TransformComponent>(target) || m_restore.count(target)) continue;
        const auto& t = reg.get<TransformComponent>(target);
        m_restore.emplace(target, Pose{ t.position, t.rotation, t.scale });
    }
    Timeline::Evaluate(*scene, Entity(m_owner, scene), *timeline, m_time);
}

void TimelinePanel::EndPreview()
{
    m_playingPreview = false;
    if (m_play && m_play->isChecked()) {
        const QSignalBlocker block(m_play);
        m_play->setChecked(false);
    }
    Scene* scene = ActiveScene();
    if (scene && scene == m_restoreScene && !(m_isPlaying && m_isPlaying())) {
        auto& reg = scene->GetRegistry();
        for (const auto& [entity, pose] : m_restore) {
            if (!reg.valid(entity) || !reg.all_of<TransformComponent>(entity)) continue;
            auto& t = reg.get<TransformComponent>(entity);
            t.position = pose.position;
            t.rotation = pose.rotation;
            t.scale = pose.scale;
        }
    }
    m_restore.clear();
    m_restoreScene = nullptr;
}

void TimelinePanel::Edit(const char* label)
{
    EditorContext* ctx = Context();
    if (!ctx) return;
    EditorUndoManager::PushSnapshot(ctx, label);
    ctx->MarkDirty();
}

void TimelinePanel::AddTrack(TimelineTrackType type)
{
    Scene* scene = ActiveScene();
    if (!scene || !CurrentTimeline()) return;
    std::string target;
    if (scene->GetRegistry().valid(m_selected) && m_selected != m_owner) target = EntityName(*scene, m_selected);
    Edit("Add timeline track");
    TimelineComponent* timeline = CurrentTimeline();
    TimelineTrack track;
    track.type = type;
    track.target = target;
    timeline->tracks.push_back(std::move(track));
    m_track = static_cast<int>(timeline->tracks.size()) - 1;
    m_key = -1;
    AddKey(false);
}

void TimelinePanel::AddKey(bool undoStep)
{
    Scene* scene = ActiveScene();
    TimelineComponent* timeline = CurrentTimeline();
    if (!scene || !timeline || m_track < 0 || m_track >= static_cast<int>(timeline->tracks.size())) return;
    if (undoStep) Edit("Add timeline key");
    timeline = CurrentTimeline();
    TimelineTrack& track = timeline->tracks[m_track];
    auto& reg = scene->GetRegistry();
    const entt::entity target = TargetOf(m_track);
    TimelineKey key;
    key.time = m_time;
    switch (track.type) {
    case TimelineTrackType::Transform:
        if (target != entt::null && reg.all_of<TransformComponent>(target)) {
            const auto& t = reg.get<TransformComponent>(target);
            key.position = t.position;
            key.rotation = t.rotation;
            key.scale = t.scale;
            m_restore.erase(target);
        }
        break;
    case TimelineTrackType::Animation:
        key.value = 0.2f;
        if (target != entt::null && reg.all_of<CharacterComponent>(target)) {
            const auto& character = reg.get<CharacterComponent>(target);
            if (!character.clips.empty()) {
                key.text = character.clips.front().name.empty() ? character.clips.front().id : character.clips.front().name;
            }
        }
        break;
    case TimelineTrackType::Event:
        key.text = "OnTimelineEvent";
        break;
    case TimelineTrackType::Effect:
        key.action = TimelineEffectAction::Play;
        break;
    }
    // Replace a key already at this time rather than stacking two.
    auto same = std::find_if(track.keys.begin(), track.keys.end(),
                             [&](const TimelineKey& k) { return std::abs(k.time - key.time) < 0.005f; });
    if (same != track.keys.end()) {
        *same = key;
    } else {
        track.keys.push_back(key);
        Timeline::SortKeys(track);
    }
    for (int i = 0; i < static_cast<int>(track.keys.size()); ++i) {
        if (std::abs(track.keys[i].time - key.time) < 0.005f) m_key = i;
    }
    Refresh();
}

void TimelinePanel::DeleteSelection()
{
    TimelineComponent* timeline = CurrentTimeline();
    if (!timeline || m_track < 0 || m_track >= static_cast<int>(timeline->tracks.size())) return;
    if (m_key >= 0) {
        Edit("Delete timeline key");
        auto& keys = CurrentTimeline()->tracks[m_track].keys;
        if (m_key < static_cast<int>(keys.size())) keys.erase(keys.begin() + m_key);
        m_key = -1;
    } else {
        Edit("Delete timeline track");
        auto& tracks = CurrentTimeline()->tracks;
        tracks.erase(tracks.begin() + m_track);
        m_track = -1;
    }
    Refresh();
    Preview();
}

void TimelinePanel::ShowTrackMenu(int track, const QPoint& globalPos)
{
    TimelineComponent* timeline = CurrentTimeline();
    Scene* scene = ActiveScene();
    if (!timeline || !scene || (m_isPlaying && m_isPlaying())) return;
    QMenu menu(this);
    const bool muted = timeline->tracks[track].muted;
    menu.addAction(muted ? tr("Unmute") : tr("Mute"), this, [this, track, muted]() {
        Edit("Mute timeline track");
        CurrentTimeline()->tracks[track].muted = !muted;
        Refresh();
    });
    if (scene->GetRegistry().valid(m_selected)) {
        const std::string name = m_selected == m_owner ? std::string() : EntityName(*scene, m_selected);
        const QString label = name.empty() ? tr("Target This Timeline's Entity")
                                           : tr("Target \"%1\"").arg(QString::fromStdString(name));
        menu.addAction(label, this, [this, track, name]() {
            Edit("Retarget timeline track");
            CurrentTimeline()->tracks[track].target = name;
            Refresh();
        });
    }
    menu.addSeparator();
    menu.addAction(tr("Remove Track"), this, [this, track]() {
        m_track = track;
        m_key = -1;
        DeleteSelection();
    });
    menu.exec(globalPos);
}

void TimelinePanel::Tick()
{
    if (!isVisible()) {
        m_clock.restart();
        return;
    }
    TimelineComponent* timeline = CurrentTimeline();
    const float dt = std::min(0.1f, m_clock.restart() / 1000.0f);
    if (m_isPlaying && m_isPlaying()) {
        // Play changed the scene: show its timeline's time, and drop the preview without writing into Play.
        if (!m_restore.empty()) {
            m_restore.clear();
            m_restoreScene = nullptr;
        }
        m_playingPreview = false;
        if (timeline && std::abs(timeline->time - m_time) > 1e-4f) {
            m_time = timeline->time;
            m_view->update();
        }
        if (m_play->isEnabled()) Refresh();
        return;
    }
    if (!m_play->isEnabled() && timeline) Refresh(); // Play just stopped
    if (!m_playingPreview || !timeline) return;
    float time = m_time + dt * timeline->speed;
    if (time >= timeline->duration) {
        if (timeline->loop && timeline->duration > 0.0f) {
            time = std::fmod(time, timeline->duration);
        } else {
            time = timeline->duration;
            m_play->setChecked(false);
        }
    }
    SetTime(time);
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
