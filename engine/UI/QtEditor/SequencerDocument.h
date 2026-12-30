#pragma once

/**
 * @file SequencerDocument.h
 * @brief What the Sequencer is editing and showing: the animation of one Timeline (its own sequence, or the
 *        .heanim/.hesequence file it plays), the playhead, selection, Auto Key and the editor preview. Every view
 *        (Sequence, Dope Sheet, Curves, Layers), the Inspector's key diamonds and Quick Animate edit through it,
 *        so they agree, every change is one undo step, and previewing never changes the saved scene.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "../../Animation/AnimationEditing.h"
#include "../../Animation/SequencePlayer.h"
#include "../../Core/Math.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <entt/entt.hpp>

#include <functional>
#include <map>
#include <set>

class Scene;
class AudioEngine;

namespace Hephaestus {
class EditorContext;
struct TimelineComponent;

namespace QtEditor {

class SequencerDocument : public QObject
{
    Q_OBJECT
public:
    enum class Source { Embedded, File };
    /// How a property shows beside the Inspector: not animated, animated (no key at the playhead), keyed at the
    /// playhead, or changed from its animated value and not keyed yet.
    enum class KeyState { NotAnimated, Animated, KeyHere, Changed };

    SequencerDocument(std::function<EditorContext*()> context, std::function<bool()> isPlaying, QObject* parent = nullptr);
    ~SequencerDocument() override;
    /// The editor's Sequencer document, for the Inspector's key diamonds (null before the Sequencer exists).
    static SequencerDocument* Active();

    // ── What is open ──
    /// Opens the Timeline on `owner` (its file when it plays one, else its own sequence). Null closes.
    void Open(entt::entity owner);
    void Close();
    /// Reads the animation again when undo, redo or a reload replaced the scene's contents.
    void Sync();
    /// Reads the animation again from the Timeline or file (after an undo step changed it).
    void Reload();
    bool IsOpen() const;
    Scene* GetScene() const;
    entt::entity Owner() const { return m_owner; }
    TimelineComponent* Timeline() const;
    Source GetSource() const { return m_source; }
    QString FilePath() const { return m_filePath; }
    /// The timeline's own sequence, or the file (made with an empty sequence when it does not exist).
    void UseEmbedded();
    bool UseFile(const QString& portablePath, QString* error = nullptr);
    /// Moves the Timeline panel's old tracks into the sequence so the Sequencer edits them (one undo step).
    bool ConvertLegacyTracks();
    bool HasLegacyTracks() const;
    QString Title() const;
    /// Edits a shot's sequence file (a Shots track's section) in place of the timeline's own animation, previewed on
    /// its own; ExitShot goes back to the sequence it is in.
    bool EnterShot(uint32_t track, size_t index);
    void ExitShot();
    bool InShot() const { return !m_shotStack.empty(); }
    /// Adds a Timeline to `entity` (or uses its own) and opens it.
    bool CreateTimelineOn(entt::entity entity);

    const AnimationAsset& Asset() const { return m_asset; }
    /// Applies `fn` to the asset as one undo step, saves it (scene or file) and refreshes every view.
    bool Edit(const QString& label, const std::function<bool(AnimationAsset&)>& fn);

    // ── Time and playback ──
    double Time() const { return m_time; }
    void SetTime(double time);
    /// Lets the editor preview the sequence's audio: a short snippet under the playhead while scrubbing, and the
    /// audio sections in time while previewing (Play itself plays them through the runtime).
    std::function<AudioEngine*()> audio;
    double Duration() const;
    /// Sets how long the sequence (or the open shot) is: one undo step. Keys after the end stay but do not play.
    void SetDuration(double seconds);
    double FrameRate() const { return m_asset.frameRate > 0.0 ? m_asset.frameRate : 30.0; }
    double SnapTime(double time) const;
    bool Snapping() const { return m_snap; }
    void SetSnapping(bool on);
    bool ShowFrames() const { return m_showFrames; }
    void SetShowFrames(bool frames);
    bool Playing() const { return m_playing; }
    void SetPlaying(bool playing);
    bool Looping() const { return m_loop; }
    void SetLooping(bool loop);
    /// Puts the scene back as it was before previewing (stop, Play, switching scenes).
    void EndPreview();
    bool Previewing() const { return m_preview.Active(); }

    // ── Selection ──
    const std::vector<AnimationEdit::KeyRef>& SelectedKeys() const { return m_keys; }
    void SetSelectedKeys(std::vector<AnimationEdit::KeyRef> keys);
    bool IsSelected(const AnimationEdit::KeyRef& key) const;
    const std::set<uint32_t>& SelectedTracks() const { return m_tracks; }
    void SetSelectedTracks(std::set<uint32_t> tracks);
    /// The entity selected in the editor (keys added from the Sequencer go to it).
    void SetEditorSelection(entt::entity entity);
    entt::entity EditorSelection() const { return m_editorSelection; }
    /// The entity a slot resolves to now, or null (a missing binding).
    entt::entity SlotEntity(uint32_t slot) const;

    // ── Keying ──
    bool AutoKey() const { return m_autoKey; }
    void SetAutoKey(bool on);
    KeyState StateOf(entt::entity entity, const std::string& property) const;
    /// Several properties as one (the whole transform): keyed here when all are, changed when any is.
    KeyState StateOf(entt::entity entity, const std::vector<std::string>& properties) const;
    /// The Inspector's diamond: keys the property's current value at the playhead, or removes the key there.
    void ToggleKey(entt::entity entity, const std::string& property);
    /// Keys them all at the playhead as one undo step, or removes their keys there when all are keyed.
    void ToggleKeys(entt::entity entity, const std::vector<std::string>& properties);
    /// Keys these properties of the entity at the playhead (one undo step), creating its sequence if needed.
    void KeyProperties(entt::entity entity, const std::vector<std::string>& properties);
    /// Keys every animated property of the entity, or its transform when none is (the K shortcut).
    void KeySelection();
    bool QuickAnimate(entt::entity entity, AnimationEdit::QuickAnimation kind, QString* error = nullptr);

    // ── Recording ──
    /// Records the entities' animatable properties from the playhead in real time until StopRecording, then writes
    /// them as keys (smoothed and reduced, one undo step). With `viewportCameraInto` (a camera), the editor's
    /// viewport camera drives that camera while recording, so a camera move is flown by hand. Started in Play, it
    /// records gameplay and writes the keys when Play stops.
    bool StartRecording(std::vector<entt::entity> entities, entt::entity viewportCameraInto = entt::null);
    void StopRecording();
    bool Recording() const { return m_recording; }
    float recordSmoothing = 0.3f; ///< 0 keeps every wobble, 1 smooths over a quarter of a second
    float recordTolerance = 0.01f; ///< how far the reduced keys may stray from what was recorded
    /// The editor's viewport camera: world position and yaw/pitch in degrees (set by the editor).
    std::function<bool(Vec3& position, float& yawDegrees, float& pitchDegrees)> viewportCamera;

    // ── Motion trail ──
    bool ShowMotionTrail() const { return m_showTrail; }
    void SetShowMotionTrail(bool on);
    /// The editor selection's world position at each frame of the sequence and whether a key is there; empty when
    /// it is not moved by the sequence (or the trail is off).
    void MotionTrail(std::vector<Vec3>& positions, std::vector<bool>& keyed);
    /// Dragging a position key's dot on the trail in the viewport moves that key: BeginTrailDrag takes the key dot
    /// within `radius` pixels of (x, y) (`viewProj` maps world to clip space, screen y down), DragTrailKey moves it
    /// on the plane facing the first ray, EndTrailDrag writes it as one undo step (false puts it back).
    bool BeginTrailDrag(const Mat4& viewProj, float x, float y, float width, float height, const Vec3& rayDirection,
                        float radius = 12.0f);
    void DragTrailKey(const Vec3& rayOrigin, const Vec3& rayDirection);
    void EndTrailDrag(bool commit);
    bool TrailDragging() const { return m_trailDrag.active; }
    Vec3 TrailDragPosition() const { return m_trailDrag.current; } ///< where the dragged dot is now

    // ── Baking ──
    bool BakeTrackModifiers(uint32_t track);
    bool BakeMotionTrack(uint32_t track);

    // ── Clipboard ──
    void CopySelection();
    void Paste();
    bool CanPaste() const { return !m_clipboard.Empty(); }
    void DeleteSelection();

signals:
    void opened();
    void assetChanged();
    void timeChanged(double time);
    void selectionChanged();
    void stateChanged(); ///< playing, looping, Auto Key, snapping, frames or preview changed
    void message(const QString& text);
    void watched(); ///< every tenth of a second: values may have changed (the key diamonds look again)
    void trailChanged(); ///< the motion trail should be drawn again

private:
    EditorContext* Context() const;
    bool ResolveOwner();
    void Compile();
    void Refreshed();
    void ApplyPreview();
    void Tick();
    void WatchForChanges();
    void InstallPreviewHook();
    std::optional<uint32_t> SlotOf(entt::entity entity, bool bind);
    const AnimationTrack* TrackFor(entt::entity entity, const std::string& property, uint32_t* index = nullptr) const;
    bool EvaluatedValue(entt::entity entity, const std::string& property, AnimValue& value) const;

    std::function<EditorContext*()> m_context;
    std::function<bool()> m_isPlaying;
    Scene* m_scene = nullptr;
    entt::entity m_owner = entt::null;
    uint64_t m_ownerId = 0; ///< the owner's stable id, to find it again after undo reloads the scene
    Source m_source = Source::Embedded;
    QString m_filePath;
    AnimationAsset m_asset;
    AnimationAsset m_compiled; ///< everything the timeline plays, when it is more than m_asset
    const AnimationAsset* m_previewAsset = &m_compiled; ///< what previews: m_asset itself, or m_compiled
    AnimationPreview m_preview;
    std::vector<uint32_t> m_audioVoices;   // sounds the editor preview started
    double m_audioTime = -1.0;             // where preview playback last started its sections
    void PlayAudioAt(double time, double previousTime, double snippetSeconds);
    void StopPreviewAudio();

    double m_time = 0.0;
    bool m_playing = false;
    bool m_loop = true;
    bool m_snap = true;
    bool m_showFrames = false;
    bool m_autoKey = false;
    QTimer m_playTimer;
    QTimer m_watchTimer;
    QElapsedTimer m_clock;

    std::vector<AnimationEdit::KeyRef> m_keys;
    std::set<uint32_t> m_tracks;
    entt::entity m_editorSelection = entt::null;
    AnimationEdit::Clipboard m_clipboard;
    struct ShotReturn {
        Source source = Source::Embedded;
        QString filePath;
        double time = 0.0;
        QString name;
    };
    std::vector<ShotReturn> m_shotStack;
    // Recording: what each recorded object's properties did, found again by stable id or name after Play.
    struct RecordedObject {
        uint64_t stableId = 0;
        std::string name;
        entt::entity handle = entt::null;
        std::vector<const AnimatableProperty*> properties;
        std::vector<AnimationEdit::RecordedChannel> channels;
    };
    void RecordSample();
    void CommitTake();
    void ScheduleTrail();
    std::vector<RecordedObject> m_take;
    bool m_recording = false;
    bool m_recordingInPlay = false;
    double m_recordStart = 0.0;
    entt::entity m_recordCamera = entt::null;
    QElapsedTimer m_recordClock;
    QTimer m_recordTimer;
    QTimer m_trailTimer;
    bool m_showTrail = true;
    struct TrailKey {
        double time = 0.0;
        Vec3 world;
    };
    std::vector<TrailKey> m_trailKeys; ///< the selection's position keys on the last trail drawn
    std::vector<Vec3> m_trailPositions; ///< the last trail drawn (kept while a key is dragged)
    std::vector<bool> m_trailKeyed;
    struct {
        bool active = false;
        double time = 0.0;
        Vec3 start, normal, current;
    } m_trailDrag;
    /// Values seen after the last preview or key, to notice edits for Auto Key.
    std::map<std::pair<entt::entity, const AnimatableProperty*>, AnimValue> m_seen;
    std::set<const AnimatableProperty*> m_pendingKeys; ///< changed, keyed once the change settles
    uint64_t m_seenGeneration = 0;
    uint64_t m_loadedGeneration = 0;
    bool m_applying = false;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
