/**
 * @file AnimationEditing.h
 * @brief Edits to animation assets that the Sequencer, the Inspector's key buttons, Auto Key, Quick Animate and
 *        automation all use, so every way of animating changes the data the same way. Qt-free.
 */

#pragma once

#include "AnimatableProperties.h"
#include "AnimationAsset.h"

#include <optional>
#include <string>
#include <vector>

class Entity;
class Scene;

namespace Hephaestus::AnimationEdit {

/// One key: a track, a lane (0-3 for a curve channel; kEventLane for the track's discrete, event, effect or clip
/// keys) and its index in that lane.
constexpr int kEventLane = 4;
struct KeyRef {
    uint32_t track = 0;
    int lane = 0;
    size_t index = 0;
    bool operator==(const KeyRef& o) const { return track == o.track && lane == o.lane && index == o.index; }
};

/// Key times in a track's lane (curve keys or the event-like keys), sorted.
std::vector<double> LaneTimes(const AnimationTrack& track, int lane);
/// The lanes a track shows: its property's channels (0..n-1) for curve tracks, {kEventLane} for the others.
std::vector<int> Lanes(const AnimationTrack& track);
bool IsCurveLane(const AnimationTrack& track, int lane);

/// The track for (kind, slot, child, property), made when missing. New rotation tracks are Smooth unless told.
uint32_t FindOrAddTrack(AnimationAsset& asset, AnimationTrackKind kind, uint32_t slot, const std::string& child,
                        const std::string& property, RotationMode rotationMode = RotationMode::Smooth);

/// The slot bound to `entity` (by stable id, which it is given), made when missing; `self` when it is the owner.
uint32_t BindEntity(AnimationAsset& asset, Scene& scene, Entity entity, Entity owner);

struct KeyResult {
    uint32_t track = 0;
    AnimValue value{}; ///< what was keyed (rotation after unwinding)
};

/// Keys a property at `time` with `value` (all channels), as the Inspector's key button and automation do. A
/// Smooth rotation key is unwound to the turn nearest the key before it, so a gizmo's 350 after 0 is -10. Discrete
/// properties (bool, int, text) get step keys. Fails with `error` for unknown properties or bad slots.
std::optional<KeyResult> KeyProperty(AnimationAsset& asset, uint32_t slot, const std::string& child,
                                     const std::string& property, double time, const AnimValue& value,
                                     const std::string& text, CurveInterpolation interpolation, std::string& error,
                                     std::optional<RotationMode> newRotationMode = std::nullopt);

/// Keys the entity's current value of `property` (the Inspector's diamond and Auto Key).
std::optional<KeyResult> KeyCurrentValue(AnimationAsset& asset, uint32_t slot, const std::string& child, Entity target,
                                         const AnimatableProperty& property, double time, std::string& error);

/// Whether the track has a key at `time` on any lane (within half a millisecond).
bool HasKeyAt(const AnimationTrack& track, double time);

void DeleteKeys(AnimationAsset& asset, std::vector<KeyRef> keys);
/// Moves keys by `deltaTime` (and curve keys by `deltaValue`); keys landing on another key replace it. Returns
/// the moved keys' new references.
std::vector<KeyRef> MoveKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys, double deltaTime, float deltaValue);
/// Scales the keys' times about `pivot` (retime): 2 makes the selection last twice as long.
std::vector<KeyRef> ScaleKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys, double pivot, double factor);

void SetInterpolation(AnimationAsset& asset, const std::vector<KeyRef>& keys, CurveInterpolation interpolation);
/// Auto and Clamped recompute slopes from the neighbours; User and Broken keep the current slopes as authored.
void SetTangentMode(AnimationAsset& asset, const std::vector<KeyRef>& keys, TangentMode mode);
/// Sets a key's handles as dragged in the curve editor: the key becomes User (both sides move together) unless
/// it is Broken; weights apply when `weighted`.
void SetTangents(AnimationAsset& asset, const KeyRef& key, float inSlope, float outSlope, std::optional<float> inWeight,
                 std::optional<float> outWeight);
void SetWeighted(AnimationAsset& asset, const std::vector<KeyRef>& keys, bool weighted);
void SetExtrapolation(AnimationAsset& asset, uint32_t track, int lane, std::optional<Extrapolation> pre,
                      std::optional<Extrapolation> post);

/// Removes curve keys that the curve without them stays within `tolerance` of (sampled), keeping the first, last
/// and every local extreme. Returns how many were removed.
size_t ReduceKeys(AnimationCurve& curve, float tolerance);

/// A track's smoothing (0-100, the LegacySmoothing modifier on its keyed curves): 0 follows the keys, 50 is a smooth
/// curve through every key, 100 moves straight from the first key to the last. The keys are kept.
float Smoothing(const AnimationTrack& track);
/// Sets the smoothing of every keyed curve of `track` (0 removes it). Returns false when nothing changed.
bool SetSmoothing(AnimationAsset& asset, uint32_t track, float amount);

/// Turns what a track's curve modifiers add into plain keys, one per frame at `frameRate` from `from` to `to` (the
/// asset's whole length when to <= from), and removes the modifiers. Returns how many curves were baked.
size_t BakeModifiers(AnimationAsset& asset, uint32_t track, double frameRate, double from = 0.0, double to = 0.0);

/// Turns a Motion track (follow path, look at, orbit) into Transform.position and Transform.rotation keys, one per
/// frame, as the motion places the object in this scene, and removes the Motion track.
bool BakeMotion(AnimationAsset& asset, Scene& scene, Entity owner, uint32_t track, double frameRate, double from, double to,
                std::string& error);

/// Values of one property recorded over time (a take).
struct RecordedChannel {
    std::string property;
    std::vector<std::pair<double, AnimValue>> samples; ///< (time, value), in time order
    std::vector<std::pair<double, std::string>> text;  ///< string properties
};
/// Writes a take as keys on the slot's object: keys already in its time range are replaced, the values are smoothed
/// (0 none, 1 strong) and keys the result stays within `tolerance` of are removed. Channels that never changed are
/// skipped. Returns the track written, or nothing.
std::optional<uint32_t> ApplyRecording(AnimationAsset& asset, uint32_t slot, const RecordedChannel& channel, float smoothing,
                                       float tolerance, std::string& error);

/// Copied keys, with times relative to the earliest, remembered by track and lane.
struct Clipboard {
    struct Item {
        uint32_t track = 0;
        int lane = 0;
        double time = 0.0;
        CurveKey curve;
        DiscreteKey discrete;
        EventKey event;
        EffectKey effect;
        ClipKey clip;
        AnimationSection section;
        CameraCutKey cut;
        AudioSection audio;
        TitleSection title;
    };
    std::vector<Item> items;
    bool Empty() const { return items.empty(); }
};
Clipboard CopyKeys(const AnimationAsset& asset, const std::vector<KeyRef>& keys);
/// Pastes at `time` onto the same tracks (when `targetTrack` is empty) or with the earliest copied track mapped
/// to `targetTrack`; returns the pasted keys.
std::vector<KeyRef> PasteKeys(AnimationAsset& asset, const Clipboard& clipboard, double time,
                              std::optional<uint32_t> targetTrack = std::nullopt);

/// Ripple: pushes every key at or after `at` later by `amount` seconds (markers too).
void InsertTime(AnimationAsset& asset, double at, double amount);
/// Ripple: deletes keys between `from` and `to` and pulls later keys earlier to close the gap.
void RemoveTime(AnimationAsset& asset, double from, double to);
/// Trim: deletes the tracks' keys before `from` and after `to`, keyed at both ends first so the motion between
/// them does not change.
void TrimTracks(AnimationAsset& asset, const std::vector<uint32_t>& tracks, double from, double to);
/// Copies keys to just after the selection (Ctrl+D); returns the copies.
std::vector<KeyRef> DuplicateKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys, double frame);

// ── Clip sections ───────────────────────────────────────────────────────────

/// Places a reusable clip on the slot's object at `time` (its Clips track is made when missing); the section
/// plays the whole clip once unless `length` is given. Returns the track and the section's index.
std::pair<uint32_t, size_t> AddSection(AnimationAsset& asset, uint32_t slot, AnimationSection section);
/// Cuts a section in two at `time`: the second half continues exactly where the first stops (same clip time,
/// speed, repeat and blend). False when `time` is not inside it.
bool SplitSection(AnimationAsset& asset, uint32_t track, size_t index, double time);
/// Moves tracks of one object into a new clip (embedded, or saved at `clipPath` when given) and puts a section
/// playing it where they were, so the motion is unchanged and now reusable. Fails with `error` for tracks of
/// different objects. Returns the new Clips track.
std::optional<uint32_t> MakeClipFromTracks(AnimationAsset& asset, const std::vector<uint32_t>& tracks, const std::string& name,
                                           std::shared_ptr<const AnimationAsset>* clipOut, std::string& error);

/// Whether two tracks hold exactly the same data (for recording only what an edit changed).
bool SameTrack(const AnimationTrack& a, const AnimationTrack& b);

/// Removes a track (and nothing else).
void RemoveTrack(AnimationAsset& asset, uint32_t track);

/// The latest key time over the asset (0 when empty).
double LastKeyTime(const AnimationAsset& asset);

// ── Quick Animate ───────────────────────────────────────────────────────────

enum class QuickAnimation { FlyBy, Orbit, Spin, Bob, Pulse, Fade, Flicker };
const char* QuickAnimationName(QuickAnimation kind);

struct QuickAnimateOptions {
    double start = 0.0;
    double duration = 4.0;
    float amount = 1.0f; ///< scales the motion: distance, height, brightness change
};

/// Adds ordinary keys that animate `target` (bound to `slot`) from its current state, so the result edits like
/// any other animation: Fly-by (a straight pass with a bank), Orbit (a circle around its position, a Spin
/// rotation facing along the path), Spin (one full Spin turn on Y), Bob (up and down, cycling), Pulse (scale up
/// and back, cycling), Fade (a material's opacity, or a light's intensity, to 0) and Flicker (a light's
/// intensity stepping). Fails with `error` when the target lacks what the animation needs.
bool QuickAnimate(AnimationAsset& asset, uint32_t slot, Entity target, QuickAnimation kind,
                  const QuickAnimateOptions& options, std::string& error);

} // namespace Hephaestus::AnimationEdit
