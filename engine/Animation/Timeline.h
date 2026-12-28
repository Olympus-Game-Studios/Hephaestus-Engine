/**
 * @file Timeline.h
 * @brief Timeline component and playback: keyframed transforms, character clips, script events and particle
 *        triggers on other entities, played from one "director" entity.
 */

#pragma once

#include "../Core/Math.h"

#include <functional>
#include <string>
#include <vector>

class Scene;
class Entity;

namespace Hephaestus {

enum class TimelineTrackType { Transform, Animation, Event, Effect };

/// How a transform key moves on to the next key.
enum class TimelineEase { Linear, Smooth, Step };

enum class TimelineEffectAction { Play, Stop, Burst };

/// One key. Which fields count depends on the track type:
/// Transform: position, rotation (Euler radians, as TransformComponent), scale, ease.
/// Animation: text = clip name, value = crossfade seconds (0 cuts).
/// Event: text = function on the target's script, called with no arguments.
/// Effect: action, value = burst count (0 uses the emitter's own burst).
struct TimelineKey {
    float time = 0.0f;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 rotation{0.0f, 0.0f, 0.0f};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    TimelineEase ease = TimelineEase::Linear;
    std::string text;
    float value = 0.0f;
    TimelineEffectAction action = TimelineEffectAction::Play;
};

struct TimelineTrack {
    TimelineTrackType type = TimelineTrackType::Transform;
    /// Entity name; empty is the timeline's own entity. A group moves with a transform track on its parent.
    std::string target;
    bool muted = false;
    /// Transform tracks, 0-100: 0 follows the keys and their eases, 50 is a smooth curve through every key, and 100
    /// is a straight move from the first key to the last (values between blend). Applied when sampling; keys stay.
    float smoothing = 0.0f;
    std::vector<TimelineKey> keys; ///< kept sorted by time
};

struct TimelineComponent {
    float duration = 5.0f;
    float speed = 1.0f;
    bool playOnStart = false;
    bool loop = false;
    std::vector<TimelineTrack> tracks;

    // Runtime-only state
    float time = 0.0f;
    bool playing = false;
    bool started = false;
    bool fireStartKeys = false;
};

const char* TimelineTrackTypeName(TimelineTrackType type);
bool ParseTimelineTrackType(const std::string& name, TimelineTrackType& out);
const char* TimelineEaseName(TimelineEase ease);
bool ParseTimelineEase(const std::string& name, TimelineEase& out);
const char* TimelineEffectActionName(TimelineEffectAction action);
bool ParseTimelineEffectAction(const std::string& name, TimelineEffectAction& out);

/// Calls `function` on `target`'s script; set by the host that runs scripts.
using TimelineEventHandler = std::function<void(Entity target, const std::string& function)>;

namespace Timeline {

/// The entity a track drives, or a null Entity when its target name is not in the scene.
Entity ResolveTarget(Scene& scene, Entity owner, const TimelineTrack& track);

/// Sorts keys by time (stable, so keys at one time keep their order).
void SortKeys(TimelineTrack& track);

/// Transform at `time` from a transform track's keys and smoothing (held before the first and after the last key).
bool SampleTransform(const TimelineTrack& track, float time, Vec3& position, Vec3& rotation, Vec3& scale);

/// Poses everything the timeline drives as it is at `time`: transform tracks, and each character on its latest
/// clip key sampled at the time since that key. Fires nothing; the editor scrubs with it.
void Evaluate(Scene& scene, Entity owner, TimelineComponent& timeline, float time);

/// Starts playing from `time` (clamped to the duration).
void Play(TimelineComponent& timeline, float time = 0.0f);
void Stop(TimelineComponent& timeline);

/// Play-mode tick: starts playOnStart timelines, advances playing ones, applies transforms, and fires the clip,
/// event and effect keys passed this frame (a loop fires the keys on both sides of the wrap).
void Tick(Scene& scene, float dt, const TimelineEventHandler& onEvent);

} // namespace Timeline
} // namespace Hephaestus
