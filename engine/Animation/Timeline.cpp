/**
 * @file Timeline.cpp
 * @brief Timeline evaluation and play-mode tick.
 */

#include "Timeline.h"

#include "LegacyTimeline.h"
#include "../Audio/AudioEngine.h"
#include "../Scene/ActiveCameraSync.h"
#include "../Scene/Components.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace Hephaestus {

const char* TimelineTrackTypeName(TimelineTrackType type)
{
    switch (type) {
    case TimelineTrackType::Animation: return "Animation";
    case TimelineTrackType::Event: return "Event";
    case TimelineTrackType::Effect: return "Effect";
    default: return "Transform";
    }
}

bool ParseTimelineTrackType(const std::string& name, TimelineTrackType& out)
{
    for (TimelineTrackType type : { TimelineTrackType::Transform, TimelineTrackType::Animation,
                                    TimelineTrackType::Event, TimelineTrackType::Effect }) {
        if (name == TimelineTrackTypeName(type)) {
            out = type;
            return true;
        }
    }
    return false;
}

const char* TimelineEaseName(TimelineEase ease)
{
    switch (ease) {
    case TimelineEase::Smooth: return "Smooth";
    case TimelineEase::Step: return "Step";
    default: return "Linear";
    }
}

bool ParseTimelineEase(const std::string& name, TimelineEase& out)
{
    for (TimelineEase ease : { TimelineEase::Linear, TimelineEase::Smooth, TimelineEase::Step }) {
        if (name == TimelineEaseName(ease)) {
            out = ease;
            return true;
        }
    }
    return false;
}

CinematicState* GetCinematicState(Scene& scene)
{
    return scene.GetRegistry().ctx().find<CinematicState>();
}

const char* TimelineEffectActionName(TimelineEffectAction action)
{
    switch (action) {
    case TimelineEffectAction::Stop: return "Stop";
    case TimelineEffectAction::Burst: return "Burst";
    default: return "Play";
    }
}

bool ParseTimelineEffectAction(const std::string& name, TimelineEffectAction& out)
{
    for (TimelineEffectAction action : { TimelineEffectAction::Play, TimelineEffectAction::Stop,
                                         TimelineEffectAction::Burst }) {
        if (name == TimelineEffectActionName(action)) {
            out = action;
            return true;
        }
    }
    return false;
}

namespace Timeline {
namespace {

Vec3 Lerp(const Vec3& a, const Vec3& b, float t)
{
    return Vec3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}

} // namespace

Entity ResolveTarget(Scene& scene, Entity owner, const TimelineTrack& track)
{
    return track.target.empty() ? owner : scene.FindEntityByName(track.target);
}

void SortKeys(TimelineTrack& track)
{
    std::stable_sort(track.keys.begin(), track.keys.end(),
                     [](const TimelineKey& a, const TimelineKey& b) { return a.time < b.time; });
}

namespace {

// Transform at `time` straight from the keys and their eases.
void SampleKeys(const TimelineTrack& track, float time, Vec3& position, Vec3& rotation, Vec3& scale)
{
    const auto next = std::find_if(track.keys.begin(), track.keys.end(),
                                   [time](const TimelineKey& key) { return key.time > time; });
    const TimelineKey& b = next == track.keys.end() ? track.keys.back() : *next;
    const TimelineKey& a = next == track.keys.begin() ? b : *(next - 1);
    float t = 0.0f;
    if (&a != &b && b.time > a.time) {
        t = std::clamp((time - a.time) / (b.time - a.time), 0.0f, 1.0f);
        if (a.ease == TimelineEase::Step) t = 0.0f;
        if (a.ease == TimelineEase::Smooth) t = t * t * (3.0f - 2.0f * t);
    }
    position = Lerp(a.position, b.position, t);
    rotation = Lerp(a.rotation, b.rotation, t);
    scale = Lerp(a.scale, b.scale, t);
}

} // namespace

// Smoothing 0-50 blends the keyed path into a smooth curve through every key (a Catmull-Rom spline on key times,
// so speed changes are smoothed too); 50-100 blends that curve into the straight line from the first key to the last.
bool SampleTransform(const TimelineTrack& track, float time, Vec3& position, Vec3& rotation, Vec3& scale)
{
    if (track.keys.empty()) return false;
    SampleKeys(track, time, position, rotation, scale);
    const auto& keys = track.keys;
    const TimelineKey& first = keys.front();
    const TimelineKey& last = keys.back();
    const float s = std::clamp(track.smoothing / 100.0f, 0.0f, 1.0f);
    if (s <= 0.0f || last.time <= first.time || time <= first.time || time >= last.time) return true;

    const size_t n = keys.size();
    size_t i = 0;
    while (i + 2 < n && keys[i + 1].time <= time) ++i;
    const TimelineKey& a = keys[i];
    const TimelineKey& b = keys[i + 1];
    const float dt = b.time - a.time;
    const float u = dt > 0.0f ? (time - a.time) / dt : 0.0f;
    // Tangent (per second) at key k from its neighbours, one-sided at the ends.
    auto tangent = [&](size_t k, const Vec3 TimelineKey::*field) {
        const TimelineKey& prev = keys[k == 0 ? 0 : k - 1];
        const TimelineKey& next = keys[k + 1 >= n ? n - 1 : k + 1];
        const float span = next.time - prev.time;
        return span > 0.0f ? vscale(vsub(next.*field, prev.*field), 1.0f / span) : Vec3();
    };
    const float u2 = u * u, u3 = u2 * u;
    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f, h10 = u3 - 2.0f * u2 + u, h01 = 3.0f * u2 - 2.0f * u3, h11 = u3 - u2;
    const float line = (time - first.time) / (last.time - first.time);
    auto blend = [&](const Vec3 TimelineKey::*field, Vec3& out) {
        const Vec3 curve = vadd(vadd(vscale(a.*field, h00), vscale(tangent(i, field), h10 * dt)),
                                vadd(vscale(b.*field, h01), vscale(tangent(i + 1, field), h11 * dt)));
        out = s <= 0.5f ? Lerp(out, curve, s * 2.0f)
                        : Lerp(curve, Lerp(first.*field, last.*field, line), s * 2.0f - 1.0f);
    };
    blend(&TimelineKey::position, position);
    blend(&TimelineKey::rotation, rotation);
    blend(&TimelineKey::scale, scale);
    return true;
}

namespace {

const AnimationAsset& Compiled(TimelineComponent& timeline)
{
    if (!timeline.compiledValid) {
        timeline.compiled = ConvertLegacyTimeline(timeline);
        timeline.rest.clear();
        timeline.compiledValid = true;
    }
    return timeline.compiled;
}

} // namespace

void Evaluate(Scene& scene, Entity owner, TimelineComponent& timeline, float time)
{
    timeline.compiledValid = false; // the editor may have changed the tracks since the last call
    SequencePlayer::Apply(scene, owner, Compiled(timeline), time, timeline.rest, true);
}

void Play(TimelineComponent& timeline, float time)
{
    timeline.compiledValid = false;
    timeline.time = std::max(0.0f, time); // clamped to the compiled duration on the first tick
    timeline.playing = true;
    timeline.paused = false;
    timeline.skipRequested = false;
    timeline.started = true;
    timeline.fireStartKeys = true;
}

void Stop(TimelineComponent& timeline)
{
    timeline.playing = false;
    timeline.paused = false;
}

void Pause(TimelineComponent& timeline)
{
    if (timeline.playing) {
        timeline.playing = false;
        timeline.paused = true;
    }
}

void Resume(TimelineComponent& timeline)
{
    if (timeline.paused) {
        timeline.paused = false;
        timeline.playing = true;
    }
}

void Seek(TimelineComponent& timeline, float time)
{
    timeline.time = std::max(0.0f, time);
    for (auto& voice : timeline.voices) voice.section = static_cast<size_t>(-1); // resynced (restarted) by the next tick
}

void Skip(TimelineComponent& timeline)
{
    if (timeline.playing || timeline.paused) timeline.skipRequested = true;
}

bool IsCinematicActive(Scene& scene)
{
    if (const CinematicState* state = GetCinematicState(scene); state && state->owner != entt::null) return true;
    auto view = scene.GetEntitiesWith<TimelineComponent>();
    for (auto handle : view) {
        const auto& t = view.get<TimelineComponent>(handle);
        if (!t.started && t.playOnStart && (t.blockInput || t.skippable)) return true;
    }
    return false;
}

void NotifyTriggerEntered(Scene& scene, Entity trigger)
{
    if (!trigger || !trigger.HasComponent<TagComponent>()) return;
    const std::string& name = trigger.GetComponent<TagComponent>().tag;
    auto view = scene.GetEntitiesWith<TimelineComponent>();
    for (auto handle : view) {
        auto& timeline = view.get<TimelineComponent>(handle);
        if (!timeline.started && !timeline.startTrigger.empty() && timeline.startTrigger == name) Play(timeline, 0.0f);
    }
}

namespace {

bool HasAnySolo(const AnimationAsset& asset)
{
    return std::any_of(asset.tracks.begin(), asset.tracks.end(), [](const AnimationTrack& t) { return t.solo; });
}

// Further than this ahead of the picture, a master sound kept playing while a frame was held (a long load): the
// music is put back with the picture instead of the picture jumping over what it would have shown.
constexpr double kMasterResyncSeconds = 0.25;

void StopVoice(AudioEngine& audio, TimelineComponent::Voice& voice)
{
    if (voice.handle) audio.Stop(voice.handle, 0.05f);
    voice.handle = 0;
}

// Plays, fades, pauses and stops the sounds of audio tracks so they match the timeline at its time. Sounds that
// drift from where the picture is are moved back, except a master sound, which the picture follows instead.
void SyncAudio(const AnimationAsset& asset, TimelineComponent& timeline, AudioEngine& audio, bool running)
{
    const bool anySolo = HasAnySolo(asset);
    const double t = timeline.time;
    std::vector<TimelineComponent::Voice> kept;
    for (size_t ti = 0; ti < asset.tracks.size(); ++ti) {
        const AnimationTrack& track = asset.tracks[ti];
        if (track.kind != AnimationTrackKind::Audio) continue;
        const bool trackOn = !track.muted && (!anySolo || track.solo);
        for (size_t si = 0; si < track.audio.size(); ++si) {
            const AudioSection& s = track.audio[si];
            auto it = std::find_if(timeline.voices.begin(), timeline.voices.end(),
                                   [&](const TimelineComponent::Voice& v) { return v.track == ti && v.section == si; });
            const bool active = trackOn && !s.muted && !s.sound.empty() && t >= s.time && t < s.End();
            if (!active) {
                if (it != timeline.voices.end()) StopVoice(audio, *it);
                continue;
            }
            const float automation = track.curves[0].Empty() ? 1.0f : std::max(0.0f, track.curves[0].Evaluate(t));
            const float volume = s.volume * automation * FadeWeight(s.time, s.End(), s.fadeIn, s.fadeOut, t);
            const double expected = s.trimIn + (t - s.time);
            TimelineComponent::Voice voice;
            if (it != timeline.voices.end()) voice = *it;
            if (!voice.handle) {
                if (!running) continue;
                AudioEngine::PlayParams params;
                params.volume = volume;
                params.bus = s.bus;
                params.startOffset = static_cast<float>(expected);
                params.priority = 100;
                voice = {ti, si, audio.Play(s.sound, params), false};
                if (!voice.handle) continue;
            } else if (!running) {
                if (!voice.paused) audio.Pause(voice.handle);
                voice.paused = true;
            } else {
                if (voice.paused) audio.Resume(voice.handle);
                voice.paused = false;
                audio.SetVolume(voice.handle, volume);
                const float cursor = audio.GetCursorSeconds(voice.handle);
                if (cursor >= 0.0f && std::fabs(cursor - expected) > (s.master ? kMasterResyncSeconds : 0.08)) {
                    audio.Seek(voice.handle, static_cast<float>(expected));
                }
            }
            kept.push_back(voice);
        }
    }
    // Voices of sections that no longer exist (the timeline was edited or seeked) are stopped.
    for (auto& voice : timeline.voices) {
        const bool stillKept = std::any_of(kept.begin(), kept.end(), [&](const TimelineComponent::Voice& k) { return k.handle == voice.handle; });
        if (!stillKept) StopVoice(audio, voice);
    }
    timeline.voices = std::move(kept);
}

// Where a master sound that is playing puts the picture, so it never drifts from the music.
bool MasterClock(const AnimationAsset& asset, const TimelineComponent& timeline, AudioEngine& audio, double& time)
{
    for (const TimelineComponent::Voice& voice : timeline.voices) {
        if (voice.track >= asset.tracks.size() || voice.section >= asset.tracks[voice.track].audio.size() || voice.paused) continue;
        const AudioSection& s = asset.tracks[voice.track].audio[voice.section];
        if (!s.master || !audio.IsPlaying(voice.handle)) continue;
        const float cursor = audio.GetCursorSeconds(voice.handle);
        if (cursor < 0.0f) continue;
        time = s.time + (cursor - s.trimIn);
        return true;
    }
    return false;
}

void Release(Scene& scene, Entity owner, TimelineComponent& timeline, AudioEngine* audio)
{
    if (audio) {
        for (auto& voice : timeline.voices) StopVoice(*audio, voice);
    }
    timeline.voices.clear();
    ClearCinematicCamera(scene, owner);
    timeline.engaged = false;
}

std::string OwnerName(Entity owner)
{
    return owner.HasComponent<TagComponent>() ? owner.GetComponent<TagComponent>().tag : std::string("timeline");
}

bool IsCinematic(const TimelineComponent& timeline, const AnimationAsset& asset)
{
    if (timeline.blockInput || timeline.skippable || asset.letterbox > 0.0f) return true;
    return std::any_of(asset.tracks.begin(), asset.tracks.end(), [](const AnimationTrack& t) {
        return t.kind == AnimationTrackKind::Title || t.kind == AnimationTrackKind::CameraCut || t.kind == AnimationTrackKind::Shots ||
               std::any_of(t.audio.begin(), t.audio.end(), [](const AudioSection& s) { return !s.subtitle.empty(); });
    });
}

} // namespace

void ReleaseAll(Scene& scene, AudioEngine* audio)
{
    auto view = scene.GetEntitiesWith<TimelineComponent>();
    for (auto handle : view) Release(scene, Entity(handle, &scene), view.get<TimelineComponent>(handle), audio);
    ClearCinematicCamera(scene);
    scene.GetRegistry().ctx().erase<CinematicState>();
}

void Tick(Scene& scene, float dt, const TimelineEventHandler& onEvent, AudioEngine* audio, bool audioLeads)
{
    CinematicState next;
    if (const CinematicState* previous = GetCinematicState(scene)) {
        next.skipHeld = previous->skipHeld;
        next.requestScene = previous->requestScene;
    }
    bool anyCinematic = false;
    if (const CinematicCameraOverride* held = GetCinematicCamera(scene); held && !scene.GetRegistry().valid(held->owner)) {
        ClearCinematicCamera(scene); // its director is gone (scene changed)
    }
    auto view = scene.GetEntitiesWith<TimelineComponent>();
    for (auto handle : view) {
        auto& timeline = view.get<TimelineComponent>(handle);
        Entity owner(handle, &scene);
        if (!timeline.started && timeline.playOnStart) Play(timeline, 0.0f);
        if (!timeline.playing && !timeline.paused) {
            if (timeline.engaged) Release(scene, owner, timeline, audio);
            continue;
        }
        const AnimationAsset& asset = Compiled(timeline);
        timeline.engaged = true;
        const bool cinematic = IsCinematic(timeline, asset);
        auto describe = [&](double at) {
            if (!cinematic) return;
            anyCinematic = true;
            next.owner = handle;
            next.blockInput = next.blockInput || timeline.blockInput;
            next.skippable = next.skippable || timeline.skippable;
            next.letterbox = std::max(next.letterbox, asset.letterbox);
            if (!asset.nextScene.empty()) next.upcomingScene = asset.nextScene;
            SequencePlayer::CollectTitles(asset, at, next.titles);
            SequencePlayer::CollectUpcomingTitles(asset, at, 8.0, next.warmTitles);
        };

        if (timeline.skipRequested) {
            // The same end state as watching: essential events, the last effect and clip states, the final pose.
            const double end = std::max(0.0, asset.duration);
            SequencePlayer::FireRange(scene, owner, asset, timeline.fireStartKeys ? timeline.time - 1e-4 : timeline.time, end, onEvent,
                                      FireFilter::Essential);
            timeline.time = static_cast<float>(end);
            SequencePlayer::Apply(scene, owner, asset, end, timeline.rest, false);
            timeline.playing = false;
            timeline.paused = false;
            timeline.skipRequested = false;
            timeline.fireStartKeys = false;
            Release(scene, owner, timeline, audio);
            const std::string& scenePath = !asset.skipScene.empty() ? asset.skipScene : asset.nextScene;
            if (!scenePath.empty()) next.requestScene = scenePath;
            if (cinematic) {
                std::cout << "[Cinematic] '" << OwnerName(owner) << "' skipped; ended as at " << end << " s"
                          << (scenePath.empty() ? std::string() : "; loading " + scenePath) << std::endl;
            }
            continue;
        }
        if (timeline.paused) {
            if (audio) SyncAudio(asset, timeline, *audio, false);
            describe(timeline.time);
            continue;
        }

        const float duration = std::max(0.0f, static_cast<float>(asset.duration)); // the timeline's, or its asset file's if longer
        timeline.time = std::min(timeline.time, duration);
        // A timeline just started fires the keys at its start time too.
        float from = timeline.fireStartKeys ? timeline.time - 1e-4f : timeline.time;
        timeline.fireStartKeys = false;
        float to = timeline.time + dt * timeline.speed;
        double clock = 0.0;
        if (audio && audioLeads && timeline.speed == 1.0f && MasterClock(asset, timeline, *audio, clock)) {
            if (clock - to > kMasterResyncSeconds) {
                std::cout << "[Cinematic] '" << OwnerName(owner) << "' held a frame; music put back " << clock - to
                          << " s to the picture" << std::endl; // SyncAudio seeks it below
            } else {
                next.audioDrift = clock - to; // where the music is against where the picture's own clock would be
                to = static_cast<float>(std::max<double>(clock, timeline.time)); // the music leads; never back (keys would fire twice)
            }
        }
        bool finished = false;
        if (to >= duration) {
            if (timeline.loop && duration > 0.0f) {
                SequencePlayer::FireRange(scene, owner, asset, from, duration, onEvent);
                from = -1e-4f;
                to = std::fmod(to, duration);
            } else {
                to = duration;
                timeline.playing = false;
                finished = true;
            }
        }
        SequencePlayer::FireRange(scene, owner, asset, from, to, onEvent);
        timeline.time = to;
        SequencePlayer::Apply(scene, owner, asset, to, timeline.rest, false);
        if (finished) {
            Release(scene, owner, timeline, audio);
            if (!asset.nextScene.empty()) next.requestScene = asset.nextScene;
            if (cinematic) {
                std::cout << "[Cinematic] '" << OwnerName(owner) << "' finished"
                          << (asset.nextScene.empty() ? std::string() : "; loading " + asset.nextScene) << std::endl;
            }
            continue;
        }
        if (audio) SyncAudio(asset, timeline, *audio, true);
        describe(to);
    }
    auto& ctx = scene.GetRegistry().ctx();
    if (anyCinematic || !next.requestScene.empty() || next.skipHeld) {
        ctx.insert_or_assign(std::move(next));
    } else {
        ctx.erase<CinematicState>();
    }
}

} // namespace Timeline
} // namespace Hephaestus
