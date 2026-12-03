#if HEPHAESTUS_EDITOR_QT_UI

#include "SequencerViews.h"

#include "../../Animation/AnimationEvaluator.h"
#include "../../Animation/AnimationLibrary.h"
#include "../../Animation/Timeline.h"
#include "../../Audio/AudioEngine.h"
#include "../../Scene/Components.h"
#include "../../Scene/Scene.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <map>

namespace Hephaestus {
namespace QtEditor {

namespace {

using AnimationEdit::KeyRef;
using AnimationEdit::kEventLane;

const QColor kPlayhead(0xe8, 0x87, 0x3a);   // forge orange
const QColor kRecording(0xd9, 0x3b, 0x3b);  // ember red
const QColor kMissing(0xe0, 0x5a, 0x5a);
const QColor kLaneColours[4] = {QColor(0xe0, 0x5f, 0x5f), QColor(0x6c, 0xc8, 0x6a), QColor(0x5f, 0x9b, 0xe8), QColor(0xd0, 0xd0, 0xd0)};

constexpr int kTrackButtons = 4; // mute, solo, lock, key
constexpr int kButtonWidth = 18;

// Asks for the smoothing of `tracks` (curve tracks; others are left alone) and sets it, as one undo step.
void AskSmoothing(QWidget* parent, SequencerDocument* doc, const std::set<uint32_t>& tracks)
{
    const AnimationAsset& asset = doc->Asset();
    std::vector<uint32_t> curves;
    for (uint32_t i : tracks) {
        if (i < asset.tracks.size() && (asset.tracks[i].kind == AnimationTrackKind::Property || asset.tracks[i].kind == AnimationTrackKind::Rotation)) {
            curves.push_back(i);
        }
    }
    if (curves.empty()) return;
    bool ok = false;
    const int amount = QInputDialog::getInt(parent, QObject::tr("Smoothing"),
                                            QObject::tr("Smooths the whole path between the keys: 0 follows the keys, 50 is a smooth "
                                                        "curve through every key, 100 moves straight from the first key to the last. "
                                                        "The keys are kept."),
                                            static_cast<int>(std::lround(AnimationEdit::Smoothing(asset.tracks[curves.front()]))), 0, 100, 5, &ok);
    if (!ok) return;
    doc->Edit(QObject::tr("Smoothing"), [&](AnimationAsset& a) {
        bool changed = false;
        for (uint32_t i : curves) changed |= AnimationEdit::SetSmoothing(a, i, static_cast<float>(amount));
        return changed;
    });
}

QString LaneName(const AnimationTrack& track, int lane)
{
    const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(track.property);
    const bool colour = p && (p->kind == AnimValueKind::Colour3 || p->kind == AnimValueKind::Colour4);
    static const char* xyz[] = {"X", "Y", "Z", "W"};
    static const char* rgb[] = {"R", "G", "B", "A"};
    return QString::fromLatin1((colour ? rgb : xyz)[std::clamp(lane, 0, 3)]);
}

void DrawDiamond(QPainter& p, QPointF c, double r, const QColor& fill, const QColor& outline, CurveInterpolation shape)
{
    p.setPen(QPen(outline, 1.2));
    p.setBrush(fill);
    if (shape == CurveInterpolation::Constant) {
        p.drawRect(QRectF(c.x() - r * 0.8, c.y() - r * 0.8, r * 1.6, r * 1.6));
    } else if (shape == CurveInterpolation::Linear) {
        QPolygonF tri;
        tri << QPointF(c.x(), c.y() - r) << QPointF(c.x() + r, c.y() + r * 0.8) << QPointF(c.x() - r, c.y() + r * 0.8);
        p.drawPolygon(tri);
    } else {
        QPolygonF d;
        d << QPointF(c.x(), c.y() - r) << QPointF(c.x() + r, c.y()) << QPointF(c.x(), c.y() + r) << QPointF(c.x() - r, c.y());
        p.drawPolygon(d);
    }
}

CurveInterpolation KeyShape(const AnimationTrack& track, int lane, size_t index)
{
    if (lane >= 0 && lane < kEventLane && (track.kind == AnimationTrackKind::Property || track.kind == AnimationTrackKind::Rotation)) {
        const auto& keys = track.curves[lane].keys;
        if (index < keys.size()) return keys[index].interpolation;
    }
    return CurveInterpolation::Constant;
}

// Clips, shots, sounds and titles are all blocks in time: one shape to draw, drag, trim and fade. Sounds trim from
// trimIn (clipIn) and fade with fadeIn/fadeOut (blendIn/blendOut); titles fade the same way.
bool IsBlockTrack(const AnimationTrack& t)
{
    return t.kind == AnimationTrackKind::Clips || t.kind == AnimationTrackKind::Shots || t.kind == AnimationTrackKind::Audio ||
           t.kind == AnimationTrackKind::Title;
}

size_t BlockCount(const AnimationTrack& t)
{
    return t.kind == AnimationTrackKind::Audio ? t.audio.size() : t.kind == AnimationTrackKind::Title ? t.titles.size() : t.sections.size();
}

AnimationSection BlockOf(const AnimationTrack& t, size_t i)
{
    if (t.kind == AnimationTrackKind::Audio) {
        const AudioSection& a = t.audio[i];
        AnimationSection s;
        s.time = a.time;
        s.length = a.length;
        s.clipIn = a.trimIn;
        s.blendIn = a.fadeIn;
        s.blendOut = a.fadeOut;
        s.muted = a.muted;
        s.name = a.subtitle.empty() ? QFileInfo(QString::fromStdString(a.sound)).fileName().toStdString() : a.subtitle;
        return s;
    }
    if (t.kind == AnimationTrackKind::Title) {
        const TitleSection& a = t.titles[i];
        AnimationSection s;
        s.time = a.time;
        s.length = a.length;
        s.blendIn = a.fadeIn;
        s.blendOut = a.fadeOut;
        s.muted = a.muted;
        s.name = a.text;
        return s;
    }
    return t.sections[i];
}

void SetBlock(AnimationTrack& t, size_t i, const AnimationSection& s)
{
    auto byTime = [](const auto& x, const auto& y) { return x.time < y.time; };
    if (t.kind == AnimationTrackKind::Audio) {
        AudioSection& a = t.audio[i];
        a.time = s.time;
        a.length = s.length;
        a.trimIn = s.clipIn;
        a.fadeIn = s.blendIn;
        a.fadeOut = s.blendOut;
        std::stable_sort(t.audio.begin(), t.audio.end(), byTime);
    } else if (t.kind == AnimationTrackKind::Title) {
        TitleSection& a = t.titles[i];
        a.time = s.time;
        a.length = s.length;
        a.fadeIn = s.blendIn;
        a.fadeOut = s.blendOut;
        std::stable_sort(t.titles.begin(), t.titles.end(), byTime);
    } else {
        t.sections[i] = s;
        std::stable_sort(t.sections.begin(), t.sections.end(), byTime);
    }
}

// Peaks of a sound file for drawing its waveform, read once per file.
struct Waveform {
    std::vector<float> peaks;
    double length = 0.0;
    double window = 0.01;
};
const Waveform& WaveformOf(const std::string& sound)
{
    static std::map<std::string, Waveform> cache;
    auto it = cache.find(sound);
    if (it != cache.end()) return it->second;
    Waveform w;
    AudioEngine::ReadWaveform(AnimationLibrary::Resolve(sound), w.window, w.peaks, w.length);
    return cache.emplace(sound, std::move(w)).first->second;
}

QString CutLabel(const AnimationAsset& asset, const CameraCutKey& cut)
{
    QString name = cut.camera < asset.bindings.size() ? QString::fromStdString(asset.bindings[cut.camera].name) : QObject::tr("(no camera)");
    if (cut.blend > 0.0) name += QObject::tr(" (blend %1 s)").arg(cut.blend, 0, 'g', 3);
    return name;
}

QString EventLabel(const AnimationAsset& asset, const AnimationTrack& track, size_t index)
{
    switch (track.kind) {
    case AnimationTrackKind::CameraCut: return index < track.cuts.size() ? CutLabel(asset, track.cuts[index]) : QString();
    case AnimationTrackKind::Event: return index < track.events.size() ? QString::fromStdString(track.events[index].function) : QString();
    case AnimationTrackKind::CharacterClip: return index < track.clips.size() ? QString::fromStdString(track.clips[index].clip) : QString();
    case AnimationTrackKind::Effect:
        if (index >= track.effects.size()) return {};
        return track.effects[index].action == EffectAction::Play ? QObject::tr("Play")
               : track.effects[index].action == EffectAction::Stop ? QObject::tr("Stop") : QObject::tr("Burst");
    case AnimationTrackKind::Discrete:
        if (index >= track.discrete.size()) return {};
        return track.discrete[index].text.empty() ? QString::number(track.discrete[index].value) : QString::fromStdString(track.discrete[index].text);
    default: return {};
    }
}

} // namespace

bool IsDirectorTrack(const AnimationTrack& t)
{
    return t.kind == AnimationTrackKind::CameraCut || t.kind == AnimationTrackKind::Audio || t.kind == AnimationTrackKind::Title ||
           t.kind == AnimationTrackKind::Shots;
}

namespace {

// The asset to draw: the live copy while a drag is under way, else the document's.
const AnimationAsset& Shown(const SequencerDocument* doc, const std::optional<AnimationAsset>& live)
{
    return live ? *live : doc->Asset();
}

} // namespace

// ── Layout ──────────────────────────────────────────────────────────────────

SequencerLayout::SequencerLayout(SequencerDocument* document, QObject* parent)
    : QObject(parent)
    , m_document(document)
{
    connect(document, &SequencerDocument::assetChanged, this, [this]() { Rebuild(); });
    connect(document, &SequencerDocument::opened, this, [this]() {
        m_expanded.clear();
        m_collapsed.clear();
        m_scrollY = 0;
        Rebuild();
    });
}

QString SequencerLayout::TrackName(const AnimationTrack& track) const
{
    QString name;
    switch (track.kind) {
    case AnimationTrackKind::Event: name = tr("Events"); break;
    case AnimationTrackKind::Effect: name = tr("Effects"); break;
    case AnimationTrackKind::CharacterClip: name = tr("Character clips"); break;
    case AnimationTrackKind::Clips: name = tr("Clips"); break;
    case AnimationTrackKind::CameraCut: name = tr("Camera cuts"); break;
    case AnimationTrackKind::Audio: name = tr("Audio"); break;
    case AnimationTrackKind::Title: name = tr("Titles"); break;
    case AnimationTrackKind::Shots: name = tr("Shots"); break;
    case AnimationTrackKind::Motion:
        name = track.motion.kind == MotionKind::LookAt  ? tr("Look At")
             : track.motion.kind == MotionKind::Orbit   ? tr("Orbit")
             : track.motion.kind == MotionKind::Chase   ? tr("Chase")
                                                        : tr("Follow Path");
        break;
    default:
        if (const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(track.property)) {
            name = QString::fromStdString(p->displayName);
            if (p->component != "Transform") name = QString::fromStdString(p->component) + QStringLiteral(" ") + name;
        } else {
            name = QString::fromStdString(track.property) + tr(" (unknown)");
        }
    }
    if (!track.name.empty()) name = QString::fromStdString(track.name);
    if (!track.childPath.empty()) name = QString::fromStdString(track.childPath) + QStringLiteral(" › ") + name;
    return name;
}

QColor SequencerLayout::TrackColour(const AnimationTrack& track) const
{
    if (track.colour) return QColor::fromRgb(track.colour);
    switch (track.kind) {
    case AnimationTrackKind::Event: return QColor(0xe8, 0xc5, 0x47);
    case AnimationTrackKind::Effect: return QColor(0xa9, 0x56, 0xd0);
    case AnimationTrackKind::CharacterClip: return QColor(0x6c, 0x9b, 0xe8);
    case AnimationTrackKind::Clips: return QColor(0x9a, 0x7c, 0xe8);
    case AnimationTrackKind::CameraCut: return QColor(0x5f, 0x9b, 0xe8);
    case AnimationTrackKind::Audio: return QColor(0x3f, 0xa8, 0x6a);
    case AnimationTrackKind::Title: return QColor(0xd8, 0xd0, 0xb8);
    case AnimationTrackKind::Shots: return QColor(0xe0, 0x8a, 0x4a);
    case AnimationTrackKind::Motion: return QColor(0xf0, 0xa5, 0x40);
    case AnimationTrackKind::Rotation: return QColor(0x3f, 0xb8, 0xb0);
    case AnimationTrackKind::Discrete: return QColor(0xb0, 0xb0, 0xb0);
    default: break;
    }
    const std::string& p = track.property;
    if (p.rfind("Transform.", 0) == 0) return QColor(0x4c, 0xc0, 0x8a);
    if (p.rfind("Light.", 0) == 0) return QColor(0xf0, 0xb4, 0x4a);
    if (p.rfind("Camera.", 0) == 0) return QColor(0x5f, 0x9b, 0xe8);
    if (p.rfind("Material.", 0) == 0) return QColor(0xe0, 0x7a, 0xb8);
    return QColor(0x9a, 0xa5, 0xb8);
}

void SequencerLayout::Rebuild()
{
    m_rows.clear();
    const AnimationAsset& asset = m_document->Asset();
    if (!m_document->IsOpen()) {
        emit changed();
        return;
    }
    Scene* scene = m_document->GetScene();
    const QString filter = m_filter.trimmed();
    auto trackRow = [&](uint32_t slot, uint32_t t, std::vector<SequencerRow>& out, const QString& groupLabel) {
        const AnimationTrack& track = asset.tracks[t];
        const QString name = TrackName(track);
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive) && !groupLabel.contains(filter, Qt::CaseInsensitive)) return;
        SequencerRow row;
        row.kind = SequencerRow::Kind::Track;
        row.slot = slot;
        row.track = t;
        row.label = track.group.empty() ? name : QString::fromStdString(track.group) + QStringLiteral(" / ") + name;
        if (track.kind == AnimationTrackKind::Rotation) row.detail = track.rotationMode == RotationMode::Smooth ? tr("Smooth") : tr("Spin");
        const std::vector<int> lanes = AnimationEdit::Lanes(track);
        row.lane = lanes.size() == 1 ? lanes.front() : -1; // -1: every lane at once
        out.push_back(row);
        if (lanes.size() > 1 && Expanded(t)) {
            for (int lane : lanes) {
                SequencerRow laneRow = row;
                laneRow.kind = SequencerRow::Kind::Lane;
                laneRow.lane = lane;
                laneRow.label = LaneName(track, lane);
                laneRow.detail.clear();
                out.push_back(laneRow);
            }
        }
    };
    {
        // Cuts, sound, titles and shots belong to the sequence, not to any one object.
        SequencerRow director;
        director.kind = SequencerRow::Kind::Binding;
        director.slot = kDirectorSlot;
        director.label = tr("Cinematic");
        if (asset.letterbox > 0.0f) director.detail = tr("letterbox %1:1").arg(asset.letterbox, 0, 'g', 3);
        std::vector<SequencerRow> tracks;
        for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
            if (IsDirectorTrack(asset.tracks[t])) trackRow(kDirectorSlot, t, tracks, director.label);
        }
        if (!tracks.empty()) {
            m_rows.push_back(director);
            if (!Collapsed(kDirectorSlot)) m_rows.insert(m_rows.end(), tracks.begin(), tracks.end());
        }
    }
    for (uint32_t slot = 0; slot < asset.SlotCount(); ++slot) {
        SequencerRow binding;
        binding.kind = SequencerRow::Kind::Binding;
        binding.slot = slot;
        const entt::entity bound = m_document->SlotEntity(slot);
        binding.missing = bound == entt::null;
        if (asset.kind == AnimationAssetKind::Clip || (slot < asset.bindings.size() && asset.bindings[slot].self)) {
            binding.label = tr("This object");
        } else {
            binding.label = QString::fromStdString(asset.bindings[slot].name);
        }
        if (binding.missing) {
            binding.detail = tr("missing - right-click to bind");
        } else if (scene) {
            const auto* tag = scene->GetRegistry().try_get<TagComponent>(bound);
            if (tag && QString::fromStdString(tag->tag) != binding.label) binding.detail = QString::fromStdString(tag->tag);
        }
        std::vector<SequencerRow> tracks;
        for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
            if (asset.tracks[t].slot == slot && !IsDirectorTrack(asset.tracks[t])) trackRow(slot, t, tracks, binding.label);
        }
        if (!filter.isEmpty() && tracks.empty()) continue;
        m_rows.push_back(binding);
        if (!Collapsed(slot)) m_rows.insert(m_rows.end(), tracks.begin(), tracks.end());
    }
    m_scrollY = std::clamp(m_scrollY, 0, std::max(0, ContentHeight() - RowHeight()));
    emit changed();
}

void SequencerLayout::SetView(double start, double pixelsPerSecond)
{
    m_pps = std::clamp(pixelsPerSecond, 4.0, 4000.0);
    m_start = std::max(-1.0, start);
    emit changed();
}

void SequencerLayout::ZoomAt(double time, double factor)
{
    const double pps = std::clamp(m_pps * factor, 4.0, 4000.0);
    // Keep `time` under the cursor.
    const double offset = (time - m_start) * m_pps;
    SetView(time - offset / pps, pps);
}

void SequencerLayout::FrameRange(double from, double to, int width)
{
    if (to <= from) to = from + 1.0;
    const double pps = (std::max(width, 100) - 40) / (to - from);
    SetView(from - 20.0 / pps, pps);
}

void SequencerLayout::SetScrollY(int y)
{
    m_scrollY = std::clamp(y, 0, std::max(0, ContentHeight() - RowHeight()));
    emit changed();
}

int SequencerLayout::RowAt(int y) const
{
    const int row = (y + m_scrollY) / RowHeight();
    return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
}

void SequencerLayout::SetExpanded(uint32_t track, bool expanded)
{
    if (expanded) m_expanded.insert(track); else m_expanded.erase(track);
    Rebuild();
}

void SequencerLayout::SetCollapsed(uint32_t slot, bool collapsed)
{
    if (collapsed) m_collapsed.insert(slot); else m_collapsed.erase(slot);
    Rebuild();
}

void SequencerLayout::SetFilter(const QString& filter)
{
    m_filter = filter;
    Rebuild();
}

void SequencerLayout::SetAdvanced(bool advanced)
{
    m_advanced = advanced;
    emit changed();
}

// ── Time widgets ────────────────────────────────────────────────────────────

SequencerTimeWidget::SequencerTimeWidget(SequencerLayout* layout, QWidget* parent)
    : QWidget(parent)
    , m_layout(layout)
    , m_doc(layout->Document())
{
    setMouseTracking(true);
    connect(layout, &SequencerLayout::changed, this, qOverload<>(&QWidget::update));
    connect(m_doc, &SequencerDocument::timeChanged, this, qOverload<>(&QWidget::update));
    connect(m_doc, &SequencerDocument::selectionChanged, this, qOverload<>(&QWidget::update));
    connect(m_doc, &SequencerDocument::stateChanged, this, qOverload<>(&QWidget::update));
}

double SequencerTimeWidget::TimeAt(double x) const
{
    return m_layout->ViewStart() + x / m_layout->PixelsPerSecond();
}

double SequencerTimeWidget::XAt(double time) const
{
    return (time - m_layout->ViewStart()) * m_layout->PixelsPerSecond();
}

void SequencerTimeWidget::wheelEvent(QWheelEvent* event)
{
    const double steps = event->angleDelta().y() / 120.0;
    if (event->modifiers() & Qt::ControlModifier) {
        m_layout->ZoomAt(TimeAt(event->position().x()), std::pow(1.2, steps));
    } else if (event->modifiers() & Qt::ShiftModifier || event->angleDelta().x() != 0) {
        const double dx = event->angleDelta().x() != 0 ? event->angleDelta().x() / 120.0 : steps;
        m_layout->SetView(m_layout->ViewStart() - dx * 60.0 / m_layout->PixelsPerSecond(), m_layout->PixelsPerSecond());
    } else {
        m_layout->SetScrollY(m_layout->ScrollY() - static_cast<int>(steps * m_layout->RowHeight() * 2));
    }
    event->accept();
}

bool SequencerTimeWidget::PanEvent(QMouseEvent* event)
{
    if (event->type() == QEvent::MouseButtonPress &&
        (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && event->modifiers() & Qt::AltModifier &&
                                                 event->modifiers() & Qt::ShiftModifier))) {
        m_panFrom = event->pos();
        m_panStart = m_layout->ViewStart();
        setCursor(Qt::ClosedHandCursor);
        return true;
    }
    if (m_panFrom && event->type() == QEvent::MouseMove) {
        m_layout->SetView(m_panStart - (event->pos().x() - m_panFrom->x()) / m_layout->PixelsPerSecond(), m_layout->PixelsPerSecond());
        return true;
    }
    if (m_panFrom && event->type() == QEvent::MouseButtonRelease) {
        m_panFrom.reset();
        unsetCursor();
        return true;
    }
    return false;
}

void SequencerTimeWidget::DrawTimeGrid(QPainter& p, bool labels) const
{
    const double fps = m_doc->FrameRate();
    const double pps = m_layout->PixelsPerSecond();
    // Major step: a round number of seconds (or frames) at least 70 px apart.
    static const double steps[] = {1.0 / 120, 1.0 / 60, 1.0 / 30, 1.0 / 12, 0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300};
    double major = 1.0;
    for (double s : steps) {
        major = m_doc->ShowFrames() ? std::max(s, 1.0 / fps) : s;
        if (major * pps >= 70.0) break;
    }
    const double minor = major / 5.0;
    const double first = std::floor(TimeAt(0) / minor) * minor;
    const QPalette& pal = palette();
    for (double t = first; XAt(t) < width(); t += minor) {
        const double x = XAt(t);
        const bool isMajor = std::fabs(std::remainder(t, major)) < minor * 0.25;
        p.setPen(isMajor ? pal.color(QPalette::Mid) : pal.color(QPalette::Midlight).darker(160));
        if (labels) {
            p.drawLine(QPointF(x, height() - (isMajor ? 10 : 5)), QPointF(x, height()));
            if (isMajor && t >= -1e-9) {
                p.setPen(pal.color(QPalette::Text));
                const QString text = m_doc->ShowFrames() ? QString::number(std::lround(t * fps))
                                                         : (major < 1.0 ? QString::number(t, 'f', 2) : QString::number(t, 'g', 6) + QStringLiteral("s"));
                p.drawText(QPointF(x + 3, height() - 12), text);
            }
        } else if (isMajor || minor * pps > 14.0) {
            p.drawLine(QPointF(x, 0), QPointF(x, height()));
        }
    }
    // Past the end of the sequence is shaded.
    const double end = XAt(m_doc->Duration());
    if (end < width()) p.fillRect(QRectF(end, 0, width() - end, height()), QColor(0, 0, 0, 50));
    const double start = XAt(0.0);
    if (start > 0) p.fillRect(QRectF(0, 0, start, height()), QColor(0, 0, 0, 50));
}

void SequencerTimeWidget::DrawPlayhead(QPainter& p) const
{
    const double x = XAt(m_doc->Time());
    p.setPen(QPen(m_doc->AutoKey() ? kRecording : kPlayhead, 2));
    p.drawLine(QPointF(x, 0), QPointF(x, height()));
}

SequencerRuler::SequencerRuler(SequencerLayout* layout, QWidget* parent)
    : SequencerTimeWidget(layout, parent)
{
    setMinimumHeight(28);
    setCursor(Qt::IBeamCursor);
    setMouseTracking(true);
    setToolTip(tr("Click or drag to move the playhead; drag the end bar to change the sequence's length. Ctrl+wheel zooms; "
                  "middle-drag pans."));
}

bool SequencerRuler::NearEnd(int x) const
{
    return m_doc->IsOpen() && std::abs(XAt(m_doc->Duration()) - x) <= 5;
}

void SequencerRuler::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), palette().color(QPalette::Window).darker(115));
    DrawTimeGrid(p, true);
    const AnimationAsset& asset = m_doc->Asset();
    // The playback range, when one is set: shaded outside, with brackets at its ends.
    if (asset.rangeEnd > asset.rangeStart) {
        const double a = XAt(asset.rangeStart), b = XAt(asset.rangeEnd);
        p.fillRect(QRectF(0, 0, std::max(0.0, a), height()), QColor(0, 0, 0, 90));
        p.fillRect(QRectF(b, 0, std::max(0.0, width() - b), height()), QColor(0, 0, 0, 90));
        p.setPen(QPen(QColor(0x6c, 0xc8, 0x6a), 2));
        p.drawLine(QPointF(a, 0), QPointF(a, height()));
        p.drawLine(QPointF(b, 0), QPointF(b, height()));
    }
    // Markers: a flag and a name.
    for (const AnimationMarker& m : asset.markers) {
        const double x = XAt(m.time);
        if (x < -100 || x > width() + 10) continue;
        QPolygonF flag;
        flag << QPointF(x, 2) << QPointF(x + 8, 6) << QPointF(x, 10);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x5f, 0x9b, 0xe8));
        p.drawPolygon(flag);
        p.setPen(QColor(0x9f, 0xc4, 0xf5));
        p.drawLine(QPointF(x, 2), QPointF(x, height()));
        p.drawText(QPointF(x + 10, 11), QString::fromStdString(m.name));
    }
    // The sequence's end: a bar with a grip, dragged to change the length.
    if (m_doc->IsOpen()) {
        const double ex = XAt(m_draggingEnd ? m_endPreview : m_doc->Duration());
        const QColor endColour(0xe8, 0x87, 0x3a);
        p.setPen(QPen(endColour, 2));
        p.drawLine(QPointF(ex, 0), QPointF(ex, height()));
        p.setPen(Qt::NoPen);
        p.setBrush(endColour);
        p.drawRect(QRectF(ex - 4, height() - 12, 8, 12));
        if (m_draggingEnd) {
            p.setPen(endColour);
            p.drawText(QPointF(ex + 6, height() - 2),
                       m_doc->ShowFrames() ? tr("%1 f").arg(std::lround(m_endPreview * m_doc->FrameRate()))
                                           : tr("%1 s").arg(m_endPreview, 0, 'f', 2));
        }
    }
    const double x = XAt(m_doc->Time());
    const QColor head = m_doc->AutoKey() ? kRecording : kPlayhead;
    QPolygonF tab;
    tab << QPointF(x - 6, 0) << QPointF(x + 6, 0) << QPointF(x + 6, 9) << QPointF(x, 15) << QPointF(x - 6, 9);
    p.setPen(Qt::NoPen);
    p.setBrush(head);
    p.drawPolygon(tab);
    p.setPen(QPen(head, 2));
    p.drawLine(QPointF(x, 15), QPointF(x, height()));
}

int SequencerRuler::MarkerAt(int x) const
{
    const auto& markers = m_doc->Asset().markers;
    for (int i = 0; i < static_cast<int>(markers.size()); ++i) {
        if (std::abs(XAt(markers[i].time) - x) <= 5) return i;
    }
    return -1;
}

void SequencerRuler::mouseDoubleClickEvent(QMouseEvent* event)
{
    const int marker = MarkerAt(event->pos().x());
    if (marker < 0) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Marker"), tr("Name"), QLineEdit::Normal,
                                               QString::fromStdString(m_doc->Asset().markers[marker].name), &ok);
    if (ok) m_doc->Edit(tr("Rename marker"), [&](AnimationAsset& a) { a.markers[marker].name = name.toStdString(); return true; });
}

void SequencerRuler::contextMenuEvent(QContextMenuEvent* event)
{
    const double time = m_doc->SnapTime(TimeAt(event->pos().x()));
    const int marker = MarkerAt(event->pos().x());
    QMenu menu(this);
    menu.addAction(tr("Add Marker Here"), this, [this, time]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Marker"), tr("Name"), QLineEdit::Normal, tr("Marker"), &ok);
        if (!ok) return;
        m_doc->Edit(tr("Add marker"), [&](AnimationAsset& a) {
            a.markers.push_back({time, name.toStdString()});
            std::sort(a.markers.begin(), a.markers.end(), [](const AnimationMarker& x, const AnimationMarker& y) { return x.time < y.time; });
            return true;
        });
    });
    if (marker >= 0) {
        menu.addAction(tr("Remove Marker"), this, [this, marker]() {
            m_doc->Edit(tr("Remove marker"), [&](AnimationAsset& a) { a.markers.erase(a.markers.begin() + marker); return true; });
        });
    }
    menu.addSeparator();
    menu.addAction(tr("Play From Here (Range Start)"), this, [this, time]() {
        m_doc->Edit(tr("Range start"), [&](AnimationAsset& a) {
            a.rangeStart = time;
            if (a.rangeEnd <= a.rangeStart) a.rangeEnd = std::max(time + 1.0, m_doc->Duration());
            return true;
        });
    });
    menu.addAction(tr("Play To Here (Range End)"), this, [this, time]() {
        m_doc->Edit(tr("Range end"), [&](AnimationAsset& a) {
            a.rangeEnd = time;
            if (a.rangeStart >= a.rangeEnd) a.rangeStart = 0.0;
            return true;
        });
    });
    menu.addAction(tr("Clear Range"), this, [this]() {
        m_doc->Edit(tr("Clear range"), [&](AnimationAsset& a) { a.rangeStart = a.rangeEnd = 0.0; return true; });
    })->setEnabled(m_doc->Asset().rangeEnd > m_doc->Asset().rangeStart);
    menu.exec(event->globalPos());
}

void SequencerRuler::mousePressEvent(QMouseEvent* event)
{
    if (PanEvent(event)) return;
    if (event->button() == Qt::LeftButton && NearEnd(event->pos().x())) {
        m_draggingEnd = true;
        m_endPreview = m_doc->Duration();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        m_scrubbing = true;
        m_doc->SetPlaying(false);
        m_doc->SetTime(m_doc->SnapTime(TimeAt(event->pos().x())));
    }
}

void SequencerRuler::mouseMoveEvent(QMouseEvent* event)
{
    if (PanEvent(event)) return;
    if (m_draggingEnd) {
        m_endPreview = std::max(1.0 / m_doc->FrameRate(), m_doc->SnapTime(TimeAt(event->pos().x())));
        update();
        return;
    }
    if (m_scrubbing) m_doc->SetTime(m_doc->SnapTime(TimeAt(event->pos().x())));
    else setCursor(NearEnd(event->pos().x()) ? Qt::SizeHorCursor : Qt::IBeamCursor);
}

void SequencerRuler::mouseReleaseEvent(QMouseEvent* event)
{
    if (PanEvent(event)) return;
    if (m_draggingEnd) {
        m_draggingEnd = false;
        m_doc->SetDuration(m_endPreview);
        update();
    }
    m_scrubbing = false;
}

// ── Track list ──────────────────────────────────────────────────────────────

SequencerTrackList::SequencerTrackList(SequencerLayout* layout, QWidget* parent)
    : QWidget(parent)
    , m_layout(layout)
    , m_doc(layout->Document())
{
    setMinimumWidth(200);
    setMouseTracking(true);
    connect(layout, &SequencerLayout::changed, this, qOverload<>(&QWidget::update));
    connect(m_doc, &SequencerDocument::selectionChanged, this, qOverload<>(&QWidget::update));
    connect(m_doc, &SequencerDocument::timeChanged, this, qOverload<>(&QWidget::update));
}

SequencerTrackList::Button SequencerTrackList::ButtonAt(const SequencerRow& row, int x) const
{
    if (row.kind == SequencerRow::Kind::Binding) return x < 18 ? Button::Expand : Button::None;
    if (row.kind == SequencerRow::Kind::Lane) return Button::None;
    if (x >= 14 && x < 28) return Button::Expand;
    const int right = width() - 4;
    const int index = (right - x) / kButtonWidth;
    if (x > right || index >= kTrackButtons) return Button::None;
    static const Button order[] = {Button::Key, Button::Lock, Button::Solo, Button::Mute};
    return order[index];
}

void SequencerTrackList::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette& pal = palette();
    p.fillRect(rect(), pal.color(QPalette::Base));
    const AnimationAsset& asset = m_doc->Asset();
    const int h = m_layout->RowHeight();
    const auto& rows = m_layout->Rows();
    if (rows.empty()) {
        p.setPen(pal.color(QPalette::PlaceholderText));
        p.drawText(rect().adjusted(10, 10, -10, -10), Qt::AlignTop | Qt::TextWordWrap,
                   m_doc->IsOpen() ? tr("No keys yet.\n\nTo add keys: select an object, move the playhead, and press "
                                        "◆ Key on the toolbar (or K). Or click a diamond beside a property in the "
                                        "Inspector, or turn on Auto Key and just move the object.")
                                   : tr("Select an object with a Timeline, or press Create Sequence."));
        return;
    }
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const int y = i * h - m_layout->ScrollY();
        if (y + h < 0 || y > height()) continue;
        const SequencerRow& row = rows[i];
        const QRect r(0, y, width(), h);
        if (row.kind == SequencerRow::Kind::Binding) {
            p.fillRect(r, pal.color(QPalette::Window));
            p.setPen(pal.color(QPalette::Text));
            const bool collapsed = m_layout->Collapsed(row.slot);
            p.drawText(QRect(4, y, 14, h), Qt::AlignCenter, collapsed ? QStringLiteral("▸") : QStringLiteral("▾"));
            QFont bold = font();
            bold.setBold(true);
            p.setFont(bold);
            p.setPen(row.missing ? kMissing : pal.color(QPalette::Text));
            p.drawText(QRect(20, y, width() - 24, h), Qt::AlignVCenter | Qt::AlignLeft, row.label);
            p.setFont(font());
            if (!row.detail.isEmpty()) {
                const int labelWidth = QFontMetrics(bold).horizontalAdvance(row.label);
                p.setPen(row.missing ? kMissing : pal.color(QPalette::PlaceholderText));
                p.drawText(QRect(26 + labelWidth, y, width() - 30 - labelWidth, h), Qt::AlignVCenter | Qt::AlignLeft,
                           QFontMetrics(font()).elidedText(row.detail, Qt::ElideRight, width() - 30 - labelWidth));
            }
            continue;
        }
        const AnimationTrack& track = asset.tracks[row.track];
        const bool selected = m_doc->SelectedTracks().count(row.track) > 0 && row.kind == SequencerRow::Kind::Track;
        if (selected) p.fillRect(r, pal.color(QPalette::Highlight).darker(150));
        const QColor colour = m_layout->TrackColour(track);
        if (row.kind == SequencerRow::Kind::Lane) {
            const QColor lane = kLaneColours[std::clamp(row.lane, 0, 3)];
            p.fillRect(QRect(26, y + 5, 3, h - 10), lane);
            p.setPen(pal.color(QPalette::PlaceholderText));
            p.drawText(QRect(36, y, width() - 40, h), Qt::AlignVCenter, row.label);
            continue;
        }
        p.fillRect(QRect(8, y + 3, 3, h - 6), colour);
        if (AnimationEdit::Lanes(track).size() > 1) {
            p.setPen(pal.color(QPalette::Text));
            p.drawText(QRect(14, y, 14, h), Qt::AlignCenter,
                       m_layout->Expanded(row.track) ? QStringLiteral("▾") : QStringLiteral("▸"));
        }
        const int buttonsLeft = width() - 4 - kTrackButtons * kButtonWidth;
        p.setPen(track.muted ? pal.color(QPalette::PlaceholderText) : pal.color(QPalette::Text));
        QString label = row.label;
        if (!row.detail.isEmpty()) label += QStringLiteral("  · ") + row.detail;
        p.drawText(QRect(30, y, buttonsLeft - 32, h), Qt::AlignVCenter | Qt::AlignLeft,
                   QFontMetrics(font()).elidedText(label, Qt::ElideRight, buttonsLeft - 32));
        // Mute, solo, lock and key-at-playhead toggles.
        struct Toggle { QString text; bool on; QColor colour; QString tip; };
        const bool keyHere = AnimationEdit::HasKeyAt(track, m_doc->Time());
        const Toggle toggles[] = {
            {QStringLiteral("M"), track.muted, QColor(0xc0, 0x60, 0x60), tr("Mute")},
            {QStringLiteral("S"), track.solo, QColor(0xe8, 0xc5, 0x47), tr("Solo")},
            {QStringLiteral("L"), track.locked, QColor(0x8a, 0x9a, 0xb0), tr("Lock")},
            {QStringLiteral("◆"), keyHere, kPlayhead, tr("Key")}};
        for (int b = 0; b < kTrackButtons; ++b) {
            const QRect br(buttonsLeft + b * kButtonWidth, y + 3, kButtonWidth - 2, h - 6);
            p.setPen(Qt::NoPen);
            p.setBrush(toggles[b].on ? toggles[b].colour : pal.color(QPalette::Button));
            p.drawRoundedRect(br, 3, 3);
            p.setPen(toggles[b].on ? QColor(20, 20, 20) : pal.color(QPalette::ButtonText));
            p.drawText(br, Qt::AlignCenter, toggles[b].text);
        }
    }
}

void SequencerTrackList::mousePressEvent(QMouseEvent* event)
{
    const int index = m_layout->RowAt(event->pos().y());
    if (index < 0) {
        m_doc->SetSelectedTracks({});
        return;
    }
    const SequencerRow row = m_layout->Rows()[index];
    const Button button = ButtonAt(row, event->pos().x());
    if (row.kind == SequencerRow::Kind::Binding) {
        if (button == Button::Expand || event->button() == Qt::LeftButton) {
            if (button == Button::Expand) {
                m_layout->SetCollapsed(row.slot, !m_layout->Collapsed(row.slot));
            } else if (onSelectEntity && !row.missing && row.slot != kDirectorSlot) {
                onSelectEntity(m_doc->SlotEntity(row.slot));
            }
        }
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    const uint32_t track = row.track;
    auto toggle = [&](const QString& label, auto field) {
        m_doc->Edit(label, [&](AnimationAsset& asset) {
            bool& value = asset.tracks[track].*field;
            value = !value;
            return true;
        });
    };
    switch (button) {
    case Button::Expand: m_layout->SetExpanded(track, !m_layout->Expanded(track)); return;
    case Button::Mute: toggle(tr("Mute track"), &AnimationTrack::muted); return;
    case Button::Solo: toggle(tr("Solo track"), &AnimationTrack::solo); return;
    case Button::Lock: toggle(tr("Lock track"), &AnimationTrack::locked); return;
    case Button::Key: {
        const AnimationTrack& t = m_doc->Asset().tracks[track];
        const entt::entity entity = m_doc->SlotEntity(t.slot);
        if (entity != entt::null && t.childPath.empty() && !t.property.empty()) m_doc->ToggleKey(entity, t.property);
        return;
    }
    default: break;
    }
    std::set<uint32_t> tracks = (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ? m_doc->SelectedTracks() : std::set<uint32_t>{};
    if (event->modifiers() & Qt::ControlModifier && tracks.count(track)) tracks.erase(track); else tracks.insert(track);
    m_doc->SetSelectedTracks(tracks);
}

void SequencerTrackList::mouseDoubleClickEvent(QMouseEvent* event)
{
    const int index = m_layout->RowAt(event->pos().y());
    if (index < 0) return;
    const SequencerRow& row = m_layout->Rows()[index];
    if (row.kind == SequencerRow::Kind::Track && AnimationEdit::Lanes(m_doc->Asset().tracks[row.track]).size() > 1) {
        m_layout->SetExpanded(row.track, !m_layout->Expanded(row.track));
    }
}

void SequencerTrackList::wheelEvent(QWheelEvent* event)
{
    m_layout->SetScrollY(m_layout->ScrollY() - event->angleDelta().y() / 120 * m_layout->RowHeight() * 2);
}

void SequencerTrackList::contextMenuEvent(QContextMenuEvent* event)
{
    const int index = m_layout->RowAt(event->pos().y());
    if (index < 0) return;
    const SequencerRow& row = m_layout->Rows()[index];
    if (row.kind == SequencerRow::Kind::Binding) {
        if (row.slot != kDirectorSlot) ShowBindingMenu(row.slot, event->globalPos());
    } else {
        ShowTrackMenu(row.track, event->globalPos());
    }
}

void SequencerTrackList::ShowTrackMenu(uint32_t track, const QPoint& global)
{
    const AnimationTrack& t = m_doc->Asset().tracks[track];
    QMenu menu(this);
    if (t.kind == AnimationTrackKind::Rotation) {
        QAction* smooth = menu.addAction(tr("Smooth turns (shortest way)"));
        smooth->setCheckable(true);
        smooth->setChecked(t.rotationMode == RotationMode::Smooth);
        QAction* spin = menu.addAction(tr("Spin (turn as typed, multi-turn)"));
        spin->setCheckable(true);
        spin->setChecked(t.rotationMode == RotationMode::Spin);
        connect(smooth, &QAction::triggered, this, [this, track]() {
            m_doc->Edit(tr("Smooth rotation"), [&](AnimationAsset& a) { a.tracks[track].rotationMode = RotationMode::Smooth; return true; });
        });
        connect(spin, &QAction::triggered, this, [this, track]() {
            m_doc->Edit(tr("Spin rotation"), [&](AnimationAsset& a) { a.tracks[track].rotationMode = RotationMode::Spin; return true; });
        });
        menu.addSeparator();
    }
    if (t.kind == AnimationTrackKind::Property && t.property == "Transform.position") {
        // Turn along the keyed path (a car round a bend, a ship round a planet) instead of keeping its rotation.
        QAction* face = menu.addAction(tr("Face the Way It Moves"));
        face->setCheckable(true);
        face->setChecked(t.faceTravel);
        connect(face, &QAction::toggled, this, [this, track](bool on) {
            m_doc->Edit(on ? tr("Face the way it moves") : tr("Keep its own rotation"), [&](AnimationAsset& a) {
                a.tracks[track].faceTravel = on;
                return true;
            });
        });
        menu.addSeparator();
    }
    menu.addAction(tr("Rename..."), this, [this, track]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename track"), tr("Name (empty uses the property's name)"),
                                                   QLineEdit::Normal, QString::fromStdString(m_doc->Asset().tracks[track].name), &ok);
        if (ok) m_doc->Edit(tr("Rename track"), [&](AnimationAsset& a) { a.tracks[track].name = name.toStdString(); return true; });
    });
    menu.addAction(tr("Group..."), this, [this, track]() {
        bool ok = false;
        const QString group = QInputDialog::getText(this, tr("Track group"), tr("Group name (empty for none)"), QLineEdit::Normal,
                                                    QString::fromStdString(m_doc->Asset().tracks[track].group), &ok);
        if (!ok) return;
        const std::set<uint32_t> tracks = m_doc->SelectedTracks().count(track) ? m_doc->SelectedTracks() : std::set<uint32_t>{track};
        m_doc->Edit(tr("Group tracks"), [&](AnimationAsset& a) {
            for (uint32_t i : tracks) a.tracks[i].group = group.toStdString();
            return true;
        });
    });
    menu.addAction(tr("Colour..."), this, [this, track]() {
        const QColor colour = QColorDialog::getColor(m_layout->TrackColour(m_doc->Asset().tracks[track]), this, tr("Track colour"));
        if (colour.isValid()) {
            m_doc->Edit(tr("Track colour"), [&](AnimationAsset& a) { a.tracks[track].colour = colour.rgb() & 0xffffff; return true; });
        }
    });
    const bool curves = t.kind == AnimationTrackKind::Property || t.kind == AnimationTrackKind::Rotation;
    if (curves) {
        const float smoothing = AnimationEdit::Smoothing(t);
        menu.addAction(smoothing > 0.0f ? tr("Smoothing (%1%)...").arg(std::lround(smoothing)) : tr("Smoothing..."), this, [this, track]() {
            AskSmoothing(this, m_doc, m_doc->SelectedTracks().count(track) ? m_doc->SelectedTracks() : std::set<uint32_t>{track});
        });
        // Modifiers: live motion on top of the keys, on every channel of the track.
        QMenu* modifiers = menu.addMenu(tr("Modifiers"));
        auto add = [this, track](const QString& label, CurveModifier m, const QString& amountPrompt) {
            bool ok = false;
            m.amount = static_cast<float>(QInputDialog::getDouble(this, label, amountPrompt, m.amount, -1e6, 1e6, 3, &ok));
            if (!ok) return;
            if (m.type != CurveModifierType::Drift) {
                const QString freq = m.type == CurveModifierType::Stepped ? tr("Steps per second") : tr("Frequency (per second)");
                m.frequency = static_cast<float>(QInputDialog::getDouble(this, label, freq, m.frequency, 0.01, 240.0, 2, &ok));
                if (!ok) return;
            }
            m_doc->Edit(label, [&](AnimationAsset& a) {
                for (AnimationCurve& c : a.tracks[track].curves) {
                    if (!c.keys.empty()) c.modifiers.push_back(m);
                }
                return true;
            });
        };
        modifiers->addAction(tr("Noise..."), this, [add]() { add(tr("Noise"), {CurveModifierType::Noise, 0.2f, 2.0f, 0.0f, 0.5f}, tr("How far it wanders")); });
        modifiers->addAction(tr("Oscillate..."), this, [add]() { add(tr("Oscillate"), {CurveModifierType::Oscillate, 0.5f, 0.5f, 0.0f, 0.5f}, tr("How far it swings")); });
        modifiers->addAction(tr("Drift..."), this, [add]() { add(tr("Drift"), {CurveModifierType::Drift, 0.1f, 1.0f, 0.0f, 0.5f}, tr("Change per second")); });
        modifiers->addAction(tr("Stepped..."), this, [add]() { add(tr("Stepped"), {CurveModifierType::Stepped, 0.0f, 12.0f, 0.0f, 0.5f}, tr("(no amount; press OK)")); });
        modifiers->addAction(tr("Spring..."), this, [add]() { add(tr("Spring"), {CurveModifierType::Spring, 0.0f, 2.0f, 0.0f, 0.35f}, tr("(no amount; press OK)")); });
        const bool any = std::any_of(t.curves.begin(), t.curves.end(), [](const AnimationCurve& c) { return !c.modifiers.empty(); });
        modifiers->addSeparator();
        modifiers->addAction(tr("Bake to Keys"), this, [this, track]() { m_doc->BakeTrackModifiers(track); })->setEnabled(any);
        modifiers->addAction(tr("Remove All"), this, [this, track]() {
            m_doc->Edit(tr("Remove modifiers"), [&](AnimationAsset& a) {
                for (AnimationCurve& c : a.tracks[track].curves) c.modifiers.clear();
                return true;
            });
        })->setEnabled(any);
        menu.addSeparator();
    }
    if (t.kind == AnimationTrackKind::Motion) {
        const MotionSettings m = t.motion;
        auto change = [this, track](const QString& label, const std::function<void(MotionSettings&)>& fn) {
            m_doc->Edit(label, [&](AnimationAsset& a) {
                fn(a.tracks[track].motion);
                return true;
            });
        };
        auto number = [this, change](const QString& title, const QString& prompt, double value, double lo, double hi,
                                     const std::function<void(MotionSettings&, float)>& set) {
            bool ok = false;
            const double v = QInputDialog::getDouble(this, title, prompt, value, lo, hi, 3, &ok);
            if (ok) change(title, [&](MotionSettings& s) { set(s, static_cast<float>(v)); });
        };
        QAction* orient = menu.addAction(m.kind == MotionKind::Orbit ? tr("Face the Centre") : tr("Face the Way It Goes"));
        orient->setCheckable(true);
        orient->setChecked(m.orient);
        connect(orient, &QAction::toggled, this, [change](bool on) { change(tr("Motion facing"), [on](MotionSettings& s) { s.orient = on; }); });
        if (m.kind == MotionKind::FollowPath) {
            menu.addAction(tr("Banking..."), this, [=]() {
                number(tr("Banking"), tr("How far it leans into turns, 0 to 1"), m.bank, 0.0, 1.0, [](MotionSettings& s, float v) { s.bank = v; });
            });
            menu.addAction(tr("Look Ahead..."), this, [=]() {
                number(tr("Look ahead"), tr("How far along the path it faces (0.05 is 5% ahead)"), m.lookAhead, 0.0, 0.5,
                       [](MotionSettings& s, float v) { s.lookAhead = v; });
            });
            QAction* loop = menu.addAction(tr("Loop Around the Path"));
            loop->setCheckable(true);
            loop->setChecked(m.loop);
            connect(loop, &QAction::toggled, this, [change](bool on) { change(tr("Path loop"), [on](MotionSettings& s) { s.loop = on; }); });
            QAction* world = menu.addAction(tr("World Space (off: the path's own space)"));
            world->setCheckable(true);
            world->setChecked(m.world);
            connect(world, &QAction::toggled, this, [change](bool on) { change(tr("Path space"), [on](MotionSettings& s) { s.world = on; }); });
        }
        if (m.kind == MotionKind::Orbit) {
            menu.addAction(tr("Radius and Height..."), this, [=]() {
                number(tr("Orbit radius"), tr("Metres from the centre"), m.radius, 0.0, 1e6, [](MotionSettings& s, float v) { s.radius = v; });
                number(tr("Orbit height"), tr("Metres above the centre"), m.height, -1e6, 1e6, [](MotionSettings& s, float v) { s.height = v; });
            });
        }
        menu.addAction(tr("Offset..."), this, [=]() {
            number(tr("Offset along"), tr("Metres along the path (or added to the target's position, X)"), m.offset[0], -1e6, 1e6,
                   [](MotionSettings& s, float v) { s.offset[0] = v; });
            number(tr("Offset up"), tr("Metres up"), m.offset[1], -1e6, 1e6, [](MotionSettings& s, float v) { s.offset[1] = v; });
            number(tr("Offset across"), tr("Metres to the side"), m.offset[2], -1e6, 1e6, [](MotionSettings& s, float v) { s.offset[2] = v; });
        });
        menu.addAction(tr("Bake to Keys"), this, [this, track]() { m_doc->BakeMotionTrack(track); })
            ->setToolTip(tr("Turn the motion into position and rotation keys you can edit"));
        menu.addSeparator();
    }
    if (t.kind != AnimationTrackKind::Clips && onMakeClip) {
        menu.addAction(tr("Make Reusable Clip from Selected Tracks..."), this, [this, track]() {
            if (!m_doc->SelectedTracks().count(track)) m_doc->SetSelectedTracks({track});
            onMakeClip();
        });
    }
    menu.addSeparator();
    menu.addAction(tr("Delete track"), this, [this, track]() {
        m_doc->SetSelectedKeys({});
        m_doc->SetSelectedTracks({track});
        m_doc->DeleteSelection();
    });
    menu.exec(global);
}

void SequencerTrackList::ShowBindingMenu(uint32_t slot, const QPoint& global)
{
    const AnimationAsset& asset = m_doc->Asset();
    QMenu menu(this);
    const entt::entity selection = m_doc->EditorSelection();
    Scene* scene = m_doc->GetScene();
    const bool canBind = asset.kind == AnimationAssetKind::Sequence && slot < asset.bindings.size() && scene &&
                         scene->GetRegistry().valid(selection);
    QAction* bind = menu.addAction(tr("Bind to the selected object"));
    bind->setEnabled(canBind);
    connect(bind, &QAction::triggered, this, [this, slot, selection, scene]() {
        m_doc->Edit(tr("Rebind"), [&](AnimationAsset& a) {
            Entity e(selection, scene);
            BindingSlot& b = a.bindings[slot];
            b.self = selection == m_doc->Owner();
            b.stableId = b.self ? 0 : scene->EnsureStableId(e);
            b.path.clear();
            for (Entity p = e; p; p = scene->GetParent(p)) {
                const std::string name = p.HasComponent<TagComponent>() ? p.GetComponent<TagComponent>().tag : std::string();
                b.path = b.path.empty() ? name : name + "/" + b.path;
            }
            return true;
        });
    });
    if (m_doc->GetSource() == SequencerDocument::Source::File && canBind) {
        // A shared sequence keeps its own bindings; this scene can bind the slot its own way.
        menu.addAction(tr("Bind in this scene only"), this, [this, slot, selection, scene]() {
            TimelineComponent* timeline = m_doc->Timeline();
            if (!timeline) return;
            BindingSlot o = m_doc->Asset().bindings[slot];
            o.self = selection == m_doc->Owner();
            o.stableId = o.self ? 0 : scene->EnsureStableId(Entity(selection, scene));
            o.path.clear();
            m_doc->Edit(tr("Bind in this scene"), [&](AnimationAsset&) {
                auto& overrides = m_doc->Timeline()->bindingOverrides;
                overrides.erase(std::remove_if(overrides.begin(), overrides.end(), [&](const BindingSlot& b) { return b.name == o.name; }),
                                overrides.end());
                overrides.push_back(o);
                return true;
            });
        });
    }
    menu.addAction(tr("Rename slot..."), this, [this, slot]() {
        if (slot >= m_doc->Asset().bindings.size()) return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename slot"), tr("Name"), QLineEdit::Normal,
                                                   QString::fromStdString(m_doc->Asset().bindings[slot].name), &ok);
        if (ok && !name.isEmpty()) m_doc->Edit(tr("Rename slot"), [&](AnimationAsset& a) { a.bindings[slot].name = name.toStdString(); return true; });
    }) ->setEnabled(slot < asset.bindings.size());
    menu.exec(global);
}

// ── Dope Sheet and Sequence view ────────────────────────────────────────────

SequencerKeyView::SequencerKeyView(SequencerLayout* layout, Mode mode, QWidget* parent)
    : SequencerTimeWidget(layout, parent)
    , m_mode(mode)
{
    setFocusPolicy(Qt::ClickFocus);
    setToolTip(mode == Mode::DopeSheet
                   ? tr("Drag keys to move them (snapped to frames; hold Shift to turn snapping off). Drag empty space to "
                        "select. Alt+drag the selection's ends to retime it. Double-click a track to key it at that time.")
                   : tr("Each bar spans a track's keys: drag it to move the track in time, drag an end to retime it."));
}

std::vector<KeyRef> SequencerKeyView::KeysOfRow(const SequencerRow& row) const
{
    std::vector<KeyRef> keys;
    const AnimationAsset& asset = m_doc->Asset();
    auto addTrack = [&](uint32_t t, int onlyLane) {
        for (int lane : AnimationEdit::Lanes(asset.tracks[t])) {
            if (onlyLane >= 0 && lane != onlyLane) continue;
            const size_t n = AnimationEdit::LaneTimes(asset.tracks[t], lane).size();
            for (size_t i = 0; i < n; ++i) keys.push_back({t, lane, i});
        }
    };
    if (row.kind == SequencerRow::Kind::Binding) {
        for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
            const bool director = IsDirectorTrack(asset.tracks[t]);
            if (row.slot == kDirectorSlot ? director : !director && asset.tracks[t].slot == row.slot) addTrack(t, -1);
        }
    } else {
        addTrack(row.track, row.kind == SequencerRow::Kind::Lane ? row.lane : -1);
    }
    return keys;
}

void SequencerKeyView::DrawRowKeys(QPainter& p, const SequencerRow& row, int y) const
{
    const AnimationAsset& asset = m_doc->Asset();
    const int h = m_layout->RowHeight();
    const double cy = y + h / 2.0;
    const bool summary = row.kind == SequencerRow::Kind::Binding;
    double offset = 0.0;
    if (m_drag == Drag::Move && m_dragStarted) {
        const bool shift = QApplication::keyboardModifiers() & Qt::ShiftModifier;
        const double now = shift ? TimeAt(m_currentPos.x()) : m_doc->SnapTime(TimeAt(m_currentPos.x()));
        offset = now - (shift ? m_pressTime : m_doc->SnapTime(m_pressTime));
    }
    // Only keys in the visible time range (widened by a drag's offset) are visited: each lane is sorted, so a
    // binary search finds where the range starts.
    const double margin = 10.0 / m_layout->PixelsPerSecond() + std::fabs(offset);
    const double t0 = TimeAt(0) - margin, t1 = TimeAt(width()) + margin;
    std::vector<std::pair<double, KeyRef>> visible;
    auto visitLane = [&](uint32_t t, int lane) {
        const AnimationTrack& track = asset.tracks[t];
        auto take = [&](const auto& keys) {
            auto it = std::lower_bound(keys.begin(), keys.end(), t0, [](const auto& k, double time) { return k.time < time; });
            for (; it != keys.end() && it->time <= t1; ++it) visible.push_back({it->time, {t, lane, static_cast<size_t>(it - keys.begin())}});
        };
        if (AnimationEdit::IsCurveLane(track, lane)) {
            take(track.curves[lane].keys);
        } else {
            switch (track.kind) {
            case AnimationTrackKind::Discrete: take(track.discrete); break;
            case AnimationTrackKind::Event: take(track.events); break;
            case AnimationTrackKind::Effect: take(track.effects); break;
            case AnimationTrackKind::CharacterClip: take(track.clips); break;
            case AnimationTrackKind::CameraCut: take(track.cuts); break;
            case AnimationTrackKind::Audio: take(track.audio); break;
            case AnimationTrackKind::Title: take(track.titles); break;
            case AnimationTrackKind::Shots: take(track.sections); break;
            default: break;
            }
        }
    };
    if (summary) {
        for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
            const bool director = IsDirectorTrack(asset.tracks[t]);
            if (row.slot == kDirectorSlot ? !director : director || asset.tracks[t].slot != row.slot) continue;
            for (int lane : AnimationEdit::Lanes(asset.tracks[t])) visitLane(t, lane);
        }
    } else if (row.kind == SequencerRow::Kind::Lane) {
        visitLane(row.track, row.lane);
    } else {
        for (int lane : AnimationEdit::Lanes(asset.tracks[row.track])) visitLane(row.track, lane);
    }
    std::sort(visible.begin(), visible.end(), [](const auto& x, const auto& z) { return x.first < z.first; });

    // Unselected diamonds are stamped from a sprite drawn once per colour and shape, which is far cheaper than
    // filling thousands of antialiased polygons.
    const QColor base = summary ? palette().color(QPalette::Mid) : m_layout->TrackColour(asset.tracks[row.track]);
    const double r = summary ? 4.0 : 5.5;
    const bool anyKeysSelected = !m_doc->SelectedKeys().empty();
    const bool labels = row.kind == SequencerRow::Kind::Track && asset.tracks[row.track].kind != AnimationTrackKind::Property &&
                        asset.tracks[row.track].kind != AnimationTrackKind::Rotation;
    double lastX = -1e9;
    for (size_t i = 0; i < visible.size();) {
        // Keys at one time (a summary row's tracks and lanes) are one diamond.
        size_t j = i + 1;
        while (j < visible.size() && visible[j].first - visible[i].first <= 5e-4) ++j;
        bool selected = anyKeysSelected, anySelected = false;
        if (anyKeysSelected) {
            for (size_t k = i; k < j; ++k) {
                const bool s = m_doc->IsSelected(visible[k].second);
                selected &= s;
                anySelected |= s;
            }
        }
        const KeyRef first = visible[i].second;
        const double x = XAt(visible[i].first + (anySelected ? offset : 0.0));
        i = j;
        if (x < -10 || x > width() + 10) continue;
        // Diamonds closer than their own width would draw over each other: draw one (zoom in to see them all).
        if (!anySelected && x - lastX < 6.0) continue;
        lastX = x;
        const AnimationTrack& track = asset.tracks[first.track];
        const CurveInterpolation shape = KeyShape(track, first.lane, first.index);
        if (anySelected) {
            const QColor fill = selected ? QColor(255, 255, 255) : base.lighter(150);
            DrawDiamond(p, QPointF(x, cy), r, fill, selected ? kPlayhead : QColor(0, 0, 0, 170), shape);
        } else {
            const QPixmap& sprite = KeySprite(base, shape, r);
            const double half = sprite.width() / sprite.devicePixelRatio() / 2.0;
            p.drawPixmap(QPointF(x - half, cy - half), sprite);
        }
        if (labels) {
            p.setPen(palette().color(QPalette::Text));
            p.drawText(QPointF(x + 8, cy + 4), EventLabel(asset, track, first.index));
        }
    }
}

const QPixmap& SequencerKeyView::KeySprite(const QColor& fill, CurveInterpolation shape, double radius) const
{
    const qreal dpr = devicePixelRatioF();
    const QString key = QStringLiteral("%1/%2/%3/%4").arg(fill.rgba()).arg(static_cast<int>(shape)).arg(radius).arg(dpr);
    auto it = m_sprites.find(key);
    if (it != m_sprites.end()) return it->second;
    const int size = static_cast<int>(std::ceil(radius * 2 + 4));
    QPixmap sprite(static_cast<int>(size * dpr), static_cast<int>(size * dpr));
    sprite.setDevicePixelRatio(dpr);
    sprite.fill(Qt::transparent);
    QPainter sp(&sprite);
    sp.setRenderHint(QPainter::Antialiasing);
    DrawDiamond(sp, QPointF(size / 2.0, size / 2.0), radius, fill, QColor(0, 0, 0, 170), shape);
    sp.end();
    return m_sprites.emplace(key, std::move(sprite)).first->second;
}

void SequencerKeyView::DrawRowSpan(QPainter& p, const SequencerRow& row, int y) const
{
    const AnimationAsset& asset = m_doc->Asset();
    const int h = m_layout->RowHeight();
    if (row.kind != SequencerRow::Kind::Track) {
        if (row.kind == SequencerRow::Kind::Binding) DrawRowKeys(p, row, y);
        return;
    }
    const AnimationTrack& track = asset.tracks[row.track];
    if (IsBlockTrack(track)) {
        DrawSections(p, track, row.track, y);
        return;
    }
    double first = 0.0, last = 0.0;
    if (!track.KeyRange(first, last)) return;
    double a = first, b = last;
    const bool selected = m_doc->SelectedTracks().count(row.track) > 0;
    if (m_dragStarted && selected && (m_drag == Drag::Move || m_drag == Drag::Retime)) {
        const bool shift = QApplication::keyboardModifiers() & Qt::ShiftModifier;
        const double now = shift ? TimeAt(m_currentPos.x()) : m_doc->SnapTime(TimeAt(m_currentPos.x()));
        const double d = now - (shift ? m_pressTime : m_doc->SnapTime(m_pressTime));
        if (m_drag == Drag::Move) {
            a += d;
            b += d;
        } else if (m_span > 1e-6) {
            const double factor = std::max(0.01, (m_span + (m_pivot <= first + 1e-9 ? d : -d)) / m_span);
            a = m_pivot + (a - m_pivot) * factor;
            b = m_pivot + (b - m_pivot) * factor;
        }
    }
    const QColor colour = m_layout->TrackColour(track);
    QRectF bar(XAt(a), y + 3, std::max(6.0, XAt(b) - XAt(a)), h - 6);
    p.setPen(QPen(selected ? kPlayhead : colour.darker(150), selected ? 2 : 1));
    QColor fill = colour;
    fill.setAlpha(track.muted ? 50 : 140);
    p.setBrush(fill);
    p.drawRoundedRect(bar, 4, 4);
    // Keys as ticks, event-like keys labelled.
    p.setPen(QColor(0, 0, 0, 150));
    const double scale = (last - first) > 1e-9 ? (b - a) / (last - first) : 1.0;
    for (int lane : AnimationEdit::Lanes(track)) {
        const auto times = AnimationEdit::LaneTimes(track, lane);
        for (size_t i = 0; i < times.size(); ++i) {
            const double x = XAt(a + (times[i] - first) * scale);
            const bool picked = !selected && m_doc->IsSelected({row.track, lane, i});
            p.setPen(picked ? QPen(kPlayhead, 3) : QPen(QColor(0, 0, 0, 150)));
            p.drawLine(QPointF(x, y + 6), QPointF(x, y + h - 6));
            if (lane == kEventLane && track.kind != AnimationTrackKind::Discrete) {
                p.drawText(QPointF(x + 3, y + h - 7), EventLabel(asset, track, i));
            }
        }
    }
    p.setPen(palette().color(QPalette::BrightText));
    p.drawText(bar.adjusted(6, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, m_layout->TrackName(track));
}

void SequencerKeyView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette& pal = palette();
    p.fillRect(rect(), pal.color(QPalette::Base));
    const int h = m_layout->RowHeight();
    const auto& rows = m_layout->Rows();
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const int y = i * h - m_layout->ScrollY();
        if (y + h < 0 || y > height()) continue;
        if (rows[i].kind == SequencerRow::Kind::Binding) p.fillRect(QRect(0, y, width(), h), pal.color(QPalette::Window));
        else if (i % 2) p.fillRect(QRect(0, y, width(), h), pal.color(QPalette::AlternateBase));
        if (rows[i].kind != SequencerRow::Kind::Binding && m_doc->SelectedTracks().count(rows[i].track) && rows[i].kind == SequencerRow::Kind::Track) {
            QColor hl = pal.color(QPalette::Highlight);
            hl.setAlpha(40);
            p.fillRect(QRect(0, y, width(), h), hl);
        }
    }
    DrawTimeGrid(p, false);
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const int y = i * h - m_layout->ScrollY();
        if (y + h < 0 || y > height()) continue;
        if (m_mode == Mode::DopeSheet) DrawRowKeys(p, rows[i], y); else DrawRowSpan(p, rows[i], y);
    }
    if (m_drag == Drag::Marquee) {
        QColor fill = pal.color(QPalette::Highlight);
        fill.setAlpha(50);
        p.setPen(pal.color(QPalette::Highlight));
        p.setBrush(fill);
        p.drawRect(QRect(m_pressPos, m_currentPos).normalized());
    }
    DrawPlayhead(p);
}

// ── Clip sections ──────────────────────────────────────────────────────────

namespace {
QString SectionLabel(const AnimationSection& s)
{
    QString name = !s.name.empty() ? QString::fromStdString(s.name)
                   : !s.clipPath.empty() ? QFileInfo(QString::fromStdString(s.clipPath)).baseName() : QObject::tr("Clip");
    if (s.speed != 1.0) name += QStringLiteral("  \u00d7%1").arg(s.speed, 0, 'g', 3);
    if (s.blend == LayerBlend::Additive) name += QObject::tr("  (additive)");
    if (s.weight < 1.0f) name += QStringLiteral("  %1%").arg(std::lround(s.weight * 100.0f));
    return name;
}
} // namespace

AnimationSection SequencerKeyView::DraggedSection(const AnimationSection& base, double delta, bool retime) const
{
    AnimationSection s = base;
    switch (m_section->part) {
    case SectionPart::Body:
        s.time = std::max(0.0, base.time + delta);
        break;
    case SectionPart::Start: {
        // Trim the start: the clip keeps its place in time, the section starts later or earlier in it.
        const double d = std::clamp(delta, -base.time, base.length - 1.0 / m_doc->FrameRate());
        s.time = base.time + d;
        s.length = base.length - d;
        if (base.repeat) s.phase = std::max(0.0, base.phase + d * base.speed);
        else s.clipIn = std::max(0.0, base.clipIn + d * base.speed);
        break;
    }
    case SectionPart::End:
        s.length = std::max(1.0 / m_doc->FrameRate(), base.length + delta);
        // Alt retimes: the same part of the clip over the new length.
        if (retime) s.speed = base.speed * base.length / s.length;
        break;
    case SectionPart::BlendIn:
        s.blendIn = std::clamp(base.blendIn + delta, 0.0, base.length);
        break;
    case SectionPart::BlendOut:
        s.blendOut = std::clamp(base.blendOut - delta, 0.0, base.length);
        break;
    }
    return s;
}

void SequencerKeyView::DrawSections(QPainter& p, const AnimationTrack& track, uint32_t trackIndex, int y) const
{
    const int h = m_layout->RowHeight();
    const QColor colour = m_layout->TrackColour(track);
    for (size_t i = 0; i < BlockCount(track); ++i) {
        AnimationSection s = BlockOf(track, i);
        const bool dragging = m_drag == Drag::Section && m_dragStarted && m_section && m_section->track == trackIndex && m_section->index == i;
        if (dragging) {
            const bool shift = QApplication::keyboardModifiers() & Qt::ShiftModifier;
            const double now = shift ? TimeAt(m_currentPos.x()) : m_doc->SnapTime(TimeAt(m_currentPos.x()));
            s = DraggedSection(m_sectionBase, now - (shift ? m_pressTime : m_doc->SnapTime(m_pressTime)), m_sectionRetime);
        }
        const double a = XAt(s.time), b = XAt(s.End());
        if (b < -2 || a > width() + 2) continue;
        const QRectF block(a, y + 2, std::max(4.0, b - a), h - 4);
        QColor fill = colour;
        fill.setAlpha(s.muted ? 40 : static_cast<int>(90 + 110 * s.weight));
        const bool selected = m_doc->SelectedTracks().count(trackIndex) > 0;
        p.setPen(QPen(dragging || selected ? kPlayhead : colour.darker(160), dragging ? 2 : 1));
        p.setBrush(fill);
        p.drawRoundedRect(block, 3, 3);
        // Blend ramps: a slope at each end over its blend time.
        p.setPen(QPen(QColor(255, 255, 255, 170), 1.2));
        if (s.blendIn > 0.0) p.drawLine(QPointF(a, block.bottom()), QPointF(XAt(s.time + s.blendIn), block.top()));
        if (s.blendOut > 0.0) p.drawLine(QPointF(XAt(s.End() - s.blendOut), block.top()), QPointF(b, block.bottom()));
        if (track.kind == AnimationTrackKind::Audio) {
            // The sound's waveform from where it is trimmed in, so cuts and fades can be set by ear and eye.
            const Waveform& wave = WaveformOf(track.audio[i].sound);
            if (!wave.peaks.empty()) {
                p.setPen(QPen(QColor(0, 0, 0, 110), 1));
                const double mid = block.center().y(), half = block.height() * 0.42;
                const int x0 = static_cast<int>(std::max(0.0, a)), x1 = static_cast<int>(std::min<double>(width(), b));
                for (int x = x0; x < x1; x += 2) {
                    const double t0 = s.clipIn + (TimeAt(x) - s.time), t1 = s.clipIn + (TimeAt(x + 2) - s.time);
                    const size_t w0 = static_cast<size_t>(std::max(0.0, t0 / wave.window));
                    const size_t w1 = std::min(wave.peaks.size(), static_cast<size_t>(std::max(0.0, t1 / wave.window)) + 1);
                    float peak = 0.0f;
                    for (size_t w = w0; w < w1; ++w) peak = std::max(peak, wave.peaks[w]);
                    p.drawLine(QPointF(x, mid - peak * half), QPointF(x, mid + peak * half));
                }
            }
        }
        // Where a repeating section starts its clip again.
        std::shared_ptr<const AnimationAsset> hold = s.clip;
        if (!hold && !s.clipPath.empty() && (track.kind == AnimationTrackKind::Clips || track.kind == AnimationTrackKind::Shots)) {
            hold = AnimationLibrary::Load(s.clipPath);
        }
        if (s.repeat && hold) {
            const double period = (ClipLength(*hold) - s.clipIn) / std::max(1e-3, s.speed);
            if (period > 1e-3 && period * m_layout->PixelsPerSecond() > 6.0) {
                p.setPen(QPen(QColor(0, 0, 0, 120), 1, Qt::DashLine));
                const double firstLoop = s.time + (period - std::fmod(s.phase / std::max(1e-3, s.speed), period));
                for (double t = firstLoop; t < s.End() - 1e-6; t += period) p.drawLine(QPointF(XAt(t), block.top() + 3), QPointF(XAt(t), block.bottom() - 3));
            }
        }
        QString label = track.kind == AnimationTrackKind::Audio || track.kind == AnimationTrackKind::Title ? QString::fromStdString(s.name)
                                                                                                             : SectionLabel(s);
        if (s.repeat) label += tr("  \u27f3");
        if (track.kind == AnimationTrackKind::Shots && s.takes.size() > 1) {
            const auto take = std::find(s.takes.begin(), s.takes.end(), s.clipPath);
            label += tr("  take %1/%2").arg(take == s.takes.end() ? 0 : static_cast<int>(take - s.takes.begin()) + 1).arg(s.takes.size());
        }
        if (track.kind == AnimationTrackKind::Audio && track.audio[i].master) label = tr("\u23f1 ") + label;
        p.setPen(palette().color(QPalette::BrightText));
        p.drawText(block.adjusted(6, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                   QFontMetrics(font()).elidedText(label, Qt::ElideRight, std::max(0, static_cast<int>(block.width()) - 10)));
    }
}

std::optional<SequencerKeyView::SectionHit> SequencerKeyView::SectionAt(const QPoint& pos) const
{
    const int index = m_layout->RowAt(pos.y());
    if (index < 0) return std::nullopt;
    const SequencerRow& row = m_layout->Rows()[index];
    if (row.kind != SequencerRow::Kind::Track) return std::nullopt;
    const AnimationTrack& track = m_doc->Asset().tracks[row.track];
    if (!IsBlockTrack(track)) return std::nullopt;
    const int rowTop = index * m_layout->RowHeight() - m_layout->ScrollY();
    const bool upper = pos.y() < rowTop + m_layout->RowHeight() / 2;
    for (size_t i = BlockCount(track); i-- > 0;) {
        const AnimationSection s = BlockOf(track, i);
        const double a = XAt(s.time), b = XAt(s.End());
        if (pos.x() < a - 4 || pos.x() > b + 4) continue;
        SectionHit hit{row.track, i, SectionPart::Body};
        // Top corners set the blend times (at the blend's end), the edges trim, the rest moves.
        if (upper && std::abs(pos.x() - XAt(s.time + s.blendIn)) <= 5 && b - a > 24) hit.part = SectionPart::BlendIn;
        else if (upper && std::abs(pos.x() - XAt(s.End() - s.blendOut)) <= 5 && b - a > 24) hit.part = SectionPart::BlendOut;
        else if (pos.x() <= a + 5) hit.part = SectionPart::Start;
        else if (pos.x() >= b - 5) hit.part = SectionPart::End;
        return hit;
    }
    return std::nullopt;
}

bool SequencerKeyView::SplitAtPlayhead()
{
    const AnimationAsset& asset = m_doc->Asset();
    const double time = m_doc->SnapTime(m_doc->Time());
    for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
        const AnimationTrack& track = asset.tracks[t];
        if (!IsBlockTrack(track) || track.locked) continue;
        if (!m_doc->SelectedTracks().empty() && !m_doc->SelectedTracks().count(t)) continue;
        for (size_t i = 0; i < BlockCount(track); ++i) {
            const AnimationSection s = BlockOf(track, i);
            if (time <= s.time + 1e-4 || time >= s.End() - 1e-4) continue;
            if (track.kind == AnimationTrackKind::Audio) {
                return m_doc->Edit(tr("Split sound"), [&](AnimationAsset& a) {
                    auto& list = a.tracks[t].audio;
                    AudioSection second = list[i];
                    second.time = time;
                    second.length = list[i].End() - time;
                    second.trimIn = list[i].trimIn + (time - list[i].time);
                    second.fadeIn = 0.0;
                    list[i].length = time - list[i].time;
                    list[i].fadeOut = 0.0;
                    list.insert(list.begin() + static_cast<std::ptrdiff_t>(i) + 1, second);
                    return true;
                });
            }
            if (track.kind == AnimationTrackKind::Title) {
                return m_doc->Edit(tr("Split title"), [&](AnimationAsset& a) {
                    auto& list = a.tracks[t].titles;
                    TitleSection second = list[i];
                    second.time = time;
                    second.length = list[i].End() - time;
                    list[i].length = time - list[i].time;
                    list.insert(list.begin() + static_cast<std::ptrdiff_t>(i) + 1, second);
                    return true;
                });
            }
            return m_doc->Edit(tr("Split clip"), [&](AnimationAsset& a) { return AnimationEdit::SplitSection(a, t, i, time); });
        }
    }
    emit m_doc->message(tr("Put the playhead over a clip to split it."));
    return false;
}

void SequencerKeyView::ShowSectionMenu(const SectionHit& hit, const QPoint& global)
{
    const AnimationTrackKind kind = m_doc->Asset().tracks[hit.track].kind;
    if (kind == AnimationTrackKind::Audio || kind == AnimationTrackKind::Title) {
        ShowMediaMenu(hit, global);
        return;
    }
    const AnimationSection s = m_doc->Asset().tracks[hit.track].sections[hit.index];
    auto change = [this, hit](const QString& label, const std::function<void(AnimationSection&)>& fn) {
        m_doc->Edit(label, [&](AnimationAsset& a) {
            fn(a.tracks[hit.track].sections[hit.index]);
            return true;
        });
    };
    QMenu menu(this);
    menu.addAction(tr("Split at Playhead\tS"), this, [this]() { SplitAtPlayhead(); });
    QAction* repeat = menu.addAction(tr("Repeat to Fill"));
    repeat->setCheckable(true);
    repeat->setChecked(s.repeat);
    connect(repeat, &QAction::toggled, this, [change](bool on) { change(tr("Repeat clip"), [on](AnimationSection& x) { x.repeat = on; }); });
    QMenu* blend = menu.addMenu(tr("Blend"));
    QAction* over = blend->addAction(tr("Override (replace what is under it)"));
    over->setCheckable(true);
    over->setChecked(s.blend == LayerBlend::Override);
    connect(over, &QAction::triggered, this, [change]() { change(tr("Clip blend"), [](AnimationSection& x) { x.blend = LayerBlend::Override; }); });
    QAction* add = blend->addAction(tr("Additive (add its motion on top)"));
    add->setCheckable(true);
    add->setChecked(s.blend == LayerBlend::Additive);
    connect(add, &QAction::triggered, this, [change]() { change(tr("Clip blend"), [](AnimationSection& x) { x.blend = LayerBlend::Additive; }); });
    auto number = [this, change](const QString& title, const QString& prompt, double value, double lo, double hi, int decimals,
                                 const std::function<void(AnimationSection&, double)>& set) {
        bool ok = false;
        const double v = QInputDialog::getDouble(this, title, prompt, value, lo, hi, decimals, &ok);
        if (ok) change(title, [&](AnimationSection& x) { set(x, v); });
    };
    menu.addAction(tr("Weight..."), this, [=]() {
        number(tr("Clip weight"), tr("How strongly it applies, 0 to 1"), s.weight, 0.0, 1.0, 2,
               [](AnimationSection& x, double v) { x.weight = static_cast<float>(v); });
    });
    menu.addAction(tr("Speed..."), this, [=]() {
        number(tr("Clip speed"), tr("2 plays it twice as fast; the clip's length on the track changes to match"), s.speed, 0.01, 100.0, 3,
               [](AnimationSection& x, double v) {
                   x.length = x.length * x.speed / v;
                   x.speed = v;
               });
    });
    menu.addAction(tr("Blend In and Out..."), this, [=]() {
        number(tr("Blend in"), tr("Seconds to fade in"), s.blendIn, 0.0, s.length, 3, [](AnimationSection& x, double v) { x.blendIn = v; });
        number(tr("Blend out"), tr("Seconds to fade out"), s.blendOut, 0.0, s.length, 3, [](AnimationSection& x, double v) { x.blendOut = v; });
    });
    menu.addAction(tr("Rename..."), this, [=]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Clip name"), tr("Name"), QLineEdit::Normal, QString::fromStdString(s.name), &ok);
        if (ok) change(tr("Rename clip"), [&](AnimationSection& x) { x.name = name.toStdString(); });
    });
    QAction* mute = menu.addAction(tr("Mute"));
    mute->setCheckable(true);
    mute->setChecked(s.muted);
    connect(mute, &QAction::toggled, this, [change](bool on) { change(tr("Mute clip"), [on](AnimationSection& x) { x.muted = on; }); });
    if (kind == AnimationTrackKind::Shots) {
        // Alternate takes: other versions of the shot, one in use.
        menu.addSeparator();
        QMenu* takes = menu.addMenu(tr("Takes"));
        std::vector<std::string> all = s.takes;
        if (!s.clipPath.empty() && std::find(all.begin(), all.end(), s.clipPath) == all.end()) all.insert(all.begin(), s.clipPath);
        for (size_t i = 0; i < all.size(); ++i) {
            QAction* take = takes->addAction(tr("Take %1: %2").arg(i + 1).arg(QFileInfo(QString::fromStdString(all[i])).baseName()));
            take->setCheckable(true);
            take->setChecked(all[i] == s.clipPath);
            const std::string path = all[i];
            connect(take, &QAction::triggered, this, [change, all, path]() {
                change(tr("Use take"), [&](AnimationSection& x) {
                    x.takes = all;
                    x.clipPath = path;
                    x.clip.reset();
                });
            });
        }
        takes->addSeparator();
        takes->addAction(tr("Add Take from File..."), this, [this, change, all]() {
            if (!onChooseAnimationFile) return;
            const QString path = onChooseAnimationFile(tr("Shot take"), true);
            if (path.isEmpty()) return;
            change(tr("Add take"), [&](AnimationSection& x) {
                x.takes = all;
                x.takes.push_back(path.toStdString());
                x.clipPath = path.toStdString();
                x.clip.reset();
            });
        });
        if (!s.clipPath.empty() && onEnterShot) menu.addAction(tr("Edit Shot"), this, [this, hit]() { onEnterShot(hit.track, hit.index); });
    }
    menu.addSeparator();
    menu.addAction(tr("Remove"), this, [this, hit]() {
        m_doc->Edit(tr("Remove clip"), [&](AnimationAsset& a) {
            auto& sections = a.tracks[hit.track].sections;
            sections.erase(sections.begin() + static_cast<std::ptrdiff_t>(hit.index));
            return true;
        });
    });
    menu.exec(global);
}

void SequencerKeyView::ShowMediaMenu(const SectionHit& hit, const QPoint& global)
{
    const AnimationTrack& track = m_doc->Asset().tracks[hit.track];
    const bool audio = track.kind == AnimationTrackKind::Audio;
    const AudioSection sound = audio ? track.audio[hit.index] : AudioSection{};
    const TitleSection title = audio ? TitleSection{} : track.titles[hit.index];
    auto changeSound = [this, hit](const QString& label, const std::function<void(AudioSection&)>& fn) {
        m_doc->Edit(label, [&](AnimationAsset& a) {
            fn(a.tracks[hit.track].audio[hit.index]);
            return true;
        });
    };
    auto changeTitle = [this, hit](const QString& label, const std::function<void(TitleSection&)>& fn) {
        m_doc->Edit(label, [&](AnimationAsset& a) {
            fn(a.tracks[hit.track].titles[hit.index]);
            return true;
        });
    };
    auto number = [this](const QString& title, const QString& prompt, double value, double lo, double hi, int decimals, double& out) {
        bool ok = false;
        out = QInputDialog::getDouble(this, title, prompt, value, lo, hi, decimals, &ok);
        return ok;
    };
    auto text = [this](const QString& title, const QString& prompt, const std::string& value, std::string& out) {
        bool ok = false;
        const QString t = QInputDialog::getMultiLineText(this, title, prompt, QString::fromStdString(value), &ok);
        out = t.toStdString();
        return ok;
    };
    QMenu menu(this);
    menu.addAction(tr("Split at Playhead\tS"), this, [this]() { SplitAtPlayhead(); });
    if (audio) {
        menu.addAction(tr("Sound File..."), this, [=]() {
            if (!onChooseSoundFile) return;
            const QString path = onChooseSoundFile();
            if (!path.isEmpty()) changeSound(tr("Change sound"), [&](AudioSection& x) { x.sound = path.toStdString(); });
        });
        menu.addAction(tr("Volume..."), this, [=]() {
            double v = 0.0;
            if (number(tr("Volume"), tr("1 is as recorded"), sound.volume, 0.0, 4.0, 2, v)) {
                changeSound(tr("Sound volume"), [&](AudioSection& x) { x.volume = static_cast<float>(v); });
            }
        });
        menu.addAction(tr("Fade In and Out..."), this, [=]() {
            double in = 0.0, out = 0.0;
            if (number(tr("Fade in"), tr("Seconds"), sound.fadeIn, 0.0, sound.length, 2, in) &&
                number(tr("Fade out"), tr("Seconds"), sound.fadeOut, 0.0, sound.length, 2, out)) {
                changeSound(tr("Sound fades"), [&](AudioSection& x) { x.fadeIn = in; x.fadeOut = out; });
            }
        });
        menu.addAction(tr("Subtitle..."), this, [=]() {
            std::string line, speaker;
            if (!text(tr("Subtitle"), tr("Shown while the sound plays (empty for none)"), sound.subtitle, line)) return;
            bool ok = false;
            speaker = QInputDialog::getText(this, tr("Speaker"), tr("Who says it (empty for no name)"), QLineEdit::Normal,
                                            QString::fromStdString(sound.speaker), &ok).toStdString();
            if (!ok) speaker = sound.speaker;
            changeSound(tr("Subtitle"), [&](AudioSection& x) { x.subtitle = line; x.speaker = speaker; });
        });
        QMenu* bus = menu.addMenu(tr("Bus"));
        for (const std::string& name : AudioEngine::BusNames()) {
            QAction* a = bus->addAction(QString::fromStdString(name));
            a->setCheckable(true);
            a->setChecked(sound.bus == name);
            connect(a, &QAction::triggered, this, [=]() { changeSound(tr("Sound bus"), [&](AudioSection& x) { x.bus = name; }); });
        }
        QAction* master = menu.addAction(tr("Picture Follows This Sound (master clock)"));
        master->setCheckable(true);
        master->setChecked(sound.master);
        connect(master, &QAction::toggled, this, [=](bool on) { changeSound(tr("Master clock"), [&](AudioSection& x) { x.master = on; }); });
        QAction* mute = menu.addAction(tr("Mute"));
        mute->setCheckable(true);
        mute->setChecked(sound.muted);
        connect(mute, &QAction::toggled, this, [=](bool on) { changeSound(tr("Mute sound"), [&](AudioSection& x) { x.muted = on; }); });
    } else {
        menu.addAction(tr("Text..."), this, [=]() {
            std::string t;
            if (text(tr("Title text"), tr("Text (several lines allowed)"), title.text, t)) changeTitle(tr("Title text"), [&](TitleSection& x) { x.text = t; });
        });
        QMenu* style = menu.addMenu(tr("Style"));
        const std::pair<QString, TitleStyle> styles[] = {{tr("Title"), TitleStyle::Title}, {tr("Subtitle"), TitleStyle::Subtitle},
                                                         {tr("Credits"), TitleStyle::Credits}, {tr("Lower third"), TitleStyle::LowerThird},
                                                         {tr("Caption"), TitleStyle::Caption}};
        for (const auto& [name, value] : styles) {
            QAction* a = style->addAction(name);
            a->setCheckable(true);
            a->setChecked(title.style == value);
            const TitleStyle chosen = value;
            connect(a, &QAction::triggered, this, [=]() { changeTitle(tr("Title style"), [&](TitleSection& x) { x.style = chosen; }); });
        }
        menu.addAction(tr("Size..."), this, [=]() {
            double v = 0.0;
            if (number(tr("Title size"), tr("Points on a 1080-line picture (0 uses the style's)"), title.size, 0.0, 400.0, 0, v)) {
                changeTitle(tr("Title size"), [&](TitleSection& x) { x.size = static_cast<float>(v); });
            }
        });
        menu.addAction(tr("Position..."), this, [=]() {
            double x = 0.0, y = 0.0;
            if (number(tr("Across"), tr("0 is the left edge, 1 the right (-1 uses the style's)"), title.x, -1.0, 1.0, 3, x) &&
                number(tr("Down"), tr("0 is the top, 1 the bottom (-1 uses the style's)"), title.y, -1.0, 1.0, 3, y)) {
                changeTitle(tr("Title position"), [&](TitleSection& t) { t.x = static_cast<float>(x); t.y = static_cast<float>(y); });
            }
        });
        menu.addAction(tr("Colour..."), this, [=]() {
            const QColor start(static_cast<int>(title.colour >> 24), static_cast<int>((title.colour >> 16) & 0xFF),
                               static_cast<int>((title.colour >> 8) & 0xFF), static_cast<int>(title.colour & 0xFF));
            const QColor c = QColorDialog::getColor(start, this, tr("Title colour"), QColorDialog::ShowAlphaChannel);
            if (c.isValid()) {
                const uint32_t rgba = (static_cast<uint32_t>(c.red()) << 24) | (static_cast<uint32_t>(c.green()) << 16) |
                                      (static_cast<uint32_t>(c.blue()) << 8) | static_cast<uint32_t>(c.alpha());
                changeTitle(tr("Title colour"), [&](TitleSection& x) { x.colour = rgba; });
            }
        });
        menu.addAction(tr("Fade In and Out..."), this, [=]() {
            double in = 0.0, out = 0.0;
            if (number(tr("Fade in"), tr("Seconds"), title.fadeIn, 0.0, title.length, 2, in) &&
                number(tr("Fade out"), tr("Seconds"), title.fadeOut, 0.0, title.length, 2, out)) {
                changeTitle(tr("Title fades"), [&](TitleSection& x) { x.fadeIn = in; x.fadeOut = out; });
            }
        });
        QAction* mute = menu.addAction(tr("Mute"));
        mute->setCheckable(true);
        mute->setChecked(title.muted);
        connect(mute, &QAction::toggled, this, [=](bool on) { changeTitle(tr("Mute title"), [&](TitleSection& x) { x.muted = on; }); });
    }
    menu.addSeparator();
    menu.addAction(tr("Remove"), this, [this, hit, audio]() {
        m_doc->Edit(audio ? tr("Remove sound") : tr("Remove title"), [&](AnimationAsset& a) {
            AnimationTrack& t = a.tracks[hit.track];
            if (audio) t.audio.erase(t.audio.begin() + static_cast<std::ptrdiff_t>(hit.index));
            else t.titles.erase(t.titles.begin() + static_cast<std::ptrdiff_t>(hit.index));
            return true;
        });
    });
    menu.exec(global);
}

std::optional<SequencerKeyView::Hit> SequencerKeyView::HitAt(const QPoint& pos, bool keysOnly) const
{
    const int index = m_layout->RowAt(pos.y());
    if (index < 0) return std::nullopt;
    const SequencerRow& row = m_layout->Rows()[index];
    const AnimationAsset& asset = m_doc->Asset();
    if (!keysOnly && m_mode == Mode::Sequence && row.kind == SequencerRow::Kind::Track) {
        double first = 0.0, last = 0.0;
        if (!asset.tracks[row.track].KeyRange(first, last)) return std::nullopt;
        const double a = XAt(first), b = std::max(XAt(last), a + 6.0);
        if (pos.x() < a - 4 || pos.x() > b + 4) return std::nullopt;
        Hit hit;
        hit.keys = KeysOfRow(row);
        hit.part = pos.x() <= a + 5 && b - a > 14 ? Hit::Part::SpanStart : pos.x() >= b - 5 && b - a > 14 ? Hit::Part::SpanEnd : Hit::Part::Span;
        hit.time = TimeAt(pos.x());
        return hit;
    }
    std::optional<Hit> best;
    double bestDistance = 7.0;
    for (const KeyRef& k : KeysOfRow(row)) {
        const double t = AnimationEdit::LaneTimes(asset.tracks[k.track], k.lane)[k.index];
        const double d = std::fabs(XAt(t) - pos.x());
        if (d < bestDistance - 0.01) {
            bestDistance = d;
            best = Hit{{k}, Hit::Part::Key, t};
        } else if (best && std::fabs(d - bestDistance) < 0.01 && std::fabs(best->time - t) < 5e-4) {
            best->keys.push_back(k); // every key at that time on a summary row
        }
    }
    return best;
}

std::vector<KeyRef> SequencerKeyView::KeysInRect(const QRect& rect) const
{
    std::vector<KeyRef> keys;
    const auto& rows = m_layout->Rows();
    const AnimationAsset& asset = m_doc->Asset();
    const double t0 = TimeAt(rect.left()), t1 = TimeAt(rect.right());
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const int y = i * m_layout->RowHeight() - m_layout->ScrollY() + m_layout->RowHeight() / 2;
        if (y < rect.top() || y > rect.bottom()) continue;
        for (const KeyRef& k : KeysOfRow(rows[i])) {
            const double t = AnimationEdit::LaneTimes(asset.tracks[k.track], k.lane)[k.index];
            if (t >= t0 && t <= t1 && std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(k);
        }
    }
    return keys;
}

void SequencerKeyView::mousePressEvent(QMouseEvent* event)
{
    if (PanEvent(event)) return;
    if (event->button() != Qt::LeftButton) return;
    m_pressPos = m_currentPos = event->pos();
    m_pressTime = TimeAt(event->pos().x());
    m_dragStarted = false;
    m_tickHit.reset();
    if (m_mode == Mode::Sequence) {
        if (const auto section = SectionAt(event->pos())) {
            m_doc->SetSelectedTracks({section->track});
            if (m_doc->Asset().tracks[section->track].locked) return;
            m_section = section;
            m_sectionBase = BlockOf(m_doc->Asset().tracks[section->track], section->index);
            m_sectionRetime = event->modifiers() & Qt::AltModifier;
            m_drag = Drag::Section;
            return;
        }
    }
    const auto hit = HitAt(event->pos());
    const bool additive = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    if (!hit) {
        m_drag = Drag::Marquee;
        if (!additive) m_doc->SetSelectedKeys({});
        if (m_mode == Mode::Sequence && !additive) m_doc->SetSelectedTracks({});
        return;
    }
    if (m_mode == Mode::Sequence) {
        if (!additive && hit->part != Hit::Part::Key) m_tickHit = HitAt(event->pos(), true);
        const uint32_t track = hit->keys.empty() ? 0 : hit->keys.front().track;
        std::set<uint32_t> tracks = additive ? m_doc->SelectedTracks() : std::set<uint32_t>{};
        if (!m_doc->SelectedTracks().count(track) || additive) tracks.insert(track);
        else tracks = m_doc->SelectedTracks();
        m_doc->SetSelectedTracks(tracks);
        std::vector<KeyRef> keys;
        for (uint32_t t : tracks) {
            SequencerRow row;
            row.kind = SequencerRow::Kind::Track;
            row.track = t;
            const auto k = KeysOfRow(row);
            keys.insert(keys.end(), k.begin(), k.end());
        }
        m_doc->SetSelectedKeys(keys);
        double first = 1e30, last = -1e30;
        for (uint32_t t : tracks) {
            double a = 0.0, b = 0.0;
            if (m_doc->Asset().tracks[t].KeyRange(a, b)) {
                first = std::min(first, a);
                last = std::max(last, b);
            }
        }
        m_drag = hit->part == Hit::Part::Span ? Drag::Move : Drag::Retime;
        m_pivot = hit->part == Hit::Part::SpanEnd ? first : last;
        m_span = last - first;
        m_dragKeys = keys;
        return;
    }
    std::vector<KeyRef> selection = m_doc->SelectedKeys();
    const bool allSelected = std::all_of(hit->keys.begin(), hit->keys.end(), [&](const KeyRef& k) { return m_doc->IsSelected(k); });
    if (event->modifiers() & Qt::ControlModifier && allSelected) {
        for (const KeyRef& k : hit->keys) selection.erase(std::remove(selection.begin(), selection.end(), k), selection.end());
        m_doc->SetSelectedKeys(selection);
        m_drag = Drag::None;
        return;
    }
    if (!allSelected) {
        if (!additive) selection.clear();
        for (const KeyRef& k : hit->keys) {
            if (std::find(selection.begin(), selection.end(), k) == selection.end()) selection.push_back(k);
        }
        m_doc->SetSelectedKeys(selection);
    }
    // Jumping the playhead to the key makes the Inspector and viewport show it.
    m_doc->SetTime(hit->time);
    m_dragKeys = m_doc->SelectedKeys();
    // Alt+drag scales the selection about its other end (retime).
    if (event->modifiers() & Qt::AltModifier) {
        double first = 1e30, last = -1e30;
        for (const KeyRef& k : m_dragKeys) {
            const double t = AnimationEdit::LaneTimes(m_doc->Asset().tracks[k.track], k.lane)[k.index];
            first = std::min(first, t);
            last = std::max(last, t);
        }
        m_drag = Drag::Retime;
        m_pivot = hit->time <= (first + last) * 0.5 ? last : first;
        m_span = last - first;
    } else {
        m_drag = Drag::Move;
    }
}

void SequencerKeyView::mouseMoveEvent(QMouseEvent* event)
{
    if (PanEvent(event)) return;
    if (m_drag == Drag::None) {
        if (m_mode == Mode::Sequence) {
            if (const auto section = SectionAt(event->pos())) {
                setCursor(section->part == SectionPart::Body ? Qt::OpenHandCursor : Qt::SizeHorCursor);
                setToolTip(section->part == SectionPart::Start   ? tr("Drag to trim the clip's start")
                           : section->part == SectionPart::End   ? tr("Drag to trim or extend it (Alt+drag retimes; with Repeat on it loops)")
                           : section->part == SectionPart::Body  ? tr("Drag to move the clip; right-click to split, repeat or blend it")
                                                                 : tr("Drag to set how long it fades"));
                return;
            }
            const auto hit = HitAt(event->pos());
            setCursor(hit && hit->part != Hit::Part::Span ? Qt::SizeHorCursor : hit ? Qt::OpenHandCursor : Qt::ArrowCursor);
        }
        return;
    }
    m_currentPos = event->pos();
    if (!m_dragStarted && (m_currentPos - m_pressPos).manhattanLength() > 3) m_dragStarted = true;
    update();
}

void SequencerKeyView::mouseReleaseEvent(QMouseEvent* event)
{
    if (PanEvent(event)) return;
    const Drag drag = m_drag;
    m_drag = Drag::None;
    if (drag == Drag::Section) {
        if (m_dragStarted && m_section) {
            const bool shift = event->modifiers() & Qt::ShiftModifier;
            const double now = shift ? TimeAt(event->pos().x()) : m_doc->SnapTime(TimeAt(event->pos().x()));
            const AnimationSection moved = DraggedSection(m_sectionBase, now - (shift ? m_pressTime : m_doc->SnapTime(m_pressTime)), m_sectionRetime);
            const SectionHit hit = *m_section;
            m_doc->Edit(hit.part == SectionPart::Body ? tr("Move clip") : hit.part == SectionPart::Start || hit.part == SectionPart::End
                                                                              ? (m_sectionRetime ? tr("Retime clip") : tr("Trim clip"))
                                                                              : tr("Clip blend"),
                        [&](AnimationAsset& a) {
                            SetBlock(a.tracks[hit.track], hit.index, moved);
                            return true;
                        });
        }
        m_section.reset();
        m_dragStarted = false;
        update();
        return;
    }
    if (drag == Drag::Marquee) {
        auto keys = KeysInRect(QRect(m_pressPos, event->pos()).normalized());
        if (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) {
            for (const KeyRef& k : m_doc->SelectedKeys()) {
                if (std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(k);
            }
        }
        m_doc->SetSelectedKeys(keys);
        update();
        return;
    }
    if (m_tickHit && !m_dragStarted) {
        // A click (not a drag) on a key's tick picks that key alone, to delete or edit it; dragging moves the track.
        m_doc->SetSelectedTracks({});
        m_doc->SetSelectedKeys(m_tickHit->keys);
        m_doc->SetTime(m_tickHit->time);
    }
    m_tickHit.reset();
    if (!m_dragStarted || m_dragKeys.empty()) {
        update();
        return;
    }
    m_dragStarted = false;
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    const double now = shift ? TimeAt(event->pos().x()) : m_doc->SnapTime(TimeAt(event->pos().x()));
    const double delta = now - (shift ? m_pressTime : m_doc->SnapTime(m_pressTime));
    std::vector<KeyRef> keys;
    for (const KeyRef& k : m_dragKeys) {
        if (k.track < m_doc->Asset().tracks.size() && !m_doc->Asset().tracks[k.track].locked) keys.push_back(k);
    }
    if (keys.empty() || std::fabs(delta) < 1e-9) {
        update();
        return;
    }
    std::vector<KeyRef> result;
    if (drag == Drag::Move) {
        m_doc->Edit(tr("Move keys"), [&](AnimationAsset& asset) {
            result = AnimationEdit::MoveKeys(asset, keys, delta, 0.0f);
            return true;
        });
    } else if (drag == Drag::Retime && m_span > 1e-6) {
        double first = 1e30;
        for (const KeyRef& k : keys) first = std::min(first, AnimationEdit::LaneTimes(m_doc->Asset().tracks[k.track], k.lane)[k.index]);
        const double factor = std::max(0.01, (m_span + (m_pivot <= first + 1e-9 ? delta : -delta)) / m_span);
        m_doc->Edit(tr("Retime keys"), [&](AnimationAsset& asset) {
            result = AnimationEdit::ScaleKeys(asset, keys, m_pivot, factor);
            return true;
        });
    }
    m_doc->SetSelectedKeys(result);
    update();
}

void SequencerKeyView::mouseDoubleClickEvent(QMouseEvent* event)
{
    const int index = m_layout->RowAt(event->pos().y());
    if (index < 0) return;
    const SequencerRow& row = m_layout->Rows()[index];
    if (row.kind == SequencerRow::Kind::Binding) return;
    const AnimationTrack& track = m_doc->Asset().tracks[row.track];
    const entt::entity entity = m_doc->SlotEntity(track.slot);
    if (entity == entt::null || !track.childPath.empty() || track.property.empty()) return;
    // Key the object's value at the clicked time.
    m_doc->SetTime(m_doc->SnapTime(TimeAt(event->pos().x())));
    if (!AnimationEdit::HasKeyAt(track, m_doc->Time())) m_doc->ToggleKey(entity, track.property);
}

void SequencerKeyView::contextMenuEvent(QContextMenuEvent* event)
{
    if (m_mode == Mode::Sequence) {
        if (const auto section = SectionAt(event->pos())) {
            ShowSectionMenu(*section, event->globalPos());
            return;
        }
    }
    if (const auto hit = HitAt(event->pos()); hit && !m_doc->IsSelected(hit->keys.front())) m_doc->SetSelectedKeys(hit->keys);
    const auto keys = m_doc->SelectedKeys();
    QMenu menu(this);
    QMenu* interp = menu.addMenu(tr("Interpolation"));
    const std::pair<QString, CurveInterpolation> kinds[] = {{tr("Smooth (cubic)"), CurveInterpolation::Cubic},
                                                            {tr("Linear"), CurveInterpolation::Linear},
                                                            {tr("Constant (step)"), CurveInterpolation::Constant}};
    for (const auto& [name, kind] : kinds) {
        interp->addAction(name, this, [this, keys, kind]() {
            m_doc->Edit(tr("Interpolation"), [&](AnimationAsset& a) { AnimationEdit::SetInterpolation(a, keys, kind); return true; });
        });
    }
    interp->setEnabled(!keys.empty());
    std::set<uint32_t> keyTracks;
    for (const KeyRef& k : keys) keyTracks.insert(k.track);
    const bool smoothable = std::any_of(keyTracks.begin(), keyTracks.end(), [this](uint32_t i) {
        const AnimationTrackKind kind = m_doc->Asset().tracks[i].kind;
        return kind == AnimationTrackKind::Property || kind == AnimationTrackKind::Rotation;
    });
    menu.addAction(tr("Smooth Between Keys..."), this, [this, keyTracks]() { AskSmoothing(this, m_doc, keyTracks); })->setEnabled(smoothable);
    menu.addAction(tr("Copy"), this, [this]() { m_doc->CopySelection(); }, QKeySequence::Copy)->setEnabled(!keys.empty());
    menu.addAction(tr("Paste at playhead"), this, [this]() { m_doc->Paste(); }, QKeySequence::Paste)->setEnabled(m_doc->CanPaste());
    menu.addAction(tr("Delete"), this, [this]() { m_doc->DeleteSelection(); }, QKeySequence::Delete)->setEnabled(!keys.empty());
    menu.exec(event->globalPos());
}

// ── Curve editor ────────────────────────────────────────────────────────────

SequencerCurveView::SequencerCurveView(SequencerLayout* layout, QWidget* parent)
    : SequencerTimeWidget(layout, parent)
{
    setFocusPolicy(Qt::ClickFocus);
    setToolTip(tr("Drag keys to change time and value; drag a handle to shape the curve (Alt breaks the tangent). "
                  "F frames the curves, Ctrl+wheel zooms time, Ctrl+Shift+wheel zooms values, middle-drag pans."));
    connect(m_doc, &SequencerDocument::assetChanged, this, [this]() { update(); });
}

std::vector<SequencerCurveView::Curve> SequencerCurveView::VisibleCurves() const
{
    std::vector<Curve> curves;
    const AnimationAsset& asset = m_doc->Asset();
    std::set<uint32_t> tracks = m_doc->SelectedTracks();
    if (tracks.empty()) {
        for (const KeyRef& k : m_doc->SelectedKeys()) tracks.insert(k.track);
    }
    if (tracks.empty()) {
        for (const SequencerRow& row : m_layout->Rows()) {
            if (row.kind == SequencerRow::Kind::Track) tracks.insert(row.track);
        }
    }
    for (uint32_t t : tracks) {
        if (t >= asset.tracks.size()) continue;
        const AnimationTrack& track = asset.tracks[t];
        const auto lanes = AnimationEdit::Lanes(track);
        for (int lane : lanes) {
            if (!AnimationEdit::IsCurveLane(track, lane)) continue;
            curves.push_back({t, lane, lanes.size() == 1 ? m_layout->TrackColour(track) : kLaneColours[lane]});
        }
    }
    return curves;
}

double SequencerCurveView::YAt(double value) const { return height() * 0.5 - (value - m_valueCentre) * m_pixelsPerUnit; }
double SequencerCurveView::ValueAt(double y) const { return m_valueCentre + (height() * 0.5 - y) / m_pixelsPerUnit; }

QPointF SequencerCurveView::KeyPoint(const CurveKey& key) const
{
    return {XAt(key.time), YAt(key.value)};
}

QPointF SequencerCurveView::HandlePoint(const AnimationCurve& curve, size_t index, bool out) const
{
    const CurveKey& key = curve.keys[index];
    double span = 0.0;
    if (out && index + 1 < curve.keys.size()) span = curve.keys[index + 1].time - key.time;
    if (!out && index > 0) span = key.time - curve.keys[index - 1].time;
    if (span <= 0.0) span = 0.5;
    const double dt = span * (key.weighted ? (out ? key.outWeight : key.inWeight) : 1.0 / 3.0) * (out ? 1.0 : -1.0);
    const double slope = out ? key.outSlope : key.inSlope;
    return {XAt(key.time + dt), YAt(key.value + slope * dt)};
}

void SequencerCurveView::FrameCurves()
{
    const AnimationAsset& asset = m_doc->Asset();
    double lo = 1e30, hi = -1e30, t0 = 1e30, t1 = -1e30;
    for (const Curve& c : VisibleCurves()) {
        const AnimationCurve& curve = asset.tracks[c.track].curves[c.lane];
        if (curve.Empty()) continue;
        for (double t = curve.StartTime(); t <= curve.EndTime() + 1e-9; t += std::max(1e-3, (curve.EndTime() - curve.StartTime()) / 200.0)) {
            lo = std::min(lo, static_cast<double>(curve.Evaluate(t)));
            hi = std::max(hi, static_cast<double>(curve.Evaluate(t)));
        }
        t0 = std::min(t0, curve.StartTime());
        t1 = std::max(t1, curve.EndTime());
    }
    if (lo > hi) return;
    if (hi - lo < 1e-3) {
        lo -= 1.0;
        hi += 1.0;
    }
    m_valueCentre = (lo + hi) * 0.5;
    m_pixelsPerUnit = std::max(1e-4, (height() - 40.0) / (hi - lo));
    m_layout->FrameRange(t0, std::max(t1, t0 + 0.5), width());
    update();
}

void SequencerCurveView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette& pal = palette();
    p.fillRect(rect(), pal.color(QPalette::Base));
    DrawTimeGrid(p, false);
    // Value grid.
    double step = std::pow(10.0, std::floor(std::log10(80.0 / m_pixelsPerUnit)));
    if (step * m_pixelsPerUnit < 40) step *= 5;
    p.setPen(pal.color(QPalette::Midlight).darker(160));
    for (double v = std::floor(ValueAt(height()) / step) * step; YAt(v) > 0; v += step) {
        p.drawLine(QPointF(0, YAt(v)), QPointF(width(), YAt(v)));
        p.setPen(pal.color(QPalette::PlaceholderText));
        p.drawText(QPointF(4, YAt(v) - 2), QString::number(v, 'g', 4));
        p.setPen(pal.color(QPalette::Midlight).darker(160));
    }
    const AnimationAsset& asset = Shown(m_doc, m_drag == Drag::Keys || m_drag == Drag::InHandle || m_drag == Drag::OutHandle
                                                   ? std::optional<AnimationAsset>(m_dragBase)
                                                   : std::nullopt);
    const auto curves = VisibleCurves();
    if (curves.empty()) {
        p.setPen(pal.color(QPalette::PlaceholderText));
        p.drawText(rect(), Qt::AlignCenter, tr("Select a track to see its curves."));
    }
    for (const Curve& c : curves) {
        if (c.track >= asset.tracks.size()) continue;
        const AnimationCurve& curve = asset.tracks[c.track].curves[c.lane];
        if (curve.Empty()) continue;
        QPainterPath inside, before, after;
        bool startedIn = false, startedBefore = false, startedAfter = false;
        for (int x = 0; x <= width(); x += 2) {
            const double t = TimeAt(x);
            const QPointF pt(x, YAt(curve.Evaluate(t)));
            QPainterPath& path = t < curve.StartTime() ? before : t > curve.EndTime() ? after : inside;
            bool& started = t < curve.StartTime() ? startedBefore : t > curve.EndTime() ? startedAfter : startedIn;
            if (!started) {
                path.moveTo(pt);
                started = true;
            } else {
                path.lineTo(pt);
            }
        }
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c.colour, 2));
        p.drawPath(inside);
        p.setPen(QPen(c.colour.darker(130), 1.3, Qt::DashLine));
        p.drawPath(before);
        p.drawPath(after);
        QPointF lastDrawn(-1e9, -1e9);
        for (size_t i = 0; i < curve.keys.size(); ++i) {
            const KeyRef ref{c.track, c.lane, i};
            const bool selected = m_doc->IsSelected(ref);
            const CurveKey& key = curve.keys[i];
            const QPointF at = KeyPoint(key);
            if (at.x() < -10 || at.x() > width() + 10) continue;
            // Keys packed tighter than a diamond draw as one until zoomed in.
            if (!selected && std::abs(at.x() - lastDrawn.x()) < 6.0 && std::abs(at.y() - lastDrawn.y()) < 6.0) continue;
            lastDrawn = at;
            if (selected && key.interpolation == CurveInterpolation::Cubic) {
                for (bool out : {false, true}) {
                    if (!out && i == 0) continue;
                    if (out && i + 1 == curve.keys.size()) continue;
                    if (!out && curve.keys[i - 1].interpolation != CurveInterpolation::Cubic) continue;
                    const QPointF h = HandlePoint(curve, i, out);
                    p.setPen(QPen(pal.color(QPalette::Text), 1));
                    p.drawLine(KeyPoint(key), h);
                    p.setBrush(key.tangentMode == TangentMode::Broken ? QColor(0xe0, 0x9a, 0x40) : pal.color(QPalette::Text));
                    p.drawEllipse(h, 3.5, 3.5);
                }
            }
            DrawDiamond(p, KeyPoint(key), 5.0, selected ? QColor(255, 255, 255) : c.colour, selected ? kPlayhead : QColor(0, 0, 0, 180),
                        key.interpolation);
        }
    }
    if (m_drag == Drag::Marquee) {
        QColor fill = pal.color(QPalette::Highlight);
        fill.setAlpha(50);
        p.setPen(pal.color(QPalette::Highlight));
        p.setBrush(fill);
        p.drawRect(QRect(m_pressPos, m_currentPos).normalized());
    }
    DrawPlayhead(p);
}

void SequencerCurveView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MiddleButton) {
        m_drag = Drag::PanValue;
        m_pressPos = event->pos();
        m_panValueStart = m_valueCentre;
        PanEvent(event);
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    m_pressPos = m_currentPos = event->pos();
    m_dragStarted = false;
    const AnimationAsset& asset = m_doc->Asset();
    // Handles of selected keys first, then keys.
    for (const KeyRef& k : m_doc->SelectedKeys()) {
        if (!AnimationEdit::IsCurveLane(asset.tracks[k.track], k.lane)) continue;
        const AnimationCurve& curve = asset.tracks[k.track].curves[k.lane];
        if (k.index >= curve.keys.size() || curve.keys[k.index].interpolation != CurveInterpolation::Cubic) continue;
        for (bool out : {false, true}) {
            if ((!out && k.index == 0) || (out && k.index + 1 == curve.keys.size())) continue;
            if (QLineF(HandlePoint(curve, k.index, out), event->pos()).length() <= 6.0) {
                m_drag = out ? Drag::OutHandle : Drag::InHandle;
                m_handleKey = k;
                m_dragBase = asset;
                if (event->modifiers() & Qt::AltModifier) AnimationEdit::SetTangentMode(m_dragBase, {k}, TangentMode::Broken);
                return;
            }
        }
    }
    std::optional<KeyRef> hit;
    for (const Curve& c : VisibleCurves()) {
        const AnimationCurve& curve = asset.tracks[c.track].curves[c.lane];
        for (size_t i = 0; i < curve.keys.size(); ++i) {
            if (QLineF(KeyPoint(curve.keys[i]), event->pos()).length() <= 6.0) hit = KeyRef{c.track, c.lane, i};
        }
    }
    const bool additive = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    if (!hit) {
        m_drag = Drag::Marquee;
        if (!additive) m_doc->SetSelectedKeys({});
        return;
    }
    if (!m_doc->IsSelected(*hit)) {
        auto selection = additive ? m_doc->SelectedKeys() : std::vector<KeyRef>{};
        selection.push_back(*hit);
        m_doc->SetSelectedKeys(selection);
    }
    m_drag = Drag::Keys;
    m_dragBase = asset;
    m_dragKeys = m_doc->SelectedKeys();
}

void SequencerCurveView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_drag == Drag::PanValue) {
        PanEvent(event);
        m_valueCentre = m_panValueStart + (event->pos().y() - m_pressPos.y()) / m_pixelsPerUnit;
        update();
        return;
    }
    if (m_drag == Drag::None) return;
    m_currentPos = event->pos();
    if (!m_dragStarted && (m_currentPos - m_pressPos).manhattanLength() > 3) m_dragStarted = true;
    if (!m_dragStarted) return;
    const AnimationAsset& asset = m_doc->Asset();
    if (m_drag == Drag::Keys) {
        m_dragBase = asset;
        const bool shift = event->modifiers() & Qt::ShiftModifier;
        double dt = TimeAt(m_currentPos.x()) - TimeAt(m_pressPos.x());
        if (!shift) dt = m_doc->SnapTime(m_doc->SnapTime(TimeAt(m_pressPos.x())) + dt) - m_doc->SnapTime(TimeAt(m_pressPos.x()));
        const double dv = ValueAt(m_currentPos.y()) - ValueAt(m_pressPos.y());
        // Ctrl locks to time or value, whichever moved more.
        const bool lock = event->modifiers() & Qt::ControlModifier;
        const bool horizontal = std::abs(m_currentPos.x() - m_pressPos.x()) > std::abs(m_currentPos.y() - m_pressPos.y());
        std::vector<KeyRef> keys;
        for (const KeyRef& k : m_dragKeys) {
            if (!m_dragBase.tracks[k.track].locked && AnimationEdit::IsCurveLane(m_dragBase.tracks[k.track], k.lane)) keys.push_back(k);
        }
        AnimationEdit::MoveKeys(m_dragBase, keys, lock && !horizontal ? 0.0 : dt, lock && horizontal ? 0.0f : static_cast<float>(dv));
    } else if (m_drag == Drag::InHandle || m_drag == Drag::OutHandle) {
        const AnimationCurve& curve = m_dragBase.tracks[m_handleKey.track].curves[m_handleKey.lane];
        const CurveKey key = curve.keys[m_handleKey.index];
        const bool out = m_drag == Drag::OutHandle;
        double dt = TimeAt(m_currentPos.x()) - key.time;
        if (out ? dt < 1e-4 : dt > -1e-4) dt = out ? 1e-4 : -1e-4;
        const float slope = static_cast<float>((ValueAt(m_currentPos.y()) - key.value) / dt);
        std::optional<float> weight;
        if (key.weighted || m_layout->Advanced()) {
            const double span = out ? (m_handleKey.index + 1 < curve.keys.size() ? curve.keys[m_handleKey.index + 1].time - key.time : 0.5)
                                    : (m_handleKey.index > 0 ? key.time - curve.keys[m_handleKey.index - 1].time : 0.5);
            if (key.weighted) weight = static_cast<float>(std::fabs(dt) / std::max(span, 1e-4));
        }
        AnimationEdit::SetTangents(m_dragBase, m_handleKey, out ? key.inSlope : slope, out ? slope : key.outSlope,
                                   out ? std::nullopt : weight, out ? weight : std::nullopt);
        if (key.tangentMode != TangentMode::Broken) {
            // Unbroken: both sides take the dragged slope.
            AnimationEdit::SetTangents(m_dragBase, m_handleKey, slope, slope, out ? std::nullopt : weight, out ? weight : std::nullopt);
        }
    }
    update();
}

void SequencerCurveView::mouseReleaseEvent(QMouseEvent* event)
{
    const Drag drag = m_drag;
    m_drag = Drag::None;
    if (drag == Drag::PanValue) {
        PanEvent(event);
        return;
    }
    if (drag == Drag::Marquee) {
        const QRect r = QRect(m_pressPos, event->pos()).normalized();
        auto keys = (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ? m_doc->SelectedKeys() : std::vector<KeyRef>{};
        const AnimationAsset& asset = m_doc->Asset();
        for (const Curve& c : VisibleCurves()) {
            const AnimationCurve& curve = asset.tracks[c.track].curves[c.lane];
            for (size_t i = 0; i < curve.keys.size(); ++i) {
                if (r.contains(KeyPoint(curve.keys[i]).toPoint())) keys.push_back({c.track, c.lane, i});
            }
        }
        m_doc->SetSelectedKeys(keys);
        update();
        return;
    }
    if (!m_dragStarted) {
        update();
        return;
    }
    m_dragStarted = false;
    const AnimationAsset edited = m_dragBase;
    m_doc->Edit(drag == Drag::Keys ? tr("Move keys") : tr("Edit tangent"), [&](AnimationAsset& asset) {
        asset.tracks = edited.tracks;
        return true;
    });
    update();
}

void SequencerCurveView::wheelEvent(QWheelEvent* event)
{
    if ((event->modifiers() & Qt::ControlModifier) && (event->modifiers() & Qt::ShiftModifier)) {
        const double value = ValueAt(event->position().y());
        m_pixelsPerUnit = std::clamp(m_pixelsPerUnit * std::pow(1.2, event->angleDelta().y() / 120.0), 1e-4, 1e6);
        m_valueCentre += value - ValueAt(event->position().y());
        update();
        return;
    }
    if (!(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) {
        m_valueCentre += event->angleDelta().y() / 120.0 * 30.0 / m_pixelsPerUnit;
        update();
        return;
    }
    SequencerTimeWidget::wheelEvent(event);
}

void SequencerCurveView::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_F) {
        FrameCurves();
        return;
    }
    QWidget::keyPressEvent(event);
}

void SequencerCurveView::contextMenuEvent(QContextMenuEvent* event)
{
    const auto keys = m_doc->SelectedKeys();
    QMenu menu(this);
    const std::pair<QString, TangentMode> modes[] = {{tr("Auto clamped (no overshoot)"), TangentMode::AutoClamped},
                                                     {tr("Auto (smooth, may overshoot)"), TangentMode::Auto},
                                                     {tr("User (shape by hand)"), TangentMode::User},
                                                     {tr("Broken (separate sides)"), TangentMode::Broken}};
    QMenu* tangents = menu.addMenu(tr("Tangents"));
    for (const auto& [name, mode] : modes) {
        tangents->addAction(name, this, [this, keys, mode]() {
            m_doc->Edit(tr("Tangent mode"), [&](AnimationAsset& a) { AnimationEdit::SetTangentMode(a, keys, mode); return true; });
        });
    }
    tangents->setEnabled(!keys.empty());
    QAction* weighted = menu.addAction(tr("Weighted handles"));
    weighted->setCheckable(true);
    weighted->setEnabled(!keys.empty());
    connect(weighted, &QAction::toggled, this, [this, keys](bool on) {
        m_doc->Edit(tr("Weighted handles"), [&](AnimationAsset& a) { AnimationEdit::SetWeighted(a, keys, on); return true; });
    });
    QMenu* interp = menu.addMenu(tr("Interpolation"));
    const std::pair<QString, CurveInterpolation> kinds[] = {{tr("Smooth (cubic)"), CurveInterpolation::Cubic},
                                                            {tr("Linear"), CurveInterpolation::Linear},
                                                            {tr("Constant (step)"), CurveInterpolation::Constant}};
    for (const auto& [name, kind] : kinds) {
        interp->addAction(name, this, [this, keys, kind]() {
            m_doc->Edit(tr("Interpolation"), [&](AnimationAsset& a) { AnimationEdit::SetInterpolation(a, keys, kind); return true; });
        });
    }
    interp->setEnabled(!keys.empty());
    // Extrapolation applies to the curves of the selected keys (or every visible curve).
    std::set<std::pair<uint32_t, int>> lanes;
    for (const KeyRef& k : keys) lanes.insert({k.track, k.lane});
    if (lanes.empty()) {
        for (const Curve& c : VisibleCurves()) lanes.insert({c.track, c.lane});
    }
    const std::pair<QString, Extrapolation> extrapolations[] = {{tr("Hold"), Extrapolation::Constant},
                                                                {tr("Continue (linear)"), Extrapolation::Linear},
                                                                {tr("Cycle"), Extrapolation::Cycle},
                                                                {tr("Cycle with offset"), Extrapolation::CycleWithOffset},
                                                                {tr("Ping-pong"), Extrapolation::PingPong}};
    for (const bool after : {false, true}) {
        QMenu* sub = menu.addMenu(after ? tr("After last key") : tr("Before first key"));
        for (const auto& [name, mode] : extrapolations) {
            sub->addAction(name, this, [this, lanes, mode, after]() {
                m_doc->Edit(tr("Extrapolation"), [&](AnimationAsset& a) {
                    for (const auto& [t, lane] : lanes) {
                        AnimationEdit::SetExtrapolation(a, t, lane, after ? std::nullopt : std::optional<Extrapolation>(mode),
                                                        after ? std::optional<Extrapolation>(mode) : std::nullopt);
                    }
                    return true;
                });
            });
        }
        sub->setEnabled(!lanes.empty());
    }
    menu.addSeparator();
    menu.addAction(tr("Reduce keys"), this, [this, lanes]() {
        size_t removed = 0;
        m_doc->Edit(tr("Reduce keys"), [&](AnimationAsset& a) {
            for (const auto& [t, lane] : lanes) {
                AnimationCurve& curve = a.tracks[t].curves[lane];
                float lo = 1e30f, hi = -1e30f;
                for (const CurveKey& k : curve.keys) {
                    lo = std::min(lo, k.value);
                    hi = std::max(hi, k.value);
                }
                removed += AnimationEdit::ReduceKeys(curve, std::max(1e-4f, (hi - lo) * 0.005f));
            }
            return removed > 0;
        });
        emit m_doc->message(tr("Removed %n key(s) the curves did not need.", nullptr, static_cast<int>(removed)));
    })->setEnabled(!lanes.empty());
    menu.addAction(tr("Frame curves\tF"), this, [this]() { FrameCurves(); });
    menu.exec(event->globalPos());
}

// ── Layers ──────────────────────────────────────────────────────────────────

SequencerLayerView::SequencerLayerView(SequencerLayout* layout, QWidget* parent)
    : QWidget(parent)
    , m_layout(layout)
    , m_doc(layout->Document())
{
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    auto* intro = new QLabel(tr("Layers play a clip on top of the tracks: <b>Override</b> blends toward the clip by its weight; "
                                "<b>Additive</b> adds the clip's motion (a bob, a shake) to whatever the tracks do."), this);
    intro->setWordWrap(true);
    left->addWidget(intro);
    m_list = new QListWidget(this);
    left->addWidget(m_list, 1);
    auto* buttons = new QHBoxLayout();
    auto* fromTracks = new QPushButton(tr("Layer from Selected Tracks"), this);
    fromTracks->setToolTip(tr("Moves the selected tracks of one object into a new additive layer."));
    auto* fromFile = new QPushButton(tr("Add Clip Layer..."), this);
    auto* remove = new QPushButton(tr("Remove"), this);
    buttons->addWidget(fromTracks);
    buttons->addWidget(fromFile);
    buttons->addWidget(remove);
    left->addLayout(buttons);
    root->addLayout(left, 1);

    m_details = new QWidget(this);
    auto* form = new QFormLayout(m_details);
    m_name = new QLineEdit(m_details);
    m_clip = new QLineEdit(m_details);
    m_clip->setReadOnly(true);
    m_slot = new QComboBox(m_details);
    m_blend = new QComboBox(m_details);
    m_blend->addItem(tr("Override"), static_cast<int>(LayerBlend::Override));
    m_blend->addItem(tr("Additive"), static_cast<int>(LayerBlend::Additive));
    m_weight = new QDoubleSpinBox(m_details);
    m_weight->setRange(0.0, 1.0);
    m_weight->setSingleStep(0.05);
    m_weight->setToolTip(tr("Sets the layer's weight at the playhead (a key on its weight curve)."));
    m_offset = new QDoubleSpinBox(m_details);
    m_offset->setRange(-3600.0, 3600.0);
    m_offset->setSuffix(tr(" s"));
    m_mask = new QLineEdit(m_details);
    m_mask->setPlaceholderText(tr("All properties"));
    m_mask->setToolTip(tr("Only these properties, comma separated (\"Transform.position, Light.intensity\")."));
    m_muted = new QCheckBox(tr("Muted"), m_details);
    form->addRow(tr("Name"), m_name);
    form->addRow(tr("Clip"), m_clip);
    form->addRow(tr("Object"), m_slot);
    form->addRow(tr("Blend"), m_blend);
    form->addRow(tr("Weight"), m_weight);
    form->addRow(tr("Starts at"), m_offset);
    form->addRow(tr("Only"), m_mask);
    form->addRow(QString(), m_muted);
    root->addWidget(m_details, 1);

    connect(m_doc, &SequencerDocument::assetChanged, this, [this]() { Refresh(); });
    connect(m_doc, &SequencerDocument::timeChanged, this, [this]() { ShowLayer(m_list->currentRow()); });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) { ShowLayer(row); });

    auto editLayer = [this](const QString& label, const std::function<void(AnimationLayer&)>& fn) {
        const int row = m_list->currentRow();
        if (m_updating || row < 0) return;
        m_doc->Edit(label, [&](AnimationAsset& a) {
            if (row >= static_cast<int>(a.layers.size())) return false;
            fn(a.layers[row]);
            return true;
        });
    };
    connect(m_name, &QLineEdit::editingFinished, this, [this, editLayer]() {
        editLayer(tr("Rename layer"), [this](AnimationLayer& l) { l.name = m_name->text().toStdString(); });
    });
    connect(m_slot, qOverload<int>(&QComboBox::activated), this, [this, editLayer](int) {
        editLayer(tr("Layer object"), [this](AnimationLayer& l) { l.slot = m_slot->currentData().toUInt(); });
    });
    connect(m_blend, qOverload<int>(&QComboBox::activated), this, [this, editLayer](int) {
        editLayer(tr("Layer blend"), [this](AnimationLayer& l) { l.blend = static_cast<LayerBlend>(m_blend->currentData().toInt()); });
    });
    connect(m_weight, &QDoubleSpinBox::editingFinished, this, [this, editLayer]() {
        editLayer(tr("Layer weight"), [this](AnimationLayer& l) {
            l.weight.SetKey(m_doc->SnapTime(m_doc->Time()), static_cast<float>(m_weight->value()));
        });
    });
    connect(m_offset, &QDoubleSpinBox::editingFinished, this, [this, editLayer]() {
        editLayer(tr("Layer start"), [this](AnimationLayer& l) { l.offset = m_offset->value(); });
    });
    connect(m_mask, &QLineEdit::editingFinished, this, [this, editLayer]() {
        editLayer(tr("Layer mask"), [this](AnimationLayer& l) {
            l.properties.clear();
            for (const QString& part : m_mask->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                l.properties.push_back(part.trimmed().toStdString());
            }
        });
    });
    connect(m_muted, &QCheckBox::toggled, this, [this, editLayer](bool on) {
        editLayer(tr("Mute layer"), [on](AnimationLayer& l) { l.muted = on; });
    });
    connect(remove, &QPushButton::clicked, this, [this]() {
        const int row = m_list->currentRow();
        if (row < 0) return;
        m_doc->Edit(tr("Remove layer"), [&](AnimationAsset& a) {
            if (row >= static_cast<int>(a.layers.size())) return false;
            a.layers.erase(a.layers.begin() + row);
            return true;
        });
    });
    connect(fromFile, &QPushButton::clicked, this, [this]() {
        const QString path = chooseClipFile ? chooseClipFile() : QString();
        if (path.isEmpty()) return;
        const uint32_t slot = m_doc->SelectedTracks().empty() ? 0u : m_doc->Asset().tracks[*m_doc->SelectedTracks().begin()].slot;
        m_doc->Edit(tr("Add clip layer"), [&](AnimationAsset& a) {
            AnimationLayer layer;
            layer.name = QFileInfo(path).baseName().toStdString();
            layer.clipPath = path.toStdString();
            layer.slot = slot;
            layer.blend = LayerBlend::Additive;
            a.layers.push_back(layer);
            return true;
        });
        m_list->setCurrentRow(m_list->count() - 1);
    });
    connect(fromTracks, &QPushButton::clicked, this, [this]() {
        const std::set<uint32_t> tracks = m_doc->SelectedTracks();
        if (tracks.empty()) {
            emit m_doc->message(tr("Select the tracks to move into a layer first."));
            return;
        }
        const uint32_t slot = m_doc->Asset().tracks[*tracks.begin()].slot;
        for (uint32_t t : tracks) {
            if (m_doc->Asset().tracks[t].slot != slot) {
                emit m_doc->message(tr("A layer animates one object: select tracks of the same object."));
                return;
            }
        }
        m_doc->Edit(tr("Layer from tracks"), [&](AnimationAsset& a) {
            auto clip = std::make_shared<AnimationAsset>();
            clip->kind = AnimationAssetKind::Clip;
            for (uint32_t t : tracks) {
                AnimationTrack track = a.tracks[t];
                track.slot = 0;
                clip->tracks.push_back(std::move(track));
            }
            for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) a.tracks.erase(a.tracks.begin() + *it);
            AnimationLayer layer;
            layer.name = "Layer " + std::to_string(a.layers.size() + 1);
            layer.clip = clip;
            layer.slot = slot;
            layer.blend = LayerBlend::Additive;
            a.layers.push_back(layer);
            return true;
        });
        m_doc->SetSelectedTracks({});
        m_list->setCurrentRow(m_list->count() - 1);
    });
    Refresh();
}

void SequencerLayerView::Refresh()
{
    m_updating = true;
    const int current = m_list->currentRow();
    m_list->clear();
    const AnimationAsset& asset = m_doc->Asset();
    for (const AnimationLayer& layer : asset.layers) {
        QString text = QString::fromStdString(layer.name.empty() ? std::string("Layer") : layer.name);
        text += layer.blend == LayerBlend::Additive ? tr("  (additive)") : tr("  (override)");
        if (layer.muted) text += tr("  muted");
        m_list->addItem(text);
    }
    m_slot->clear();
    for (const SequencerRow& row : m_layout->Rows()) {
        if (row.kind == SequencerRow::Kind::Binding) m_slot->addItem(row.label, row.slot);
    }
    m_updating = false;
    m_list->setCurrentRow(std::min(current, m_list->count() - 1));
    ShowLayer(m_list->currentRow());
}

void SequencerLayerView::ShowLayer(int index)
{
    const AnimationAsset& asset = m_doc->Asset();
    const bool valid = index >= 0 && index < static_cast<int>(asset.layers.size());
    m_details->setEnabled(valid);
    if (!valid) return;
    m_updating = true;
    const AnimationLayer& layer = asset.layers[index];
    m_name->setText(QString::fromStdString(layer.name));
    m_clip->setText(layer.clipPath.empty() ? tr("(in this sequence, %n track(s))", nullptr, layer.clip ? static_cast<int>(layer.clip->tracks.size()) : 0)
                                           : QString::fromStdString(layer.clipPath));
    m_slot->setCurrentIndex(std::max(0, m_slot->findData(layer.slot)));
    m_blend->setCurrentIndex(m_blend->findData(static_cast<int>(layer.blend)));
    m_weight->setValue(layer.weight.Empty() ? 1.0 : layer.weight.Evaluate(m_doc->Time()));
    m_offset->setValue(layer.offset);
    QStringList mask;
    for (const std::string& p : layer.properties) mask << QString::fromStdString(p);
    m_mask->setText(mask.join(QStringLiteral(", ")));
    m_muted->setChecked(layer.muted);
    m_updating = false;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
