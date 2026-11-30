#pragma once

#if HEPHAESTUS_EDITOR_QT_UI

#include "ComponentInspector.h"

#include <QPushButton>

class QLabel;

namespace Hephaestus {
namespace QtEditor {

class BoolPropertyEditor;
class NumericPropertyEditor;
class StringPropertyEditor;

// Timeline: its length, speed, loop and play-on-start settings, and a button that opens it in the Timeline panel,
// where its tracks and keys are edited.
class TimelineInspector : public ComponentInspector
{
    Q_OBJECT
public:
    explicit TimelineInspector(EditorContext* ctx, entt::entity entity, QWidget* parent = nullptr);
    void Refresh() override;

signals:
    void openTimelineRequested();
    void openSequencerRequested();

private:
    NumericPropertyEditor* m_duration = nullptr;
    NumericPropertyEditor* m_speed = nullptr;
    BoolPropertyEditor* m_loop = nullptr;
    BoolPropertyEditor* m_playOnStart = nullptr;
    BoolPropertyEditor* m_blockInput = nullptr;
    BoolPropertyEditor* m_skippable = nullptr;
    StringPropertyEditor* m_startTrigger = nullptr;
    QLabel* m_summary = nullptr;
    QPushButton* m_openTimeline = nullptr;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
