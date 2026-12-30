#pragma once

/**
 * @file CameraInspector.h
 * @brief Inspector widget for CameraComponent.
 *
 * Shows FOV, near/far plane, projection mode, active flag, and
 * editor mesh visibility toggle.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "ComponentInspector.h"
#include "PropertyEditors.h"

#include <QVBoxLayout>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QPushButton>

namespace Hephaestus {
namespace QtEditor {

class CameraInspector : public ComponentInspector
{
    Q_OBJECT

public:
    explicit CameraInspector(EditorContext* ctx, entt::entity entity, QWidget* parent = nullptr);
    ~CameraInspector() override = default;

    void Refresh() override;

private:
    void buildUI();
    void connectSignals();
    void applyToComponent();
    void blockAllSignals(bool block);

    // Widgets
    QComboBox*      m_projCombo      = nullptr;
    QDoubleSpinBox* m_fovSpin        = nullptr;
    QDoubleSpinBox* m_viewModelFovSpin = nullptr;
    QDoubleSpinBox* m_nearSpin       = nullptr;
    QDoubleSpinBox* m_farSpin        = nullptr;
    QCheckBox*      m_activeCheck    = nullptr;
    QCheckBox*      m_showMeshCheck  = nullptr;
    QPushButton*    m_removeBtn      = nullptr;
    // Physical lens: focal length and sensor set the field of view; aperture, focus and shutter for depth of
    // field and motion blur.
    void buildLens(QVBoxLayout* layout);
    BoolPropertyEditor*    m_physical = nullptr;
    BoolPropertyEditor*    m_dof = nullptr;
    BoolPropertyEditor*    m_motionBlur = nullptr;
    QWidget*               m_lens = nullptr;
    NumericPropertyEditor* m_focal = nullptr;
    QComboBox*             m_focalPreset = nullptr;
    QComboBox*             m_sensor = nullptr;
    NumericPropertyEditor* m_aperture = nullptr;
    NumericPropertyEditor* m_focus = nullptr;
    NumericPropertyEditor* m_shutter = nullptr;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI
