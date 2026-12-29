/**
 * @file Timeline.h
 * @brief Timeline component and playback: keyframed transforms, character clips, script events and particle
 *        triggers on other entities, played from one "director" entity.
 */

#pragma once

#include "../Core/Math.h"
#include "AnimationAsset.h"
#include "SequencePlayer.h"

#include <functional>
#include <string>
#include <vector>

class AudioEngine;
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
    /// Tracks beyond what the Timeline panel edits (any animatable property, discrete keys, layers), bound by the
    /// sequence's own slots and played together with `tracks`. Saved with the scene.
    AnimationAsset sequence{AnimationAssetKind::Sequence};
    /// A .hesequence or .heanim the timeline plays too (portable path); shared by every timeline that names it.
    std::string animationPath;
    /// This scene's bindings for the asset's slots, by slot name, where they differ from the asset's own.
    std::vector<BindingSlot> bindingOverrides;
    /// Cinematics: while it plays, gameplay input is ignored (the player can still skip when skippable).
    bool blockInput = false;
    /// The player can skip it (Escape, Enter, Space, or a gamepad's Start or A, or the SkipCinematic action); skipping
    /// ends in the state watching to the end gives.
    bool skippable = false;
    /// Starts playing the first time something enters the trigger collider of the entity with this name.
    std::string startTrigger;

    // Runtime-only state
    float time = 0.0f;
    bool playing = false;
    bool started = false;
    bool fireStartKeys = false;
    /// `tracks` converted for the sequence player; rebuilt when playback starts and on every editor Evaluate.
    AnimationAsset compiled;
    bool compiledValid = false;
    std::vector<SequenceRestValue> rest;
    bool paused = false;
    bool skipRequested = false;
    bool engaged = false; ///< holding the view, sounds or the screen; released when it stops
    struct Voice {
        size_t track = 0;
        size_t section = 0;
        uint32_t handle = 0;
        bool paused = false;
    };
    std::vector<Voice> voices;
};

/// What the playing cinematic asks of the host this frame: letterbox and titles to draw, whether gameplay input is
/// ignored, whether it can be skipped, and a scene to load next. Kept in the scene's registry context.
struct CinematicState {
    entt::entity owner = entt::null;
    bool blockInput = false;
    bool skippable = false;
    float letterbox = 0.0f;
    std::vector<ActiveTitle> titles;
    std::vector<ActiveTitle> warmTitles; ///< titles coming up, drawn invisibly so their fonts are ready in time
    std::string requestScene; ///< the host loads it and clears this
    std::string upcomingScene; ///< where the playing cinematic goes when it ends: the host prepares it meanwhile
    bool skipHeld = false;    ///< a skip control was down last frame (skips on press, not hold)
    /// Playback measurement: how far the picture's own clock was from the master sound this frame before it followed
    /// it (seconds; 0 without a master sound). Real-time benchmarks report its largest value.
    double audioDrift = 0.0;
};

CinematicState* GetCinematicState(Scene& scene);

const char* TimelineTrackTypeName(TimelineTrackType type);
bool ParseTimelineTrackType(const std::string& name, TimelineTrackType& out);
const char* TimelineEaseName(TimelineEase ease);
bool ParseTimelineEase(const std::string& name, TimelineEase& out);
const char* TimelineEffectActionName(TimelineEffectAction action);
bool ParseTimelineEffectAction(const std::string& name, TimelineEffectAction& out);

/// Calls `function` on `target`'s script; set by the host that runs scripts.
using TimelineEventHandler = SequenceEventHandler;

namespace Timeline {

/// The entity a track drives, or a null Entity when its target name is not in the scene.
Entity ResolveTarget(Scene& scene, Entity owner, const TimelineTrack& track);

/// Sorts keys by time (stable, so keys at one time keep their order).
void SortKeys(TimelineTrack& track);

/// Transform at `time` from a transform track's keys and smoothing (held before the first and after the last key).
/// The original evaluator, kept as the reference the converted sequence is tested against.
bool SampleTransform(const TimelineTrack& track, float time, Vec3& position, Vec3& rotation, Vec3& scale);

/// Poses everything the timeline drives as it is at `time`: transform tracks, and each character on its latest
/// clip key sampled at the time since that key. Fires nothing; the editor scrubs with it.
void Evaluate(Scene& scene, Entity owner, TimelineComponent& timeline, float time);

/// Starts playing from `time` (clamped to the duration).
void Play(TimelineComponent& timeline, float time = 0.0f);
/// Stops; the next Tick gives back the view, stops its sounds and clears its titles.
void Stop(TimelineComponent& timeline);
/// Holds playback where it is (sounds pause too) and carries on from there.
void Pause(TimelineComponent& timeline);
void Resume(TimelineComponent& timeline);
/// Moves a playing or paused timeline to `time` without firing the keys in between; sounds follow.
void Seek(TimelineComponent& timeline, float time);
/// Ends it on the next Tick as watching to the end would: essential events fire, the last effect and clip states
/// are set, everything is posed at the end, and the skip scene (or next scene) loads.
void Skip(TimelineComponent& timeline);
/// True while a cinematic holds the screen, or one that plays on start has not had its first frame yet (so a game's
/// own menus can stay out of its way from the first frame).
bool IsCinematicActive(Scene& scene);
/// Plays timelines whose startTrigger names `trigger` and that have not played yet.
void NotifyTriggerEntered(Scene& scene, Entity trigger);

/// Play-mode tick: starts playOnStart timelines, advances playing ones, applies transforms, and fires the clip,
/// event and effect keys passed this frame (a loop fires the keys on both sides of the wrap). With `audio`, audio
/// tracks play, and a master sound drives the clock unless `audioLeads` is false (a fixed-step run, whose game time
/// is not the sound's real time). Fills the scene's CinematicState.
void Tick(Scene& scene, float dt, const TimelineEventHandler& onEvent, AudioEngine* audio = nullptr, bool audioLeads = true);

/// Stops every timeline's sounds and gives back the view (leaving Play).
void ReleaseAll(Scene& scene, AudioEngine* audio);

} // namespace Timeline
} // namespace Hephaestus
