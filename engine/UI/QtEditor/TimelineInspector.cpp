#if HEPHAESTUS_EDITOR_QT_UI

#include "TimelineInspector.h"

#include "PropertyEditors.h"
#include "../../Animation/Timeline.h"

#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace Hephaestus {
namespace QtEditor {

TimelineInspector::TimelineInspector(EditorContext* ctx, entt::entity entity, QWidget* parent)
    : ComponentInspector(tr("Timeline"), ctx, entity, parent)
{
    SetTypeName("Timeline");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 10, 6, 6);
    m_duration = new NumericPropertyEditor(tr("Length"), this);
    m_duration->setRange(0.01, 3600.0);
    m_duration->setDecimals(2);
    m_duration->setSingleStep(0.5);
    m_duration->setSuffix(tr(" s"));
    m_speed = new NumericPropertyEditor(tr("Speed"), this);
    m_speed->setRange(0.0, 100.0);
    m_speed->setDecimals(2);
    m_speed->setSingleStep(0.1);
    m_loop = new BoolPropertyEditor(tr("Loop"), this);
    m_playOnStart = new BoolPropertyEditor(tr("Play On Start"), this);
    m_startTrigger = new StringPropertyEditor(tr("Play When Entered"), this);
    m_startTrigger->setToolTip(tr("The name of an object with a trigger collider: the timeline plays the first time something enters it"));
    m_blockInput = new BoolPropertyEditor(tr("Players Watch"), this);
    m_blockInput->setToolTip(tr("A cinematic: gameplay input is ignored while it plays"));
    m_skippable = new BoolPropertyEditor(tr("Players Can Skip"), this);
    m_skippable->setToolTip(tr("Escape, Enter, Space or a gamepad's Start or A skip it; it ends as it would at the end"));
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    auto* sequencer = new QPushButton(tr("Open in Sequencer"), this);
    sequencer->setToolTip(tr("Animate with the Sequencer: any property of any object, curves, layers and Quick Animate"));
    auto* open = new QPushButton(tr("Open in Timeline"), this);
    open->setToolTip(tr("Edit the tracks made with the old Timeline panel (the Sequencer can take them over)"));
    m_openTimeline = open;
    for (QWidget* widget : std::initializer_list<QWidget*>{ m_duration, m_speed, m_loop, m_playOnStart, m_startTrigger, m_blockInput, m_skippable, m_summary, sequencer, open }) {
        layout->addWidget(widget);
    }

    connect(m_duration, &NumericPropertyEditor::valueEdited, this, [this](double v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.duration = static_cast<float>(v); });
        EndEdit();
    });
    connect(m_speed, &NumericPropertyEditor::valueEdited, this, [this](double v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.speed = static_cast<float>(v); });
        EndEdit();
    });
    connect(m_loop, &BoolPropertyEditor::valueEdited, this, [this](bool v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.loop = v; });
        EndEdit();
    });
    connect(m_playOnStart, &BoolPropertyEditor::valueEdited, this, [this](bool v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.playOnStart = v; });
        EndEdit();
    });
    connect(m_startTrigger, &StringPropertyEditor::valueEdited, this, [this](const QString& v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.startTrigger = v.trimmed().toStdString(); });
        EndEdit();
    });
    connect(m_blockInput, &BoolPropertyEditor::valueEdited, this, [this](bool v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.blockInput = v; });
        EndEdit();
    });
    connect(m_skippable, &BoolPropertyEditor::valueEdited, this, [this](bool v) {
        BeginEdit("Edit timeline");
        ForEachTarget<TimelineComponent>([&](TimelineComponent& t, entt::entity) { t.skippable = v; });
        EndEdit();
    });
    connect(open, &QPushButton::clicked, this, &TimelineInspector::openTimelineRequested);
    connect(sequencer, &QPushButton::clicked, this, &TimelineInspector::openSequencerRequested);
    Refresh();
}

void TimelineInspector::Refresh()
{
    const TimelineComponent* first = nullptr;
    VisitTargets<TimelineComponent>([&](TimelineComponent& t, entt::entity) {
        if (!first) first = &t;
    });
    if (!first) return;
    m_updating = true;
    m_duration->setValue(first->duration);
    m_speed->setValue(first->speed);
    m_loop->setValue(first->loop);
    m_playOnStart->setValue(first->playOnStart);
    m_startTrigger->setValue(QString::fromStdString(first->startTrigger), false);
    m_blockInput->setValue(first->blockInput);
    m_skippable->setValue(first->skippable);
    size_t keys = 0;
    for (const TimelineTrack& track : first->tracks) keys += track.keys.size();
    QStringList lines;
    lines << tr("%n Sequencer track(s)", nullptr, static_cast<int>(first->sequence.tracks.size()));
    if (!first->animationPath.empty()) lines << tr("Plays %1").arg(QString::fromStdString(first->animationPath));
    if (!first->tracks.empty()) {
        lines << tr("%n old Timeline track(s), ", nullptr, static_cast<int>(first->tracks.size())) + tr("%n key(s)", nullptr, static_cast<int>(keys));
    }
    m_summary->setText(lines.join(QLatin1Char('\n')));
    if (m_openTimeline) m_openTimeline->setVisible(!first->tracks.empty());
    m_updating = false;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
