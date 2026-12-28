#if HEPHAESTUS_EDITOR_QT_UI

#include "MaterialInspector.h"

#include "KeyDiamond.h"

#include "../../Scene/Components.h"
#include "../../Scene/Scene.h"
#include "../../Core/EditorContext.h"

#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

namespace Hephaestus {
namespace QtEditor {

MaterialInspector::MaterialInspector(EditorContext* ctx, entt::entity entity, QWidget* parent)
    : ComponentInspector(tr("Material"), ctx, entity, parent)
{
    SetTypeName("Material");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 10, 6, 6);
    layout->setSpacing(6);
    auto subject = [this]() { return GetEntity(); };

    m_albedo = new ColorPropertyEditor(tr("Base Colour"), this);
    m_emissive = new ColorPropertyEditor(tr("Glow Colour"), this);
    m_emissiveStrength = new NumericPropertyEditor(tr("Glow Strength"), this);
    m_emissiveStrength->setRange(0.0, 1000.0);
    m_emissiveStrength->setSingleStep(0.1);
    m_emissiveLight = new NumericPropertyEditor(tr("Lights Surroundings"), this);
    m_emissiveLight->setRange(0.0, 100.0);
    m_emissiveLight->setSingleStep(0.1);
    m_emissiveLight->setToolTip(tr("How much the glow lights nearby surfaces: 0 only glows, 1 lights about as bright as "
                                   "it looks. The light is placed at each object using this material and reaches about "
                                   "four times its size."));
    m_metallic = new NumericPropertyEditor(tr("Metallic"), this);
    m_roughness = new NumericPropertyEditor(tr("Roughness"), this);
    m_opacity = new NumericPropertyEditor(tr("Opacity"), this);
    for (NumericPropertyEditor* e : {m_metallic, m_roughness, m_opacity}) {
        e->setRange(0.0, 1.0);
        e->setSingleStep(0.05);
        e->setSliderEnabled(true);
    }
    struct Row { QWidget* editor; const char* property; };
    for (const Row& row : {Row{m_albedo, "Material.albedo"}, Row{m_emissive, "Material.emissive"},
                           Row{m_emissiveStrength, "Material.emissiveStrength"}, Row{m_emissiveLight, "Material.emissiveLight"},
                           Row{m_metallic, "Material.metallic"},
                           Row{m_roughness, "Material.roughness"}, Row{m_opacity, "Material.opacity"}}) {
        AttachKeyDiamond(row.editor, subject, row.property);
        layout->addWidget(row.editor);
    }

    // Advanced settings fold away until asked for.
    auto* more = new QToolButton(this);
    more->setText(tr("Advanced"));
    more->setCheckable(true);
    more->setArrowType(Qt::RightArrow);
    more->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    more->setAutoRaise(true);
    layout->addWidget(more);
    m_advanced = new QWidget(this);
    auto* advanced = new QVBoxLayout(m_advanced);
    advanced->setContentsMargins(0, 0, 0, 0);
    m_ao = new NumericPropertyEditor(tr("Ambient Occlusion"), m_advanced);
    m_ao->setRange(0.0, 1.0);
    m_specular = new NumericPropertyEditor(tr("Specular"), m_advanced);
    m_specular->setRange(0.0, 1.0);
    m_reflection = new NumericPropertyEditor(tr("Reflection Strength"), m_advanced);
    m_reflection->setRange(0.0, 10.0);
    for (const Row& row : {Row{m_ao, "Material.ao"}, Row{m_specular, "Material.specular"}, Row{m_reflection, "Material.reflectionStrength"}}) {
        static_cast<NumericPropertyEditor*>(row.editor)->setSingleStep(0.05);
        AttachKeyDiamond(row.editor, subject, row.property);
        advanced->addWidget(row.editor);
    }
    m_advanced->hide();
    layout->addWidget(m_advanced);
    connect(more, &QToolButton::toggled, this, [this, more](bool on) {
        m_advanced->setVisible(on);
        more->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });

    auto colour = [this](ColorPropertyEditor* editor, Vec3 MaterialComponent::*field) {
        connect(editor, &ColorPropertyEditor::colorEdited, this, [this, field](const Vec3& rgb) {
            BeginEdit("Edit material");
            ForEachTarget<MaterialComponent>([&](MaterialComponent& m, entt::entity) { m.*field = rgb; });
            EndEdit();
        });
    };
    colour(m_albedo, &MaterialComponent::albedo);
    colour(m_emissive, &MaterialComponent::emissive);
    auto number = [this](NumericPropertyEditor* editor, float MaterialComponent::*field) {
        connect(editor, &NumericPropertyEditor::valueEdited, this, [this, field](double v) {
            BeginEdit("Edit material");
            ForEachTarget<MaterialComponent>([&](MaterialComponent& m, entt::entity) { m.*field = static_cast<float>(v); });
        });
        connect(editor, &NumericPropertyEditor::editingFinished, this, [this]() { EndEdit(); });
    };
    number(m_emissiveStrength, &MaterialComponent::emissiveStrength);
    number(m_emissiveLight, &MaterialComponent::emissiveLight);
    number(m_metallic, &MaterialComponent::metallic);
    number(m_roughness, &MaterialComponent::roughness);
    number(m_opacity, &MaterialComponent::opacity);
    number(m_ao, &MaterialComponent::ao);
    number(m_specular, &MaterialComponent::specular);
    number(m_reflection, &MaterialComponent::reflectionStrength);
    Refresh();
}

void MaterialInspector::Refresh()
{
    if (!m_ctx || !m_ctx->HasActiveScene()) return;
    auto& reg = m_ctx->GetActiveScene()->GetRegistry();
    if (!reg.valid(m_entity) || !reg.all_of<MaterialComponent>(m_entity)) return;
    const MaterialComponent& m = reg.get<MaterialComponent>(m_entity);
    const bool mixed = Targets().size() > 1;
    m_updating = true;
    const QSignalBlocker b1(m_emissiveStrength), b2(m_metallic), b3(m_roughness), b4(m_opacity), b5(m_ao), b6(m_specular),
        b7(m_reflection), b8(m_emissiveLight);
    m_albedo->setLinearRgb(m.albedo, mixed);
    m_emissive->setLinearRgb(m.emissive, mixed);
    m_emissiveStrength->setValue(m.emissiveStrength);
    m_emissiveLight->setValue(m.emissiveLight);
    m_metallic->setValue(m.metallic);
    m_roughness->setValue(m.roughness);
    m_opacity->setValue(m.opacity);
    m_ao->setValue(m.ao);
    m_specular->setValue(m.specular);
    m_reflection->setValue(m.reflectionStrength);
    m_updating = false;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
