#pragma once

/**
 * @file AnimatablePropertiesCard.h
 * @brief Inspector keying driven by the animatable property registry, so a property registered by the engine,
 *        a game module or an editor plugin can be keyed without Inspector code of its own:
 *        - AttachRegistryDiamonds puts a key diamond on every row of a component's Inspector card whose label
 *          names one of that component's registered properties (or that names one with the "animProperty"
 *          widget property);
 *        - AnimatablePropertiesCard lists, for the selected object, every registered property no card shows,
 *          each with a key diamond and an editor made from its kind (number, vector, colour, on/off, text).
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include <QGroupBox>

#include <entt/entt.hpp>

#include <functional>
#include <set>
#include <string>

namespace Hephaestus {
class EditorContext;

namespace QtEditor {

/// Attaches diamonds to the rows of `card` (a component's Inspector card) that show registered properties of
/// `component`. Returns the properties ("Light.intensity") that now have a diamond.
std::set<std::string> AttachRegistryDiamonds(QWidget* card, const std::string& component, std::function<entt::entity()> entity);

/// The properties of `root`'s key diamonds ("Light.intensity"), wherever they are inside it.
std::set<std::string> DiamondProperties(QWidget* root);

class AnimatablePropertiesCard : public QGroupBox
{
    Q_OBJECT
public:
    /// Lists `entity`'s registered properties except those in `shown` (already keyable on a card). Collapsed
    /// until opened, as an Advanced section.
    AnimatablePropertiesCard(EditorContext* ctx, entt::entity entity, const std::set<std::string>& shown, QWidget* parent = nullptr);
    /// Reads the values again (the playhead moved, or an edit elsewhere).
    void Refresh();
    int Count() const { return m_count; }

private:
    EditorContext* m_ctx;
    entt::entity m_entity;
    QWidget* m_body = nullptr;
    std::function<void()> m_refresh;
    int m_count = 0;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
