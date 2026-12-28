/**
 * @file Timeline.cpp
 * @brief Timeline evaluation and play-mode tick.
 */

#include "Timeline.h"

#include "CharacterPlayback.h"
#include "../Scene/CharacterComponent.h"
#include "../Scene/Components.h"
#include "../Scene/Entity.h"
#include "../Scene/ParticleSimulation.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <cmath>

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

// shortcut: Euler angles are interpolated per axis (no quaternion slerp), so keys more than 180 degrees apart on
// an axis turn the long way; add an in-between key, or switch to quaternions if that becomes common.
void ApplyTransformTrack(Entity target, const TimelineTrack& track, float time)
{
    if (!target.HasComponent<TransformComponent>()) return;
    auto& transform = target.GetComponent<TransformComponent>();
    SampleTransform(track, time, transform.position, transform.rotation, transform.scale);
}

// The latest clip key at or before `time`.
const TimelineKey* ActiveClipKey(const TimelineTrack& track, float time)
{
    const TimelineKey* active = nullptr;
    for (const TimelineKey& key : track.keys) {
        if (key.time > time) break;
        if (!key.text.empty()) active = &key;
    }
    return active;
}

void SampleClip(CharacterComponent& character, const TimelineKey& key, float time)
{
    if (!character.runtimeReady) return;
    float local = std::max(0.0f, time - key.time);
    const float length = CharacterAnimationSystem::ClipDuration(character, key.text.c_str());
    std::string error;
    const AnimationClip* clip = FindClip(character.clips, key.text, error);
    if (!clip) return;
    if (clip->loop && length > 0.0f) local = std::fmod(local, length);
    CharacterAnimationSystem::SampleAtTime(character, key.text, clip->startTime + local, error);
}

void FireKey(Scene& scene, Entity target, const TimelineTrack& track, const TimelineKey& key,
             const TimelineEventHandler& onEvent)
{
    switch (track.type) {
    case TimelineTrackType::Animation:
        if (target.HasComponent<CharacterComponent>() && !key.text.empty()) {
            std::string error;
            auto& character = target.GetComponent<CharacterComponent>();
            if (key.value > 0.0f) {
                CharacterAnimationSystem::CrossFade(character, key.text, key.value, error);
            } else {
                CharacterAnimationSystem::Play(character, key.text, error);
            }
        }
        break;
    case TimelineTrackType::Event:
        if (onEvent && !key.text.empty()) onEvent(target, key.text);
        break;
    case TimelineTrackType::Effect:
        if (target.HasComponent<ParticleEmitterComponent>()) {
            auto& emitter = target.GetComponent<ParticleEmitterComponent>();
            const Mat4 world = scene.GetWorldTransform(target);
            if (key.action == TimelineEffectAction::Play) {
                Particles::Play(emitter, world);
            } else if (key.action == TimelineEffectAction::Stop) {
                Particles::Stop(emitter);
            } else {
                const int count = key.value > 0.0f ? static_cast<int>(key.value) : std::max(1, emitter.burst);
                Particles::Burst(emitter, world, count);
            }
        }
        break;
    default:
        break;
    }
}

// Fires keys with from < time <= to; keys at 0 also fire when from is negative (the first frame).
void FireRange(Scene& scene, Entity owner, TimelineComponent& timeline, float from, float to,
               const TimelineEventHandler& onEvent)
{
    for (const TimelineTrack& track : timeline.tracks) {
        if (track.muted || track.type == TimelineTrackType::Transform) continue;
        Entity target = ResolveTarget(scene, owner, track);
        if (!target) continue;
        for (const TimelineKey& key : track.keys) {
            if (key.time > from && key.time <= to) FireKey(scene, target, track, key, onEvent);
        }
    }
}

void ApplyTransforms(Scene& scene, Entity owner, const TimelineComponent& timeline, float time)
{
    for (const TimelineTrack& track : timeline.tracks) {
        if (track.muted || track.type != TimelineTrackType::Transform || track.keys.empty()) continue;
        if (Entity target = ResolveTarget(scene, owner, track)) ApplyTransformTrack(target, track, time);
    }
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

void Evaluate(Scene& scene, Entity owner, TimelineComponent& timeline, float time)
{
    ApplyTransforms(scene, owner, timeline, time);
    for (const TimelineTrack& track : timeline.tracks) {
        if (track.muted || track.type != TimelineTrackType::Animation) continue;
        Entity target = ResolveTarget(scene, owner, track);
        if (!target || !target.HasComponent<CharacterComponent>()) continue;
        if (const TimelineKey* key = ActiveClipKey(track, time)) {
            SampleClip(target.GetComponent<CharacterComponent>(), *key, time);
        }
    }
}

void Play(TimelineComponent& timeline, float time)
{
    timeline.time = std::clamp(time, 0.0f, std::max(0.0f, timeline.duration));
    timeline.playing = true;
    timeline.started = true;
    timeline.fireStartKeys = true;
}

void Stop(TimelineComponent& timeline)
{
    timeline.playing = false;
}

void Tick(Scene& scene, float dt, const TimelineEventHandler& onEvent)
{
    auto view = scene.GetEntitiesWith<TimelineComponent>();
    for (auto handle : view) {
        auto& timeline = view.get<TimelineComponent>(handle);
        Entity owner(handle, &scene);
        if (!timeline.started && timeline.playOnStart) Play(timeline, 0.0f);
        if (!timeline.playing) continue;

        const float duration = std::max(0.0f, timeline.duration);
        // A timeline just started fires the keys at its start time too.
        float from = timeline.fireStartKeys ? timeline.time - 1e-4f : timeline.time;
        timeline.fireStartKeys = false;
        float to = timeline.time + dt * timeline.speed;
        if (to >= duration) {
            if (timeline.loop && duration > 0.0f) {
                FireRange(scene, owner, timeline, from, duration, onEvent);
                from = -1e-4f;
                to = std::fmod(to, duration);
            } else {
                to = duration;
                timeline.playing = false;
            }
        }
        FireRange(scene, owner, timeline, from, to, onEvent);
        timeline.time = to;
        ApplyTransforms(scene, owner, timeline, to);
    }
}

} // namespace Timeline
} // namespace Hephaestus
