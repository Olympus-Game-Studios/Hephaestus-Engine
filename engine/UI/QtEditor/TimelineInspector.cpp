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
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    auto* open = new QPushButton(tr("Open in Timeline"), this);
    open->setToolTip(tr("Edit this timeline's tracks and keys in the Timeline panel"));
    for (QWidget* widget : std::initializer_list<QWidget*>{ m_duration, m_speed, m_loop, m_playOnStart, m_summary, open }) {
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
    connect(open, &QPushButton::clicked, this, &TimelineInspector::openTimelineRequested);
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
    size_t keys = 0;
    for (const TimelineTrack& track : first->tracks) keys += track.keys.size();
    m_summary->setText(tr("%n track(s), ", nullptr, static_cast<int>(first->tracks.size())) +
                       tr("%n key(s)", nullptr, static_cast<int>(keys)));
    m_updating = false;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
