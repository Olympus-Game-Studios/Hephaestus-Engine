/**
 * @file CameraInspector.cpp
 * @brief Implementation of the CameraComponent inspector.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "CameraInspector.h"
#include "EditorUndoCommand.h"
#include "PropertyEditors.h"

#include "../../Core/EditorContext.h"
#include "../../Scene/Scene.h"
#include "../../Scene/Components.h"

#include "KeyDiamond.h"
#include <QFormLayout>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace Hephaestus {
namespace QtEditor {

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

CameraInspector::CameraInspector(EditorContext* ctx, entt::entity entity, QWidget* parent)
    : ComponentInspector(tr("Camera"), ctx, entity, parent)
{
    buildUI();
    connectSignals();
    Refresh();
}

// ---------------------------------------------------------------------------
// Build UI
// ---------------------------------------------------------------------------

void CameraInspector::buildUI()
{
    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(6, 10, 6, 6);
    mainLayout->setSpacing(4);

    auto* form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

    // Projection
    m_projCombo = new QComboBox();
    m_projCombo->addItem(tr("Perspective"),  static_cast<int>(CameraProjection::Perspective));
    m_projCombo->addItem(tr("Orthographic"), static_cast<int>(CameraProjection::Orthographic));
    form->addRow(tr("Projection:"), m_projCombo);

    // FOV
    m_fovSpin = new QDoubleSpinBox();
    ConfigureMixedSpin(m_fovSpin, 1.0, 179.0, 1.0, 1);
    m_fovSpin->setSuffix("°");
    {
        auto* row = new QWidget();
        auto* box = new QHBoxLayout(row);
        box->setContentsMargins(0, 0, 0, 0);
        box->addWidget(m_fovSpin, 1);
        AttachKeyDiamond(row, [this]() { return GetEntity(); }, "Camera.fov");
        form->addRow(tr("FOV:"), row);
    }

    m_viewModelFovSpin = new QDoubleSpinBox();
    ConfigureMixedSpin(m_viewModelFovSpin, 0.0, 179.0, 1.0, 1);
    m_viewModelFovSpin->setSuffix("°");
    m_viewModelFovSpin->setToolTip(tr("Field of view for first-person view model meshes. 0 uses FOV."));
    form->addRow(tr("View Model FOV:"), m_viewModelFovSpin);

    m_nearSpin = new QDoubleSpinBox();
    ConfigureMixedSpin(m_nearSpin, 0.001, 10000.0, 0.1, 3);
    form->addRow(tr("Near Plane:"), m_nearSpin);

    m_farSpin = new QDoubleSpinBox();
    ConfigureMixedSpin(m_farSpin, 0.1, 100000.0, 10.0, 1);
    form->addRow(tr("Far Plane:"), m_farSpin);

    // Active
    m_activeCheck = new QCheckBox(tr("Active"));
    form->addRow(QString(), m_activeCheck);

    // Show Editor Mesh
    m_showMeshCheck = new QCheckBox(tr("Show Editor Mesh"));
    form->addRow(QString(), m_showMeshCheck);

    mainLayout->addLayout(form);
    buildLens(mainLayout);

    // Remove
    m_removeBtn = new QPushButton(tr("Remove Camera"));
    m_removeBtn->setStyleSheet("color: #cc3333;");
    mainLayout->addWidget(m_removeBtn);
}

void CameraInspector::buildLens(QVBoxLayout* layout)
{
    auto subject = [this]() { return GetEntity(); };
    m_physical = new BoolPropertyEditor(tr("Physical Lens"), this);
    m_physical->setToolTip(tr("Set the view by focal length and sensor size, as a real camera; FOV then follows."));
    AttachKeyDiamond(m_physical, subject, "Camera.physical");
    layout->addWidget(m_physical);
    m_lens = new QWidget(this);
    auto* lens = new QVBoxLayout(m_lens);
    lens->setContentsMargins(12, 0, 0, 0);
    m_focal = new NumericPropertyEditor(tr("Focal Length"), m_lens);
    m_focal->setRange(1.0, 2000.0);
    m_focal->setSuffix(tr(" mm"));
    m_focal->setSingleStep(1.0);
    AttachKeyDiamond(m_focal, subject, "Camera.focalLengthMm");
    m_focalPreset = new QComboBox(m_focal);
    m_focalPreset->addItem(tr("Lens"), 0.0);
    for (double mm : {14.0, 18.0, 24.0, 35.0, 50.0, 85.0, 135.0, 200.0}) m_focalPreset->addItem(tr("%1 mm").arg(mm), mm);
    m_focal->layout()->addWidget(m_focalPreset);
    m_sensor = new QComboBox(m_lens);
    struct Sensor { const char* name; double w, h; };
    for (const Sensor& s : {Sensor{"Full frame (36 x 24)", 36.0, 24.0}, Sensor{"Super 35 (24.89 x 18.66)", 24.89, 18.66},
                            Sensor{"APS-C (23.6 x 15.6)", 23.6, 15.6}, Sensor{"Micro Four Thirds (17.3 x 13)", 17.3, 13.0},
                            Sensor{"IMAX 70 mm (70.41 x 52.63)", 70.41, 52.63}}) {
        m_sensor->addItem(tr(s.name), QSizeF(s.w, s.h));
    }
    auto* sensorRow = new QWidget(m_lens);
    auto* sensorBox = new QHBoxLayout(sensorRow);
    sensorBox->setContentsMargins(0, 0, 0, 0);
    sensorBox->addWidget(new QLabel(tr("Sensor"), sensorRow));
    sensorBox->addWidget(m_sensor, 1);
    m_aperture = new NumericPropertyEditor(tr("Aperture  f/"), m_lens);
    m_aperture->setRange(0.5, 64.0);
    m_aperture->setSingleStep(0.1);
    m_focus = new NumericPropertyEditor(tr("Focus Distance"), m_lens);
    m_focus->setRange(0.01, 100000.0);
    m_focus->setSuffix(tr(" m"));
    m_shutter = new NumericPropertyEditor(tr("Shutter Angle"), m_lens);
    m_shutter->setRange(0.0, 360.0);
    m_shutter->setSuffix(QStringLiteral("°"));
    AttachKeyDiamond(m_aperture, subject, "Camera.aperture");
    AttachKeyDiamond(m_focus, subject, "Camera.focusDistance");
    AttachKeyDiamond(m_shutter, subject, "Camera.shutterAngle");
    m_dof = new BoolPropertyEditor(tr("Depth of Field"), m_lens);
    m_dof->setToolTip(tr("Blur what is nearer or further than the focus distance, by the aperture (in Play and games)"));
    m_motionBlur = new BoolPropertyEditor(tr("Motion Blur"), m_lens);
    m_motionBlur->setToolTip(tr("Blur by movement while the shutter is open (in Play and games)"));
    AttachKeyDiamond(m_dof, subject, "Camera.depthOfField");
    AttachKeyDiamond(m_motionBlur, subject, "Camera.motionBlur");
    for (QWidget* w : {static_cast<QWidget*>(m_focal), sensorRow, static_cast<QWidget*>(m_aperture), static_cast<QWidget*>(m_focus),
                       static_cast<QWidget*>(m_shutter), static_cast<QWidget*>(m_dof), static_cast<QWidget*>(m_motionBlur)}) {
        lens->addWidget(w);
    }
    layout->addWidget(m_lens);

    auto apply = [this](const char* label, const std::function<void(CameraComponent&)>& fn) {
        if (m_updating) return;
        BeginEdit(label);
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) { fn(cam); });
    };
    connect(m_physical, &BoolPropertyEditor::valueEdited, this, [this, apply](bool on) {
        apply("Physical lens", [on](CameraComponent& c) { c.physical = on; });
        EndEdit();
        Refresh();
    });
    connect(m_focal, &NumericPropertyEditor::valueEdited, this, [apply](double v) {
        apply("Focal length", [v](CameraComponent& c) { c.focalLengthMm = static_cast<float>(v); });
    });
    connect(m_focalPreset, qOverload<int>(&QComboBox::activated), this, [this, apply](int index) {
        const double mm = m_focalPreset->itemData(index).toDouble();
        if (mm <= 0.0) return;
        apply("Focal length", [mm](CameraComponent& c) { c.focalLengthMm = static_cast<float>(mm); });
        EndEdit();
        Refresh();
    });
    connect(m_sensor, qOverload<int>(&QComboBox::activated), this, [this, apply](int index) {
        const QSizeF size = m_sensor->itemData(index).toSizeF();
        apply("Sensor", [size](CameraComponent& c) {
            c.sensorWidthMm = static_cast<float>(size.width());
            c.sensorHeightMm = static_cast<float>(size.height());
        });
        EndEdit();
        Refresh();
    });
    connect(m_aperture, &NumericPropertyEditor::valueEdited, this, [apply](double v) {
        apply("Aperture", [v](CameraComponent& c) { c.aperture = static_cast<float>(v); });
    });
    connect(m_focus, &NumericPropertyEditor::valueEdited, this, [apply](double v) {
        apply("Focus distance", [v](CameraComponent& c) { c.focusDistance = static_cast<float>(v); });
    });
    connect(m_shutter, &NumericPropertyEditor::valueEdited, this, [apply](double v) {
        apply("Shutter angle", [v](CameraComponent& c) { c.shutterAngle = static_cast<float>(v); });
    });
    connect(m_dof, &BoolPropertyEditor::valueEdited, this, [this, apply](bool on) {
        apply("Depth of field", [on](CameraComponent& c) { c.depthOfField = on; });
        EndEdit();
    });
    connect(m_motionBlur, &BoolPropertyEditor::valueEdited, this, [this, apply](bool on) {
        apply("Motion blur", [on](CameraComponent& c) { c.motionBlur = on; });
        EndEdit();
    });
    for (NumericPropertyEditor* e : {m_focal, m_aperture, m_focus, m_shutter}) {
        connect(e, &NumericPropertyEditor::editingFinished, this, [this]() {
            EndEdit();
            Refresh();
        });
    }
}

// ---------------------------------------------------------------------------
// Connect signals
// ---------------------------------------------------------------------------

void CameraInspector::connectSignals()
{
    connect(m_projCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyToComponent();
        EndEdit();
    });
    connect(m_fovSpin,   QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { applyToComponent(); });
    connect(m_fovSpin,   &QDoubleSpinBox::editingFinished, this, [this]() { EndEdit(); });
    connect(m_viewModelFovSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { applyToComponent(); });
    connect(m_viewModelFovSpin, &QDoubleSpinBox::editingFinished, this, [this]() { EndEdit(); });
    connect(m_nearSpin,  QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { applyToComponent(); });
    connect(m_nearSpin,  &QDoubleSpinBox::editingFinished, this, [this]() { EndEdit(); });
    connect(m_farSpin,   QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { applyToComponent(); });
    connect(m_farSpin,   &QDoubleSpinBox::editingFinished, this, [this]() { EndEdit(); });
    connect(m_activeCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_showMeshCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });

    connect(m_removeBtn, &QPushButton::clicked, this, [this]() {
        if (!m_ctx || !m_ctx->HasActiveScene()) return;
        auto& reg = m_ctx->GetActiveScene()->GetRegistry();
        if (!reg.valid(m_entity)) return;

        EditorUndoManager::PushSnapshot(m_ctx, "Remove Camera");
        ForEachTarget<CameraComponent>([&](CameraComponent&, entt::entity entity) {
            auto& reg = m_ctx->GetActiveScene()->GetRegistry();
            if (reg.all_of<CameraComponent>(entity)) {
                reg.remove<CameraComponent>(entity);
            }
        });
        emit componentRemoved(m_entity, "Camera");
    });
}

// ---------------------------------------------------------------------------
// Refresh
// ---------------------------------------------------------------------------

void CameraInspector::Refresh()
{
    EndEdit();
    MixedScalar fov, viewModelFov, nearPlane, farPlane;
    MixedBool active, showMesh;
    int firstProj = -1;
    bool mixedProj = false;
    VisitTargets<CameraComponent>([&](const CameraComponent& cam, entt::entity) {
        AccumulateScalar(fov, cam.fov);
        AccumulateScalar(viewModelFov, cam.viewModelFov);
        AccumulateScalar(nearPlane, cam.nearPlane);
        AccumulateScalar(farPlane, cam.farPlane);
        AccumulateBool(active, cam.isActive);
        AccumulateBool(showMesh, cam.showEditorMesh);
        const int proj = static_cast<int>(cam.projection);
        if (firstProj < 0) firstProj = proj;
        else if (firstProj != proj) mixedProj = true;
    });
    if (!fov.present) return;

    m_updating = true;
    blockAllSignals(true);
    SetComboFromMixed(m_projCombo, mixedProj, firstProj);
    SetSpinFromMixed(m_fovSpin, fov);
    SetSpinFromMixed(m_viewModelFovSpin, viewModelFov);
    SetSpinFromMixed(m_nearSpin, nearPlane);
    SetSpinFromMixed(m_farSpin, farPlane);
    SetCheckFromMixed(m_activeCheck, active);
    SetCheckFromMixed(m_showMeshCheck, showMesh);
    blockAllSignals(false);
    // The lens shows the first camera's values.
    if (m_ctx && m_ctx->HasActiveScene() && m_ctx->GetActiveScene()->GetRegistry().all_of<CameraComponent>(m_entity)) {
        const CameraComponent& cam = m_ctx->GetActiveScene()->GetRegistry().get<CameraComponent>(m_entity);
        const QSignalBlocker b1(m_physical), b2(m_focal), b3(m_aperture), b4(m_focus), b5(m_shutter), b6(m_sensor), b7(m_focalPreset);
        m_physical->setValue(cam.physical);
        m_lens->setVisible(cam.physical);
        m_fovSpin->setEnabled(!cam.physical);
        if (cam.physical) {
            const QSignalBlocker b8(m_fovSpin);
            m_fovSpin->setValue(cam.EffectiveFov());
            m_fovSpin->setToolTip(tr("Set by the physical lens (focal length and sensor)."));
        }
        m_focal->setValue(cam.focalLengthMm);
        m_aperture->setValue(cam.aperture);
        m_focus->setValue(cam.focusDistance);
        m_shutter->setValue(cam.shutterAngle);
        {
            const QSignalBlocker b9(m_dof), b10(m_motionBlur);
            m_dof->setValue(cam.depthOfField);
            m_motionBlur->setValue(cam.motionBlur);
        }
        m_focalPreset->setCurrentIndex(std::max(0, m_focalPreset->findData(static_cast<double>(cam.focalLengthMm))));
        int sensor = -1;
        for (int i = 0; i < m_sensor->count(); ++i) {
            const QSizeF s = m_sensor->itemData(i).toSizeF();
            if (std::abs(s.width() - cam.sensorWidthMm) < 0.01 && std::abs(s.height() - cam.sensorHeightMm) < 0.01) sensor = i;
        }
        if (sensor < 0) {
            m_sensor->addItem(tr("Custom (%1 x %2)").arg(cam.sensorWidthMm).arg(cam.sensorHeightMm),
                              QSizeF(cam.sensorWidthMm, cam.sensorHeightMm));
            sensor = m_sensor->count() - 1;
        }
        m_sensor->setCurrentIndex(sensor);
    }
    m_updating = false;
}

// ---------------------------------------------------------------------------
// Apply
// ---------------------------------------------------------------------------

void CameraInspector::applyToComponent()
{
    if (m_updating || !m_ctx || !m_ctx->HasActiveScene()) return;
    BeginEdit("Edit Camera");
    int proj = 0;
    if (TryReadCombo(m_projCombo, proj)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.projection = static_cast<CameraProjection>(proj);
        });
    }
    double fov = 0.0, viewModelFov = 0.0, nearV = 0.0, farV = 0.0;
    if (TryReadSpin(m_viewModelFovSpin, viewModelFov)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.viewModelFov = static_cast<float>(viewModelFov);
        });
    }
    if (TryReadSpin(m_fovSpin, fov)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.fov = static_cast<float>(fov);
        });
    }
    if (TryReadSpin(m_nearSpin, nearV)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.nearPlane = static_cast<float>(nearV);
        });
    }
    if (TryReadSpin(m_farSpin, farV)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.farPlane = static_cast<float>(farV);
        });
    }
    bool active = false, showMesh = false;
    if (TryReadCheck(m_activeCheck, active)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.isActive = active;
        });
    }
    if (TryReadCheck(m_showMeshCheck, showMesh)) {
        ForEachTarget<CameraComponent>([&](CameraComponent& cam, entt::entity) {
            cam.showEditorMesh = showMesh;
        });
    }
}

// ---------------------------------------------------------------------------
// Signal blocking
// ---------------------------------------------------------------------------

void CameraInspector::blockAllSignals(bool block)
{
    m_projCombo->blockSignals(block);
    m_fovSpin->blockSignals(block);
    m_viewModelFovSpin->blockSignals(block);
    m_nearSpin->blockSignals(block);
    m_farSpin->blockSignals(block);
    m_activeCheck->blockSignals(block);
    m_showMeshCheck->blockSignals(block);
}

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI
