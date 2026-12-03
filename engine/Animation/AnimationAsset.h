/**
 * @file AnimationAsset.h
 * @brief Reusable animation data: clips (.heanim) and sequences (.hesequence). Tracks drive properties of bound
 *        objects with curves, or fire events, effects and character clips at keys. Clips address the object they
 *        are placed on ("Self") and its children by name, so one clip plays on any object with the same children.
 */

#pragma once

#include "AnimationCurve.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Hephaestus {

enum class AnimationAssetKind { Clip, Sequence };

enum class AnimationTrackKind {
    Property,      ///< curves on a registered property (AnimatableProperties.h)
    Rotation,      ///< Transform.rotation as three degree curves on shared key times, Smooth or Spin
    Discrete,      ///< Bool, Int or String property changed at keys
    Event,         ///< a script function called at each key (Play only)
    Effect,        ///< particle Play / Stop / Burst at each key
    CharacterClip, ///< a Character plays or cross-fades to a skeletal clip at each key
    Clips,         ///< reusable animation clips placed in time on the slot's object: arranged, trimmed, retimed,
                   ///< repeated and blended (sections)
    CameraCut,     ///< which bound camera the view comes from, from each key on, with an optional blend from the last
    Audio,         ///< sounds placed in time (music, dialogue, effects) with trim, fades, volume automation, subtitles
    Title,         ///< text on screen in time: titles, subtitles, credits, lower thirds, captions
    Shots,         ///< shots: sub-sequences placed in time, one playing at a time, each with its own tracks and cuts
    Motion,        ///< the slot's object follows a path, looks at an object or orbits one (MotionSettings)
};

/// What a Motion track does. FollowPath moves the object along the path object's points by curves[0] (progress,
/// 0 at the first point, 1 at the last); LookAt turns it to face another object; Orbit circles another object at
/// curves[0] degrees around it; Chase is a camera rig that rides with another object (a ship), placed by offset in
/// that object's own frame (behind, above, beside) and looking at it, leaning with it by bank.
enum class MotionKind { FollowPath, LookAt, Orbit, Chase };

struct MotionSettings {
    MotionKind kind = MotionKind::FollowPath;
    uint32_t target = 0;     ///< the slot of the path, of the object looked at, or of the orbit's centre
    bool orient = true;      ///< face the way it travels (FollowPath) or the centre (Orbit)
    float bank = 0.0f;       ///< 0..1: how far it leans into turns, from its speed and the turn (FollowPath)
    float lookAhead = 0.0f;  ///< progress ahead it faces (0.05 looks 5% of the path ahead; FollowPath)
    std::array<float, 3> offset{0.0f, 0.0f, 0.0f}; ///< along, up, across the path (or the chased object); or added to the target
    bool loop = false;       ///< progress past 1 starts the path again
    bool world = true;       ///< world space; off uses the path's own points as the object's local position
    float radius = 5.0f;     ///< Orbit
    float height = 0.0f;     ///< Orbit: above the centre
};

/// Smooth: the shortest, gimbal-free turn between key orientations. Spin: the angles as keyed, so 0 to 720
/// degrees is two full turns (and what the old Timeline did).
enum class RotationMode { Smooth, Spin };

enum class EffectAction { Play, Stop, Burst };

struct DiscreteKey {
    double time = 0.0;
    float value = 0.0f;  ///< Bool (0/1) and Int
    std::string text;    ///< String
};

struct EventKey {
    double time = 0.0;
    std::string function;     ///< called on the target's script with no arguments
    bool previewSafe = false; ///< also called while scrubbing in the editor
    bool essential = false;   ///< also called when the sequence is skipped (it sets state the game needs afterwards)
};

/// From `time` on, the view comes from the camera bound to slot `camera`; `blend` seconds move it smoothly from the
/// view before the cut (0 cuts at once).
struct CameraCutKey {
    double time = 0.0;
    uint32_t camera = 0;
    double blend = 0.0;
};

/// A sound placed in time. Sequence time `time` plays the sound from `trimIn`; it stops at time + length.
struct AudioSection {
    double time = 0.0;
    double length = 1.0;
    std::string sound;      ///< a project audio file
    double trimIn = 0.0;    ///< seconds into the sound where it starts
    float volume = 1.0f;
    double fadeIn = 0.0;
    double fadeOut = 0.0;
    std::string bus = "music";
    bool master = false;    ///< the sequence's clock follows this sound while it plays, so pictures stay in sync
    std::string subtitle;   ///< shown while it plays (dialogue)
    std::string speaker;
    bool muted = false;

    double End() const { return time + length; }
};

/// How a title looks: each style is a template with its own position, size and weight, which a title may override.
enum class TitleStyle { Title, Subtitle, Credits, LowerThird, Caption };

struct TitleSection {
    double time = 0.0;
    double length = 3.0;
    std::string text;       ///< several lines are separated by newlines
    TitleStyle style = TitleStyle::Title;
    float x = -1.0f;        ///< centre, 0..1 of the screen width; below 0 uses the style's
    float y = -1.0f;        ///< 0..1 of the screen height from the top; below 0 uses the style's
    float size = 0.0f;      ///< points at 1080 lines; 0 uses the style's
    uint32_t colour = 0xFFFFFFFFu; ///< 0xRRGGBBAA
    double fadeIn = 0.5;
    double fadeOut = 0.5;
    bool muted = false;

    double End() const { return time + length; }
};

struct EffectKey {
    double time = 0.0;
    EffectAction action = EffectAction::Play;
    int burst = 0; ///< Burst count; 0 uses the emitter's own burst
};

struct ClipKey {
    double time = 0.0;
    std::string clip;        ///< the Character's clip name
    float crossFade = 0.0f;  ///< seconds; 0 cuts
};

struct AnimationAsset;
enum class LayerBlend { Override, Additive };

/// One use of a reusable clip on a Clips track: where it starts, how long it plays, which part of the clip, how
/// fast, whether it repeats to fill its length, and how it blends in, out and over what is under it. The clip is
/// never changed by any of this.
struct AnimationSection {
    double time = 0.0;      ///< where it starts in the sequence (seconds); also its "key" time in the editor
    double length = 0.0;    ///< how long it plays, in sequence seconds; 0 when added plays the whole clip once
    std::string name;
    std::string clipPath;   ///< a .heanim; empty uses `clip`
    std::shared_ptr<const AnimationAsset> clip; ///< embedded, or loaded from clipPath
    double clipIn = 0.0;    ///< where in the clip it starts playing (trim)
    double speed = 1.0;     ///< 2 plays the clip twice as fast (retime)
    bool repeat = false;    ///< loop the clip (from clipIn) to fill the section's length
    double phase = 0.0;     ///< repeating sections: how far into the loop it starts (a split's second half)
    double blendIn = 0.0;   ///< seconds to fade in over what is under it
    double blendOut = 0.0;  ///< seconds to fade out at its end
    float weight = 1.0f;
    LayerBlend blend = LayerBlend::Override;
    bool muted = false;
    /// Shots: alternate versions of the shot (sequence files); `clipPath` is the one in use.
    std::vector<std::string> takes;

    double End() const { return time + length; }
};

/// The clip's length in its own seconds: its last key, or its duration when it has no keys.
double ClipLength(const AnimationAsset& clip);
/// Where in its clip a section is at sequence time `t`, and how strongly it applies there (0 outside it).
double SectionClipTime(const AnimationSection& section, double clipLength, double t);
float SectionWeight(const AnimationSection& section, double t);

struct AnimationTrack {
    AnimationTrackKind kind = AnimationTrackKind::Property;
    std::string name;      ///< shown in the editor; may be empty
    uint32_t slot = 0;     ///< which binding slot (a clip's only slot, 0, is the object it is placed on)
    std::string childPath; ///< a descendant of the slot's object by names ("Engine/Nacelle_L"); empty is the object
    std::string property;  ///< "Light.intensity"; Rotation tracks use "Transform.rotation"
    bool muted = false;
    bool solo = false;     ///< when any track is solo, only solo tracks play
    bool locked = false;   ///< the editor will not change its keys
    uint32_t colour = 0;   ///< 0xRRGGBB shown in the editor; 0 uses the kind's colour
    std::string group;     ///< a folder in the editor's track list
    std::array<AnimationCurve, 4> curves; ///< one per channel of the property
    RotationMode rotationMode = RotationMode::Smooth;
    /// Transform.position tracks: the object turns to face the way its keyed path goes (+X forward, upright; a
    /// camera looks along it), instead of keeping the rotation it is given.
    bool faceTravel = false;
    std::vector<DiscreteKey> discrete;
    std::vector<EventKey> events;
    std::vector<EffectKey> effects;
    std::vector<ClipKey> clips;
    std::vector<AnimationSection> sections; ///< Clips and Shots tracks, sorted by start time
    std::vector<CameraCutKey> cuts;
    std::vector<AudioSection> audio;        ///< curves[0], when keyed, is the track's volume over sequence time
    std::vector<TitleSection> titles;
    MotionSettings motion;                  ///< Motion tracks; curves[0] is progress (FollowPath) or angle (Orbit)

    /// Time of the first and last key over all of the track's data.
    bool KeyRange(double& first, double& last) const;
};

/// What a sequence's slot refers to in a scene, tried in order: a stable entity id, a path of names from the
/// scene root ("Voyager/Bridge"), then the first entity with the plain name. A `self` slot is the object playing
/// the sequence.
struct BindingSlot {
    std::string name;
    uint64_t stableId = 0;
    std::string path;
    bool self = false;
};

/// Another clip played on top of the asset's own tracks: Override moves values toward the layer's by its weight;
/// Additive adds weight times the layer's change from its own first keys. `properties`, when not empty, limits the
/// layer to those "Component.path" properties.
struct AnimationLayer {
    std::string name;
    std::string clipPath;                       ///< a .heanim, or empty to use `clip`
    std::shared_ptr<const struct AnimationAsset> clip; ///< loaded or embedded clip
    uint32_t slot = 0;
    LayerBlend blend = LayerBlend::Override;
    AnimationCurve weight;                      ///< 0..1 over the asset's time; no keys means 1
    double offset = 0.0;                        ///< asset time at which the layer clip starts
    std::vector<std::string> properties;
    bool muted = false;
};

/// A named point in time, for finding your way around a sequence (and for cue points later).
struct AnimationMarker {
    double time = 0.0;
    std::string name;
};

struct AnimationAsset {
    AnimationAssetKind kind = AnimationAssetKind::Clip;
    std::string name;
    double duration = 5.0;
    double frameRate = 30.0; ///< for display and snapping; times are seconds
    std::vector<BindingSlot> bindings; ///< sequences only; a clip has one implicit slot, its object
    std::vector<AnimationTrack> tracks;
    std::vector<AnimationLayer> layers;
    std::vector<AnimationMarker> markers;
    /// The part the editor previews and loops; rangeEnd <= rangeStart means the whole asset.
    double rangeStart = 0.0;
    double rangeEnd = 0.0;
    /// Cinematics: black bars for this picture shape while it plays (2.39 is scope); 0 shows the whole screen.
    float letterbox = 0.0f;
    /// A scene loaded when the sequence finishes, so one cinematic continues in the next scene, or ends in gameplay.
    std::string nextScene;
    /// The scene loaded when the sequence is skipped; empty loads nextScene. A master sequence spanning several scenes
    /// names its last scene's nextScene here, so skipping anywhere ends where watching does.
    std::string skipScene;

    uint32_t SlotCount() const { return kind == AnimationAssetKind::Clip ? 1u : static_cast<uint32_t>(bindings.size()); }
};

/// JSON text of an asset, and back. Read fails (with `error`) on malformed files, unknown track kinds or slots out
/// of range; unknown fields are ignored so newer files still load what this version understands.
std::string WriteAnimationAsset(const AnimationAsset& asset);
bool ReadAnimationAsset(const std::string& text, AnimationAsset& asset, std::string& error);
bool SaveAnimationAsset(const std::filesystem::path& file, const AnimationAsset& asset, std::string& error);
bool LoadAnimationAsset(const std::filesystem::path& file, AnimationAsset& asset, std::string& error);

const char* AnimationTrackKindName(AnimationTrackKind kind);
const char* TitleStyleName(TitleStyle style);
bool ParseTitleStyle(const std::string& name, TitleStyle& out);

/// How visible a section that fades in and out is at time `t`: 0 outside it.
float FadeWeight(double start, double end, double fadeIn, double fadeOut, double t);

} // namespace Hephaestus
