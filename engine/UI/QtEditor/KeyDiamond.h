#pragma once

/**
 * @file KeyDiamond.h
 * @brief The diamond beside an animatable property in the Inspector. Hollow grey: not animated. Amber outline:
 *        animated, no key at the playhead. Solid amber: keyed at the playhead. Red: changed from its animation and
 *        not keyed yet (Auto Key keys it; otherwise the next scrub shows the animated value again). Click keys the
 *        current value at the playhead, or removes the key there.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include <QTimer>
#include <QToolButton>

#include <entt/entt.hpp>

#include <functional>
#include <string>

namespace Hephaestus {
namespace QtEditor {

class KeyDiamond : public QToolButton
{
    Q_OBJECT
public:
    /// `entity` gives the entity the row edits (it can change as the Inspector's selection does).
    KeyDiamond(std::function<entt::entity()> entity, std::string property, QWidget* parent);
    /// One diamond for several properties at once (the whole transform).
    KeyDiamond(std::function<entt::entity()> entity, std::vector<std::string> properties, QWidget* parent);
    QSize sizeHint() const override { return {16, 16}; }
    void UpdateState();
    const std::string& Property() const { return m_property; }

protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    std::function<entt::entity()> m_entity;
    std::string m_property;
    std::vector<std::string> m_properties; ///< a group diamond's properties
    int m_state = 0;
    QTimer m_poll;
};

/// Puts a key diamond at the front of an Inspector row (a property editor or a row widget with a box layout).
KeyDiamond* AttachKeyDiamond(QWidget* row, std::function<entt::entity()> entity, const std::string& property);

} // namespace QtEditor
} // namespace Hephaestus

#endif
