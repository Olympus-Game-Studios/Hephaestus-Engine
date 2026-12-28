#if HEPHAESTUS_EDITOR_QT_UI

#include "AnimatablePropertiesCard.h"

#include "EditorUndoCommand.h"
#include "KeyDiamond.h"
#include "PropertyEditors.h"

#include "../../Animation/AnimatableProperties.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/Entity.h"
#include "../../Scene/Scene.h"

#include <QAbstractButton>
#include <QLabel>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cctype>
#include <map>
#include <vector>

namespace Hephaestus {
namespace QtEditor {

namespace {

// "Inner Cone:" and "innerConeAngle" compare as words: lower case, letters and digits only, US spellings.
std::string Normalise(std::string text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
    }
    for (const auto& [uk, us] : {std::pair<std::string, std::string>{"colour", "color"}, {"grey", "gray"}}) {
        for (size_t at = out.find(uk); at != std::string::npos; at = out.find(uk, at)) out.replace(at, uk.size(), us);
    }
    return out;
}

// The words a property may be labelled with: its display name, its path, and its path's last part.
std::vector<std::string> Names(const AnimatableProperty& p)
{
    std::vector<std::string> names{Normalise(p.displayName), Normalise(p.path)};
    const size_t dot = p.path.rfind('.');
    if (dot != std::string::npos) names.push_back(Normalise(p.path.substr(dot + 1)));
    return names;
}

QString LabelOf(QWidget* row)
{
    if (auto* numeric = qobject_cast<NumericPropertyEditor*>(row); numeric && numeric->labelWidget()) return numeric->labelWidget()->text();
    for (QLabel* label : row->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (!label->text().isEmpty()) return label->text();
    }
    if (auto* box = qobject_cast<QAbstractButton*>(row)) return box->text();
    return {};
}

bool IsPropertyRow(QWidget* w)
{
    return qobject_cast<NumericPropertyEditor*>(w) || qobject_cast<ColorPropertyEditor*>(w) || qobject_cast<ColorRgbaPropertyEditor*>(w) ||
           qobject_cast<BoolPropertyEditor*>(w) || qobject_cast<Vec3PropertyEditor*>(w) || qobject_cast<Vec2PropertyEditor*>(w) ||
           qobject_cast<StringPropertyEditor*>(w) || qobject_cast<EnumPropertyEditor*>(w) || !w->property("animProperty").toString().isEmpty();
}

} // namespace

std::set<std::string> DiamondProperties(QWidget* root)
{
    std::set<std::string> out;
    if (!root) return out;
    for (KeyDiamond* d : root->findChildren<KeyDiamond*>()) out.insert(d->Property());
    return out;
}

std::set<std::string> AttachRegistryDiamonds(QWidget* card, const std::string& component, std::function<entt::entity()> entity)
{
    std::set<std::string> attached = DiamondProperties(card);
    if (!card) return attached;
    const auto properties = AnimatablePropertyRegistry::Instance().ForComponent(component);
    if (properties.empty()) return attached;
    for (QWidget* row : card->findChildren<QWidget*>()) {
        if (!IsPropertyRow(row) || row->findChild<KeyDiamond*>(QString(), Qt::FindDirectChildrenOnly)) continue;
        // An explicit binding wins; otherwise the row's label must name exactly one property of the component.
        std::string name = row->property("animProperty").toString().toStdString();
        if (name.empty()) {
            const std::string label = Normalise(LabelOf(row).toStdString());
            if (label.empty()) continue;
            const AnimatableProperty* match = nullptr;
            int matches = 0;
            for (const AnimatableProperty* p : properties) {
                for (const std::string& n : Names(*p)) {
                    if (n == label) {
                        if (match != p) ++matches;
                        match = p;
                        break;
                    }
                }
            }
            if (matches != 1) continue;
            name = match->component + "." + match->path;
        }
        if (attached.count(name)) continue;
        AttachKeyDiamond(row, entity, name);
        attached.insert(name);
    }
    return attached;
}

AnimatablePropertiesCard::AnimatablePropertiesCard(EditorContext* ctx, entt::entity entity, const std::set<std::string>& shown, QWidget* parent)
    : QGroupBox(parent)
    , m_ctx(ctx)
    , m_entity(entity)
{
    setObjectName(QStringLiteral("AnimatablePropertiesCard"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    auto* header = new QToolButton(this);
    header->setCheckable(true);
    header->setArrowType(Qt::RightArrow);
    header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    header->setAutoRaise(true);
    layout->addWidget(header);
    m_body = new QWidget(this);
    auto* body = new QVBoxLayout(m_body);
    body->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_body);
    m_body->hide();
    connect(header, &QToolButton::toggled, this, [this, header](bool on) {
        m_body->setVisible(on);
        header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });

    Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
    if (!scene || !scene->GetRegistry().valid(entity)) {
        hide();
        return;
    }
    auto subject = [entity]() { return entity; };
    std::vector<std::function<void()>> refreshers;
    std::map<std::string, QLabel*> groups;
    for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
        const std::string name = p->component + "." + p->path;
        if (shown.count(name)) continue;
        Entity e(entity, scene);
        AnimValue probe{};
        std::string text;
        const bool has = p->kind == AnimValueKind::String ? (p->getText && p->getText(e, text)) : (p->get && p->get(e, probe));
        if (!has) continue;
        if (!groups.count(p->component)) {
            auto* group = new QLabel(QStringLiteral("<b>%1</b>").arg(QString::fromStdString(p->component)), m_body);
            body->addWidget(group);
            groups[p->component] = group;
        }
        ++m_count;
        // Writes go through the property's own setter as one undo step.
        auto write = [ctx, entity, p](const std::function<void(AnimValue&, std::string&)>& change) {
            Scene* s = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
            if (!s || !s->GetRegistry().valid(entity)) return;
            Entity target(entity, s);
            AnimValue value{};
            std::string str;
            if (p->kind == AnimValueKind::String) p->getText(target, str); else p->get(target, value);
            EditorUndoManager::PushSnapshot(ctx, "Edit " + p->displayName);
            change(value, str);
            if (p->kind == AnimValueKind::String) p->setText(target, str); else p->set(target, value);
            ctx->MarkDirty();
        };
        auto read = [ctx, entity, p](AnimValue& value, std::string& str) {
            Scene* s = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
            if (!s || !s->GetRegistry().valid(entity)) return false;
            Entity target(entity, s);
            return p->kind == AnimValueKind::String ? p->getText(target, str) : p->get(target, value);
        };
        const QString label = QString::fromStdString(p->displayName) + (p->unit.empty() ? QString() : QStringLiteral(" (%1)").arg(QString::fromStdString(p->unit)));
        QWidget* row = nullptr;
        switch (p->kind) {
        case AnimValueKind::Float:
        case AnimValueKind::Int: {
            auto* editor = new NumericPropertyEditor(label, m_body);
            editor->setRange(p->hasRange ? p->minimum : -1e9, p->hasRange ? p->maximum : 1e9);
            editor->setDecimals(p->kind == AnimValueKind::Int ? 0 : 3);
            connect(editor, &NumericPropertyEditor::valueEdited, this, [write](double v) {
                write([v](AnimValue& value, std::string&) { value[0] = static_cast<float>(v); });
            });
            refreshers.push_back([editor, read]() {
                AnimValue v{};
                std::string s;
                if (!read(v, s)) return;
                const QSignalBlocker block(editor);
                editor->setValue(v[0]);
            });
            row = editor;
            break;
        }
        case AnimValueKind::Bool: {
            auto* editor = new BoolPropertyEditor(label, m_body);
            connect(editor, &BoolPropertyEditor::valueEdited, this, [write](bool on) {
                write([on](AnimValue& value, std::string&) { value[0] = on ? 1.0f : 0.0f; });
            });
            refreshers.push_back([editor, read]() {
                AnimValue v{};
                std::string s;
                if (!read(v, s)) return;
                const QSignalBlocker block(editor);
                editor->setValue(v[0] >= 0.5f);
            });
            row = editor;
            break;
        }
        case AnimValueKind::Colour3: {
            auto* editor = new ColorPropertyEditor(label, m_body);
            connect(editor, &ColorPropertyEditor::colorEdited, this, [write](const Vec3& c) {
                write([c](AnimValue& value, std::string&) { value = {c.x, c.y, c.z, value[3]}; });
            });
            refreshers.push_back([editor, read]() {
                AnimValue v{};
                std::string s;
                if (read(v, s)) editor->setLinearRgb(Vec3(v[0], v[1], v[2]), false);
            });
            row = editor;
            break;
        }
        case AnimValueKind::Colour4: {
            auto* editor = new ColorRgbaPropertyEditor(label, m_body);
            connect(editor, &ColorRgbaPropertyEditor::valueEdited, this, [write](const Vec4& c) {
                write([c](AnimValue& value, std::string&) { value = {c.x, c.y, c.z, c.w}; });
            });
            refreshers.push_back([editor, read]() {
                AnimValue v{};
                std::string s;
                if (!read(v, s)) return;
                const QSignalBlocker block(editor);
                editor->setValue(Vec4(v[0], v[1], v[2], v[3]), false);
            });
            row = editor;
            break;
        }
        case AnimValueKind::Vec2:
        case AnimValueKind::Vec3:
        case AnimValueKind::Vec4: {
            // Vectors edit one axis at a time.
            auto* editor = new Vec3PropertyEditor(label, m_body);
            connect(editor, &Vec3PropertyEditor::axisEdited, this, [write](int axis, double v) {
                write([axis, v](AnimValue& value, std::string&) { value[std::clamp(axis, 0, 3)] = static_cast<float>(v); });
            });
            refreshers.push_back([editor, read]() {
                AnimValue v{};
                std::string s;
                if (!read(v, s)) return;
                const QSignalBlocker block(editor);
                editor->setValue(Vec3(v[0], v[1], v[2]));
            });
            row = editor;
            break;
        }
        case AnimValueKind::String: {
            auto* editor = new StringPropertyEditor(label, m_body);
            connect(editor, &StringPropertyEditor::valueEdited, this, [write](const QString& text) {
                write([text](AnimValue&, std::string& str) { str = text.toStdString(); });
            });
            refreshers.push_back([editor, read]() {
                AnimValue v{};
                std::string s;
                if (!read(v, s)) return;
                const QSignalBlocker block(editor);
                editor->setValue(QString::fromStdString(s), false);
            });
            row = editor;
            break;
        }
        }
        AttachKeyDiamond(row, subject, name);
        body->addWidget(row);
    }
    header->setText(tr("Animatable Properties (%1)").arg(m_count));
    header->setToolTip(tr("Every property of this object that animation can key, including ones added by plugins and game "
                          "modules, that the cards above do not show"));
    m_refresh = [refreshers]() {
        for (const auto& r : refreshers) r();
    };
    Refresh();
    setVisible(m_count > 0);
}

void AnimatablePropertiesCard::Refresh()
{
    if (m_refresh) m_refresh();
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
