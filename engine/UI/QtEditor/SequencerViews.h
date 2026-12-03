#pragma once

/**
 * @file SequencerViews.h
 * @brief The Sequencer's views over one SequencerDocument: the track list, the ruler, the Sequence view (track
 *        spans to move and retime), the Dope Sheet (keys), the Curve Editor (values and tangents) and the Layer
 *        view. They share a time axis, rows and selection through SequencerLayout.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "SequencerDocument.h"

#include <QPixmap>
#include <QWidget>

#include <map>

#include <optional>
#include <set>
#include <vector>

class QComboBox;
class QDoubleSpinBox;
class QListWidget;
class QPushButton;
class QCheckBox;
class QLineEdit;

namespace Hephaestus {
namespace QtEditor {

/// One row of the track list (and of the Sequence view and Dope Sheet beside it).
/// The row that holds a sequence's cinematic tracks (camera cuts, audio, titles, shots), which bind no object.
inline constexpr uint32_t kDirectorSlot = 0xFFFFFFFFu;
bool IsDirectorTrack(const AnimationTrack& track);

struct SequencerRow {
    enum class Kind { Binding, Track, Lane };
    Kind kind = Kind::Track;
    uint32_t slot = 0;
    uint32_t track = 0;
    int lane = AnimationEdit::kEventLane;
    QString label;
    QString detail; ///< shown dimmer: the child path, a missing binding, the rotation mode
    bool missing = false;
};

/// What the views share: the time axis, rows, which tracks are expanded and the search filter.
class SequencerLayout : public QObject
{
    Q_OBJECT
public:
    explicit SequencerLayout(SequencerDocument* document, QObject* parent = nullptr);

    SequencerDocument* Document() const { return m_document; }
    const std::vector<SequencerRow>& Rows() const { return m_rows; }
    void Rebuild();

    // Time axis
    double ViewStart() const { return m_start; }
    double PixelsPerSecond() const { return m_pps; }
    void SetView(double start, double pixelsPerSecond);
    void ZoomAt(double time, double factor);
    void FrameRange(double from, double to, int width);
    int RowHeight() const { return 22; }
    int ScrollY() const { return m_scrollY; }
    void SetScrollY(int y);
    int ContentHeight() const { return static_cast<int>(m_rows.size()) * RowHeight(); }
    int RowAt(int y) const;

    bool Expanded(uint32_t track) const { return m_expanded.count(track) > 0; }
    void SetExpanded(uint32_t track, bool expanded);
    bool Collapsed(uint32_t slot) const { return m_collapsed.count(slot) > 0; }
    void SetCollapsed(uint32_t slot, bool collapsed);
    QString Filter() const { return m_filter; }
    void SetFilter(const QString& filter);
    bool Advanced() const { return m_advanced; }
    void SetAdvanced(bool advanced);

    /// Display name of a track: "Intensity", "Engine/Nacelle_L Rotation", "Events".
    QString TrackName(const AnimationTrack& track) const;
    QColor TrackColour(const AnimationTrack& track) const;

signals:
    void changed();

private:
    SequencerDocument* m_document;
    std::vector<SequencerRow> m_rows;
    double m_start = -0.2;
    double m_pps = 120.0;
    int m_scrollY = 0;
    std::set<uint32_t> m_expanded;
    std::set<uint32_t> m_collapsed;
    QString m_filter;
    bool m_advanced = false;
};

/// Base for widgets on the shared time axis: zoom with Ctrl+wheel, pan with the middle button or Alt+drag,
/// and the playhead.
class SequencerTimeWidget : public QWidget
{
    Q_OBJECT
public:
    SequencerTimeWidget(SequencerLayout* layout, QWidget* parent);
    double TimeAt(double x) const;
    double XAt(double time) const;

protected:
    void wheelEvent(QWheelEvent* event) override;
    bool PanEvent(QMouseEvent* event); ///< true when the event was a pan
    void DrawTimeGrid(QPainter& p, bool labels) const;
    void DrawPlayhead(QPainter& p) const;
    SequencerLayout* m_layout;
    SequencerDocument* m_doc;
    std::optional<QPoint> m_panFrom;
    double m_panStart = 0.0;
};

class SequencerRuler : public SequencerTimeWidget
{
    Q_OBJECT
public:
    SequencerRuler(SequencerLayout* layout, QWidget* parent);
    QSize sizeHint() const override { return {400, 28}; }

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    int MarkerAt(int x) const;
    bool NearEnd(int x) const;
    bool m_scrubbing = false;
    bool m_draggingEnd = false; ///< dragging the sequence's end to change its length
    double m_endPreview = 0.0;
};

/// The rows' names on the left: bindings (missing ones in red, right-click to rebind), tracks with mute, solo
/// and lock toggles and a key button, and a track's X/Y/Z lanes when expanded.
class SequencerTrackList : public QWidget
{
    Q_OBJECT
public:
    SequencerTrackList(SequencerLayout* layout, QWidget* parent);
    QSize sizeHint() const override { return {260, 300}; }
    std::function<void(entt::entity)> onSelectEntity;
    std::function<void()> onMakeClip;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    enum class Button { None, Expand, Mute, Solo, Lock, Key };
    Button ButtonAt(const SequencerRow& row, int x) const;
    void ShowTrackMenu(uint32_t track, const QPoint& global);
    void ShowBindingMenu(uint32_t slot, const QPoint& global);
    SequencerLayout* m_layout;
    SequencerDocument* m_doc;
};

/// The Dope Sheet (every key as a diamond: drag, marquee, copy, retime with Alt+drag on the selection's edge)
/// and the Sequence view (each track as a span from its first to its last key: drag to move, drag an end to
/// retime; events, clips and effects labelled).
class SequencerKeyView : public SequencerTimeWidget
{
    Q_OBJECT
public:
    enum class Mode { DopeSheet, Sequence };
    SequencerKeyView(SequencerLayout* layout, Mode mode, QWidget* parent);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    struct Hit {
        std::vector<AnimationEdit::KeyRef> keys; ///< a key, or every key a summary diamond or span stands for
        enum class Part { Key, Span, SpanStart, SpanEnd } part = Part::Key;
        double time = 0.0;
    };
    /// `keysOnly`: the nearest key even on a Sequence view's track bar (a tick), not the bar.
    std::optional<Hit> HitAt(const QPoint& pos, bool keysOnly = false) const;
    std::vector<AnimationEdit::KeyRef> KeysOfRow(const SequencerRow& row) const;
    std::vector<AnimationEdit::KeyRef> KeysInRect(const QRect& rect) const;
    void DrawRowKeys(QPainter& p, const SequencerRow& row, int y) const;
    void DrawRowSpan(QPainter& p, const SequencerRow& row, int y) const;
    const QPixmap& KeySprite(const QColor& fill, CurveInterpolation shape, double radius) const;

    // Clip sections (Sequence view): which part of which section is under the mouse, and the drag on it.
    enum class SectionPart { Body, Start, End, BlendIn, BlendOut };
    struct SectionHit {
        uint32_t track = 0;
        size_t index = 0;
        SectionPart part = SectionPart::Body;
    };
    std::optional<SectionHit> SectionAt(const QPoint& pos) const;
    void DrawSections(QPainter& p, const AnimationTrack& track, uint32_t trackIndex, int y) const;
    AnimationSection DraggedSection(const AnimationSection& base, double delta, bool retime) const;
    void ShowSectionMenu(const SectionHit& hit, const QPoint& global);
    void ShowMediaMenu(const SectionHit& hit, const QPoint& global);
    std::optional<SectionHit> m_section;      ///< the section being dragged
    AnimationSection m_sectionBase;
    bool m_sectionRetime = false;

public:
    /// Splits the clip, shot, sound or title under the playhead on the selected track (or any such track) there.
    bool SplitAtPlayhead();
    /// Set by the panel: asks for an animation file (`mustExist` for picking an existing one), a sound file, and
    /// opens a shot (by its Shots track and index) for editing.
    std::function<QString(const QString& title, bool mustExist)> onChooseAnimationFile;
    std::function<QString()> onChooseSoundFile;
    std::function<void(uint32_t track, size_t index)> onEnterShot;
    mutable std::map<QString, QPixmap> m_sprites;

    Mode m_mode;
    enum class Drag { None, Marquee, Move, Retime, Section } m_drag = Drag::None;
    QPoint m_pressPos;
    QPoint m_currentPos;
    double m_pressTime = 0.0;
    double m_pivot = 0.0;
    double m_span = 0.0;
    AnimationAsset m_dragBase;
    std::vector<AnimationEdit::KeyRef> m_dragKeys;
    std::optional<Hit> m_tickHit; ///< Sequence view: the key tick pressed, picked alone if the press is not a drag
    bool m_dragStarted = false;
};

/// The Curve Editor: the selected tracks' curves (all visible tracks when none is selected) on a value axis.
/// Drag keys in time and value, drag tangent handles (a key becomes User, or Broken with Alt), F frames the
/// curves, and extrapolation shows dashed beyond the keys.
class SequencerCurveView : public SequencerTimeWidget
{
    Q_OBJECT
public:
    SequencerCurveView(SequencerLayout* layout, QWidget* parent);
    void FrameCurves();
    double YAt(double value) const;
    double ValueAt(double y) const;
    QPointF KeyPoint(const CurveKey& key) const;
    QPointF HandlePoint(const AnimationCurve& curve, size_t index, bool out) const;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    struct Curve {
        uint32_t track;
        int lane;
        QColor colour;
    };
    std::vector<Curve> VisibleCurves() const;

    double m_valueCentre = 0.0;
    double m_pixelsPerUnit = 40.0;
    enum class Drag { None, Marquee, Keys, InHandle, OutHandle, PanValue } m_drag = Drag::None;
    QPoint m_pressPos;
    QPoint m_currentPos;
    AnimationEdit::KeyRef m_handleKey;
    AnimationAsset m_dragBase;
    std::vector<AnimationEdit::KeyRef> m_dragKeys;
    bool m_dragStarted = false;
    double m_panValueStart = 0.0;
};

/// Layers: clips played over the sequence's tracks with Override or Additive blending, a weight, a time offset
/// and an optional list of properties (the mask). Add a layer from a .heanim file or from the selected tracks.
class SequencerLayerView : public QWidget
{
    Q_OBJECT
public:
    SequencerLayerView(SequencerLayout* layout, QWidget* parent);
    void Refresh();
    std::function<QString()> chooseClipFile;

private:
    void ShowLayer(int index);
    SequencerLayout* m_layout;
    SequencerDocument* m_doc;
    QListWidget* m_list = nullptr;
    QWidget* m_details = nullptr;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_clip = nullptr;
    QComboBox* m_slot = nullptr;
    QComboBox* m_blend = nullptr;
    QDoubleSpinBox* m_weight = nullptr;
    QDoubleSpinBox* m_offset = nullptr;
    QLineEdit* m_mask = nullptr;
    QCheckBox* m_muted = nullptr;
    bool m_updating = false;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
