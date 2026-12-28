#pragma once

/**
 * @file MaterialInspector.h
 * @brief Inspector card for an object's own Material values (colour, glow, surface), each with a key diamond so
 *        they can be animated. Objects drawn with a .hematerial asset take their look from it instead.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "ComponentInspector.h"
#include "PropertyEditors.h"

namespace Hephaestus {
namespace QtEditor {

class MaterialInspector : public ComponentInspector
{
    Q_OBJECT
public:
    MaterialInspector(EditorContext* ctx, entt::entity entity, QWidget* parent = nullptr);
    void Refresh() override;

private:
    ColorPropertyEditor* m_albedo = nullptr;
    ColorPropertyEditor* m_emissive = nullptr;
    NumericPropertyEditor* m_emissiveStrength = nullptr;
    NumericPropertyEditor* m_emissiveLight = nullptr;
    NumericPropertyEditor* m_metallic = nullptr;
    NumericPropertyEditor* m_roughness = nullptr;
    NumericPropertyEditor* m_opacity = nullptr;
    QWidget* m_advanced = nullptr;
    NumericPropertyEditor* m_ao = nullptr;
    NumericPropertyEditor* m_specular = nullptr;
    NumericPropertyEditor* m_reflection = nullptr;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
