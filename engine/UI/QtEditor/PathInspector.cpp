#if HEPHAESTUS_EDITOR_QT_UI

#include "PathInspector.h"

#include "PropertyEditors.h"

#include "../../Animation/MotionPaths.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/Components.h"
#include "../../Scene/Scene.h"

#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace Hephaestus {
namespace QtEditor {

PathInspector::PathInspector(EditorContext* ctx, entt::entity entity, QWidget* parent)
    : ComponentInspector(tr("Path"), ctx, entity, parent)
{
    SetTypeName("Path");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 10, 6, 6);
    m_closed = new BoolPropertyEditor(tr("Closed Loop"), this);
    m_closed->setToolTip(tr("Join the last point back to the first"));
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    auto* add = new QPushButton(tr("Add Point"), this);
    add->setToolTip(tr("A new point after the last one; move it with the gizmo. Points are this object's children, in order."));
    layout->addWidget(m_closed);
    layout->addWidget(m_summary);
    layout->addWidget(add);

    connect(m_closed, &BoolPropertyEditor::valueEdited, this, [this](bool v) {
        BeginEdit("Edit path");
        ForEachTarget<PathComponent>([&](PathComponent& p, entt::entity) { p.closed = v; });
        EndEdit();
    });
    connect(add, &QPushButton::clicked, this, [this]() {
        if (!m_ctx || !m_ctx->HasActiveScene()) return;
        Scene* scene = m_ctx->GetActiveScene();
        Entity path(GetEntity(), scene);
        if (!path) return;
        std::vector<Entity> points = scene->GetChildren(path);
        // After the last point, carrying on the way the last two go (or 5 m along +X for the first ones).
        Vec3 position(5.0f * static_cast<float>(points.size()), 0.0f, 0.0f);
        if (points.size() >= 2) {
            const Vec3 a = points[points.size() - 2].GetComponent<TransformComponent>().position;
            const Vec3 b = points.back().GetComponent<TransformComponent>().position;
            position = vadd(b, vsub(b, a));
        }
        BeginEdit("Add path point");
        Entity point = scene->CreateEntity("Point " + std::to_string(points.size() + 1));
        scene->SetParent(point, path, false);
        point.GetComponent<TransformComponent>().position = position;
        EndEdit();
        m_ctx->MarkDirty();
        Refresh();
        emit pointsChanged();
    });
    Refresh();
}

void PathInspector::Refresh()
{
    if (!m_ctx || !m_ctx->HasActiveScene()) return;
    Scene* scene = m_ctx->GetActiveScene();
    Entity path(GetEntity(), scene);
    if (!path || !path.HasComponent<PathComponent>()) return;
    m_updating = true;
    m_closed->setValue(path.GetComponent<PathComponent>().closed);
    SplinePath spline;
    const size_t points = scene->GetChildren(path).size();
    if (BuildPathFromEntity(*scene, path, spline)) {
        m_summary->setText(tr("%n point(s), %1 m long. Objects follow it with a Motion track in the Sequencer.", nullptr, static_cast<int>(points))
                               .arg(spline.Length(), 0, 'f', 1));
    } else {
        m_summary->setText(tr("Add at least two points (children of this object) to make a path."));
    }
    m_updating = false;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
