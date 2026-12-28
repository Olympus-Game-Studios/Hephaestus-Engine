#if HEPHAESTUS_EDITOR_QT_UI

#include "CameraPanel.h"

#include "EditorTheme.h"
#include "QtEditorEngine.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/Components.h"
#include "../../Scene/Scene.h"

#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPixmap>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>

namespace Hephaestus {
namespace QtEditor {

namespace {
constexpr int kCardMinWidth = 240;
constexpr int kSpacing = 8;
// View 0 is the viewport's selected-camera preview; the rest are this panel's, shared round-robin.
constexpr size_t kViewsPerFrame = RendererEditorFeatures::kMaxCameraViews - 1;
}

CameraPanel::CameraPanel(std::function<QtEditorEngine*()> engine, QWidget* parent)
    : QWidget(parent)
    , m_engine(std::move(engine))
{
    setFocusPolicy(Qt::ClickFocus);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_grid = new QWidget(m_scroll);
    m_gridLayout = new QGridLayout(m_grid);
    m_gridLayout->setContentsMargins(kSpacing, kSpacing, kSpacing, kSpacing);
    m_gridLayout->setSpacing(kSpacing);
    m_scroll->setWidget(m_grid);
    layout->addWidget(m_scroll, 1);

    m_empty = new QWidget(this);
    auto* emptyLayout = new QVBoxLayout(m_empty);
    emptyLayout->setAlignment(Qt::AlignCenter);
    emptyLayout->setSpacing(4);
    auto* emptyIcon = new QLabel(m_empty);
    emptyIcon->setPixmap(Theme::Icon(QStringLiteral("camera"), Theme::IconTone::Muted).pixmap(QSize(32, 32), devicePixelRatioF()));
    emptyIcon->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(emptyIcon);
    auto* emptyTitle = new QLabel(tr("No cameras in this level"), m_empty);
    emptyTitle->setObjectName(QStringLiteral("EmptyStateTitle"));
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(emptyTitle);
    auto* emptyHint = new QLabel(tr("Add a Camera from Add Actors to see its view here."), m_empty);
    emptyHint->setProperty("role", "muted");
    emptyHint->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(emptyHint);
    layout->addWidget(m_empty, 1);
    m_scroll->hide();
}

QSize CameraPanel::ImageSize() const
{
    const int available = m_scroll->viewport()->width() - 2 * kSpacing;
    if (m_focus != entt::null) {
        constexpr int kNameRow = 34; // the card's name row and border
        const int height = m_scroll->viewport()->height() - 2 * kSpacing - kNameRow;
        const int width = std::max(64, std::min(available - 2, height * 16 / 9));
        return QSize(width, width * 9 / 16);
    }
    const int columns = std::max(1, (available + kSpacing) / (kCardMinWidth + kSpacing));
    const int width = std::max(64, (available - (columns - 1) * kSpacing) / columns - 2); // card border
    return QSize(width, width * 9 / 16);
}

void CameraPanel::Rebuild(const std::vector<entt::entity>& cameras)
{
    for (Card& card : m_cards) delete card.frame;
    m_cards.clear();
    m_nextCard = 0;
    if (std::find(cameras.begin(), cameras.end(), m_focus) == cameras.end()) m_focus = entt::null;
    for (entt::entity camera : cameras) {
        Card card;
        card.camera = camera;
        card.frame = new QFrame(m_grid);
        card.frame->setObjectName(QStringLiteral("CameraCard"));
        card.frame->setCursor(Qt::PointingHandCursor);
        card.frame->setToolTip(tr("Click to select; double-click to fill the panel with this camera"));
        card.frame->installEventFilter(this);
        auto* cardLayout = new QVBoxLayout(card.frame);
        cardLayout->setContentsMargins(1, 1, 1, 6);
        cardLayout->setSpacing(6);
        card.image = new QLabel(card.frame);
        card.image->setObjectName(QStringLiteral("CameraCardImage"));
        card.image->setAlignment(Qt::AlignCenter);
        cardLayout->addWidget(card.image);
        auto* row = new QHBoxLayout();
        row->setContentsMargins(8, 0, 8, 0);
        row->setSpacing(6);
        auto* icon = new QLabel(card.frame);
        icon->setPixmap(Theme::Icon(QStringLiteral("camera"), Theme::IconTone::Muted).pixmap(QSize(14, 14), devicePixelRatioF()));
        row->addWidget(icon);
        card.name = new QLabel(card.frame);
        row->addWidget(card.name, 1);
        card.active = new QLabel(tr("Active"), card.frame);
        card.active->setObjectName(QStringLiteral("CameraCardActive"));
        card.active->setToolTip(tr("Play views the level through this camera"));
        row->addWidget(card.active);
        cardLayout->addLayout(row);
        m_cards.push_back(card);
    }
    m_empty->setVisible(m_cards.empty());
    m_scroll->setVisible(!m_cards.empty());
    Layout();
}

void CameraPanel::Layout()
{
    while (QLayoutItem* item = m_gridLayout->takeAt(0)) delete item; // the cards stay; only their places go
    for (int row = 0; row < m_gridLayout->rowCount(); ++row) m_gridLayout->setRowStretch(row, 0);
    for (int column = 0; column < m_gridLayout->columnCount(); ++column) m_gridLayout->setColumnStretch(column, 0);
    const QSize image = ImageSize();
    const int columns = m_focus != entt::null
        ? 1 : std::max(1, (m_scroll->viewport()->width() - kSpacing) / (kCardMinWidth + kSpacing));
    const bool focused = m_focus != entt::null;
    const int firstRow = focused ? 1 : 0; // a focused camera sits between two stretching rows, centred
    int placed = 0;
    for (Card& card : m_cards) {
        const bool shown = !focused || card.camera == m_focus;
        card.frame->setVisible(shown);
        if (!shown) continue;
        card.image->setFixedSize(image);
        m_gridLayout->addWidget(card.frame, firstRow + placed / columns, placed % columns,
                                focused ? Qt::AlignHCenter : Qt::Alignment());
        ++placed;
    }
    if (focused) m_gridLayout->setRowStretch(0, 1);
    m_gridLayout->setRowStretch(firstRow + (placed + columns - 1) / columns, 1);
    m_gridLayout->setColumnStretch(columns, 1);
}

void CameraPanel::FocusCamera(entt::entity camera)
{
    m_focus = camera;
    m_nextCard = 0;
    if (camera != entt::null) setFocus(); // so Escape reaches keyPressEvent
    Layout();
}

void CameraPanel::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && m_focus != entt::null) {
        FocusCamera(entt::null);
        return;
    }
    QWidget::keyPressEvent(event);
}

void CameraPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    Layout();
}

bool CameraPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonDblClick &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        for (const Card& card : m_cards) {
            if (card.frame != watched) continue;
            FocusCamera(m_focus == card.camera ? entt::null : card.camera);
            return true;
        }
    }
    if (event->type() == QEvent::MouseButtonRelease &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        for (const Card& card : m_cards) {
            if (card.frame != watched) continue;
            if (QtEditorEngine* engine = m_engine()) engine->GetEditorContext()->SelectEntity(card.camera);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void CameraPanel::OnFrameRendered()
{
    QtEditorEngine* engine = m_engine();
    Scene* scene = engine ? engine->GetEditorContext()->GetActiveScene() : nullptr;
    if (!engine || !isVisible() || !scene) {
        if (engine && m_requested) engine->SetCameraPanelViews({});
        m_requested = false;
        return;
    }

    std::vector<entt::entity> cameras;
    auto view = scene->GetRegistry().view<CameraComponent, TransformComponent>();
    for (entt::entity handle : view) cameras.push_back(handle);
    std::sort(cameras.begin(), cameras.end()); // creation order, stable while the level is edited
    const bool changed = cameras.size() != m_cards.size() ||
        !std::equal(cameras.begin(), cameras.end(), m_cards.begin(),
                    [](entt::entity camera, const Card& card) { return camera == card.camera; });
    if (changed) Rebuild(cameras);

    const std::vector<entt::entity> selected = engine->GetEditorContext()->GetSelectedEntities();
    const qreal dpr = devicePixelRatioF();
    const QSize imageSize = ImageSize();
    const uint32_t width = static_cast<uint32_t>(imageSize.width() * dpr);
    const uint32_t height = static_cast<uint32_t>(imageSize.height() * dpr);
    std::vector<RendererEditorFeatures::CameraViewRequest> requests;
    for (size_t n = 0; n < m_cards.size() && requests.size() < kViewsPerFrame; ++n) {
        const Card& card = m_cards[(m_nextCard + n) % m_cards.size()];
        if (m_focus != entt::null && card.camera != m_focus) continue;
        RendererEditorFeatures::CameraViewRequest request;
        if (!engine->MakeCameraEntityView(card.camera, request.camera)) continue;
        request.id = static_cast<uint64_t>(card.camera);
        request.width = width;
        request.height = height;
        request.readback = true;
        requests.push_back(request);
    }
    if (!m_cards.empty()) m_nextCard = (m_nextCard + requests.size()) % m_cards.size();
    engine->SetCameraPanelViews(std::move(requests));
    m_requested = true;

    RendererEditorFeatures* renderer = engine->GetRendererEditorFeatures();
    for (Card& card : m_cards) {
        const auto& tag = scene->GetRegistry().try_get<TagComponent>(card.camera);
        const QString name = tag ? QString::fromStdString(tag->tag) : tr("Camera");
        if (card.name->text() != name) card.name->setText(name);
        const CameraComponent& camera = scene->GetRegistry().get<CameraComponent>(card.camera);
        card.active->setVisible(camera.isActive || camera.isPrimary);
        const bool isSelected = std::find(selected.begin(), selected.end(), card.camera) != selected.end();
        if (card.frame->property("selected").toBool() != isSelected) {
            card.frame->setProperty("selected", isSelected);
            card.frame->style()->unpolish(card.frame);
            card.frame->style()->polish(card.frame);
        }
        RendererEditorFeatures::CameraViewPixels pixels;
        if (renderer && renderer->TakeCameraViewPixels(static_cast<uint64_t>(card.camera), pixels)) {
            QImage image(pixels.rgba.data(), static_cast<int>(pixels.width), static_cast<int>(pixels.height),
                         static_cast<int>(pixels.width * 4), QImage::Format_RGBA8888);
            QPixmap pixmap = QPixmap::fromImage(image); // copies, so pixels may go
            pixmap.setDevicePixelRatio(dpr);
            card.image->setPixmap(pixmap);
        }
    }
}

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI
