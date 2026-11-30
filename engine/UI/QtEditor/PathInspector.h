#pragma once

#if HEPHAESTUS_EDITOR_QT_UI

#include "ComponentInspector.h"

class QLabel;

namespace Hephaestus {
namespace QtEditor {

class BoolPropertyEditor;

/// Path: a curve objects can follow (a Sequencer Motion track). Its points are the object's children, moved with
/// the gizmo; Add Point puts a new one after the last.
class PathInspector : public ComponentInspector
{
    Q_OBJECT
public:
    explicit PathInspector(EditorContext* ctx, entt::entity entity, QWidget* parent = nullptr);
    void Refresh() override;

signals:
    void pointsChanged(); ///< the hierarchy changed (a point was added)

private:
    BoolPropertyEditor* m_closed = nullptr;
    QLabel* m_summary = nullptr;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
