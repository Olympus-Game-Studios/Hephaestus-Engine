#include "LegacyTimeline.h"

#include "AnimationLibrary.h"
#include "Timeline.h"

#include <algorithm>
#include <iostream>

namespace Hephaestus {
namespace {

constexpr float kRadToDeg = 57.295779513082320876f;

uint32_t SlotFor(AnimationAsset& asset, const std::string& target)
{
    for (uint32_t i = 0; i < asset.bindings.size(); ++i) {
        const BindingSlot& slot = asset.bindings[i];
        if (target.empty() ? slot.self : (!slot.self && slot.name == target)) return i;
    }
    BindingSlot slot;
    slot.name = target;
    slot.self = target.empty();
    asset.bindings.push_back(slot);
    return static_cast<uint32_t>(asset.bindings.size() - 1);
}

CurveInterpolation InterpolationFor(TimelineEase ease)
{
    switch (ease) {
    case TimelineEase::Step: return CurveInterpolation::Constant;
    case TimelineEase::Smooth: return CurveInterpolation::Cubic; // flat Hermite is the old smoothstep
    default: return CurveInterpolation::Linear;
    }
}

// Three curves of one Vec3 field of the keys; flat user slopes so Cubic segments are exactly smoothstep.
AnimationTrack VectorTrack(AnimationTrackKind kind, const char* property, const TimelineTrack& legacy, uint32_t slot,
                           Vec3 TimelineKey::*field, float scale)
{
    AnimationTrack track;
    track.kind = kind;
    track.property = property;
    track.slot = slot;
    track.muted = legacy.muted;
    track.rotationMode = RotationMode::Spin;
    for (const TimelineKey& key : legacy.keys) {
        const Vec3& v = key.*field;
        const float channel[3] = {v.x * scale, v.y * scale, v.z * scale};
        for (int c = 0; c < 3; ++c) {
            CurveKey k;
            k.time = key.time;
            k.value = channel[c];
            k.interpolation = InterpolationFor(key.ease);
            k.tangentMode = TangentMode::User;
            track.curves[c].keys.push_back(k); // not SetKey: keys at one time stay as the old evaluator saw them
        }
    }
    for (int c = 0; c < 3; ++c) {
        if (legacy.smoothing > 0.0f) track.curves[c].modifiers.push_back({CurveModifierType::LegacySmoothing, legacy.smoothing});
        track.curves[c].Normalize();
    }
    return track;
}

} // namespace

AnimationAsset ConvertLegacyTimeline(const TimelineComponent& timeline)
{
    AnimationAsset asset;
    asset.kind = AnimationAssetKind::Sequence;
    asset.duration = timeline.duration;
    for (const TimelineTrack& legacy : timeline.tracks) {
        const uint32_t slot = SlotFor(asset, legacy.target);
        switch (legacy.type) {
        case TimelineTrackType::Transform:
            if (legacy.keys.empty()) break;
            asset.tracks.push_back(VectorTrack(AnimationTrackKind::Property, "Transform.position", legacy, slot, &TimelineKey::position, 1.0f));
            asset.tracks.push_back(VectorTrack(AnimationTrackKind::Rotation, "Transform.rotation", legacy, slot, &TimelineKey::rotation, kRadToDeg));
            asset.tracks.push_back(VectorTrack(AnimationTrackKind::Property, "Transform.scale", legacy, slot, &TimelineKey::scale, 1.0f));
            break;
        case TimelineTrackType::Animation: {
            AnimationTrack track;
            track.kind = AnimationTrackKind::CharacterClip;
            track.slot = slot;
            track.muted = legacy.muted;
            for (const TimelineKey& key : legacy.keys) {
                if (!key.text.empty()) track.clips.push_back({key.time, key.text, key.value});
            }
            asset.tracks.push_back(std::move(track));
            break;
        }
        case TimelineTrackType::Event: {
            AnimationTrack track;
            track.kind = AnimationTrackKind::Event;
            track.slot = slot;
            track.muted = legacy.muted;
            for (const TimelineKey& key : legacy.keys) {
                if (!key.text.empty()) track.events.push_back({key.time, key.text, false});
            }
            asset.tracks.push_back(std::move(track));
            break;
        }
        case TimelineTrackType::Effect: {
            AnimationTrack track;
            track.kind = AnimationTrackKind::Effect;
            track.slot = slot;
            track.muted = legacy.muted;
            for (const TimelineKey& key : legacy.keys) {
                const EffectAction action = key.action == TimelineEffectAction::Stop    ? EffectAction::Stop
                                            : key.action == TimelineEffectAction::Burst ? EffectAction::Burst
                                                                                        : EffectAction::Play;
                track.effects.push_back({key.time, action, key.value > 0.0f ? static_cast<int>(key.value) : 0});
            }
            asset.tracks.push_back(std::move(track));
            break;
        }
        }
    }
    // The timeline's own sequence, then the asset file it plays, alongside; their slots follow the legacy ones.
    AnimationLibrary::AppendAsset(asset, timeline.sequence);
    if (!timeline.animationPath.empty()) {
        std::string error;
        if (const auto external = AnimationLibrary::Load(timeline.animationPath, &error)) {
            AnimationLibrary::AppendAsset(asset, *external, &timeline.bindingOverrides);
            asset.duration = std::max(asset.duration, external->duration);
        } else {
            std::cerr << "[Timeline] " << error << '\n';
        }
    }
    return asset;
}

} // namespace Hephaestus
