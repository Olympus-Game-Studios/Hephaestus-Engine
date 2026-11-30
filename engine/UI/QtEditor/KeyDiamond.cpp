#if HEPHAESTUS_EDITOR_QT_UI

#include "KeyDiamond.h"

#include "SequencerDocument.h"

#include <QBoxLayout>
#include <QFormLayout>
#include <QMenu>
#include <QPainter>

namespace Hephaestus {
namespace QtEditor {

KeyDiamond::KeyDiamond(std::function<entt::entity()> entity, std::string property, QWidget* parent)
    : QToolButton(parent)
    , m_entity(std::move(entity))
    , m_property(std::move(property))
{
    setFixedSize(16, 16);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    connect(this, &QToolButton::clicked, this, [this]() {
        if (SequencerDocument* doc = SequencerDocument::Active()) {
            const entt::entity e = m_entity();
            if (e != entt::null) doc->ToggleKey(e, m_property);
            UpdateState();
        }
    });
    // Looks again a few times a second while shown (the Sequencer may be created after the Inspector).
    m_poll.setInterval(120);
    connect(&m_poll, &QTimer::timeout, this, [this]() { UpdateState(); });
    UpdateState();
}

void KeyDiamond::UpdateState()
{
    SequencerDocument* doc = SequencerDocument::Active();
    const entt::entity e = m_entity ? m_entity() : entt::null;
    const int state = doc && e != entt::null ? static_cast<int>(doc->StateOf(e, m_property)) : 0;
    if (state == m_state && !toolTip().isEmpty()) return;
    m_state = state;
    switch (static_cast<SequencerDocument::KeyState>(state)) {
    case SequencerDocument::KeyState::NotAnimated: setToolTip(tr("Not animated. Click to key it at the playhead.")); break;
    case SequencerDocument::KeyState::Animated: setToolTip(tr("Animated. Click to key its value at the playhead.")); break;
    case SequencerDocument::KeyState::KeyHere: setToolTip(tr("Keyed at the playhead. Click to remove this key.")); break;
    case SequencerDocument::KeyState::Changed:
        setToolTip(tr("Changed and not keyed: click to key it, or turn on Auto Key. Otherwise scrubbing shows the animated value again."));
        break;
    }
    update();
}

void KeyDiamond::showEvent(QShowEvent* event)
{
    QToolButton::showEvent(event);
    UpdateState();
    m_poll.start();
}

void KeyDiamond::hideEvent(QHideEvent* event)
{
    QToolButton::hideEvent(event);
    m_poll.stop();
}

void KeyDiamond::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor amber(0xe8, 0x87, 0x3a), red(0xd9, 0x3b, 0x3b);
    const QPointF c(width() / 2.0, height() / 2.0);
    const double r = underMouse() ? 6.0 : 5.0;
    QPolygonF d;
    d << QPointF(c.x(), c.y() - r) << QPointF(c.x() + r, c.y()) << QPointF(c.x(), c.y() + r) << QPointF(c.x() - r, c.y());
    switch (static_cast<SequencerDocument::KeyState>(m_state)) {
    case SequencerDocument::KeyState::NotAnimated:
        p.setPen(QPen(palette().color(QPalette::PlaceholderText), 1.2));
        p.setBrush(Qt::NoBrush);
        break;
    case SequencerDocument::KeyState::Animated:
        p.setPen(QPen(amber, 1.6));
        p.setBrush(Qt::NoBrush);
        break;
    case SequencerDocument::KeyState::KeyHere:
        p.setPen(QPen(amber.darker(130), 1.0));
        p.setBrush(amber);
        break;
    case SequencerDocument::KeyState::Changed:
        p.setPen(QPen(red, 1.6));
        p.setBrush(QColor(red.red(), red.green(), red.blue(), 90));
        break;
    }
    p.drawPolygon(d);
}

KeyDiamond* AttachKeyDiamond(QWidget* row, std::function<entt::entity()> entity, const std::string& property)
{
    if (!row) return nullptr;
    auto* diamond = new KeyDiamond(std::move(entity), property, row);
    if (auto* box = qobject_cast<QBoxLayout*>(row->layout())) {
        box->insertWidget(0, diamond);
    } else {
        diamond->move(0, (row->height() - 16) / 2);
    }
    return diamond;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
