#include "AnimationEditing.h"

#include "AnimationEvaluator.h"
#include "AnimationLibrary.h"
#include "MotionPaths.h"
#include "SequencePlayer.h"
#include "../Scene/Components.h"
#include "../Scene/Entity.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <utility>

namespace Hephaestus::AnimationEdit {
namespace {

constexpr double kSameTime = 5e-4; // as AnimationCurve::SetKey

bool Same(double a, double b) { return std::fabs(a - b) <= kSameTime; }

// Calls fn on the track's event-like key vector (only one is used per track kind).
template <typename Fn>
void WithEventKeys(AnimationTrack& track, Fn&& fn)
{
    switch (track.kind) {
    case AnimationTrackKind::Discrete: fn(track.discrete); break;
    case AnimationTrackKind::Event: fn(track.events); break;
    case AnimationTrackKind::Effect: fn(track.effects); break;
    case AnimationTrackKind::CharacterClip: fn(track.clips); break;
    case AnimationTrackKind::Clips:
    case AnimationTrackKind::Shots: fn(track.sections); break;
    case AnimationTrackKind::CameraCut: fn(track.cuts); break;
    case AnimationTrackKind::Audio: fn(track.audio); break;
    case AnimationTrackKind::Title: fn(track.titles); break;
    default: break;
    }
}
template <typename Fn>
void WithEventKeys(const AnimationTrack& track, Fn&& fn)
{
    WithEventKeys(const_cast<AnimationTrack&>(track), [&](auto& keys) { fn(std::as_const(keys)); });
}

bool IsCurveTrack(const AnimationTrack& track)
{
    return track.kind == AnimationTrackKind::Property || track.kind == AnimationTrackKind::Rotation || track.kind == AnimationTrackKind::Motion;
}

using Groups = std::map<std::pair<uint32_t, int>, std::vector<size_t>>;
Groups GroupKeys(const AnimationAsset& asset, const std::vector<KeyRef>& keys)
{
    Groups groups;
    for (const KeyRef& k : keys) {
        if (k.track < asset.tracks.size()) groups[{k.track, k.lane}].push_back(k.index);
    }
    for (auto& [lane, indices] : groups) {
        std::sort(indices.begin(), indices.end());
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    }
    return groups;
}

// Moves the selected keys of one lane to new times (and curve values), replacing keys they land on. Returns the
// moved keys' new indices.
template <typename Key>
std::vector<size_t> RetimeLane(std::vector<Key>& keys, const std::vector<size_t>& selected,
                               const std::function<double(double)>& newTime, const std::function<void(Key&)>& change)
{
    std::vector<std::pair<Key, bool>> all;
    for (size_t i = 0; i < keys.size(); ++i) {
        const bool moved = std::binary_search(selected.begin(), selected.end(), i);
        Key key = keys[i];
        if (moved) {
            key.time = std::max(0.0, newTime(key.time));
            change(key);
        }
        all.push_back({key, moved});
    }
    // A moved key replaces an unmoved one at the same time.
    std::vector<std::pair<Key, bool>> kept;
    for (const auto& item : all) {
        if (!item.second && std::any_of(all.begin(), all.end(), [&](const auto& o) { return o.second && Same(o.first.time, item.first.time); })) {
            continue;
        }
        kept.push_back(item);
    }
    std::stable_sort(kept.begin(), kept.end(), [](const auto& a, const auto& b) { return a.first.time < b.first.time; });
    keys.clear();
    std::vector<size_t> result;
    for (const auto& item : kept) {
        if (item.second) result.push_back(keys.size());
        keys.push_back(item.first);
    }
    return result;
}

std::vector<KeyRef> RetimeKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys,
                               const std::function<double(double)>& newTime, float deltaValue)
{
    std::vector<KeyRef> result;
    for (const auto& [lane, indices] : GroupKeys(asset, keys)) {
        AnimationTrack& track = asset.tracks[lane.first];
        std::vector<size_t> moved;
        if (lane.second < kEventLane && IsCurveTrack(track)) {
            AnimationCurve& curve = track.curves[lane.second];
            moved = RetimeLane<CurveKey>(curve.keys, indices, newTime, [deltaValue](CurveKey& k) { k.value += deltaValue; });
            curve.Normalize();
        } else {
            WithEventKeys(track, [&](auto& list) {
                using Key = typename std::decay_t<decltype(list)>::value_type;
                moved = RetimeLane<Key>(list, indices, newTime, [](Key&) {});
            });
        }
        for (size_t index : moved) result.push_back({lane.first, lane.second, index});
    }
    return result;
}

CurveKey* CurveKeyOf(AnimationAsset& asset, const KeyRef& ref)
{
    if (ref.track >= asset.tracks.size() || ref.lane >= kEventLane || ref.lane < 0) return nullptr;
    AnimationCurve& curve = asset.tracks[ref.track].curves[ref.lane];
    return ref.index < curve.keys.size() ? &curve.keys[ref.index] : nullptr;
}

void NormalizeTouched(AnimationAsset& asset, const std::vector<KeyRef>& keys)
{
    for (const auto& [lane, indices] : GroupKeys(asset, keys)) {
        if (lane.second < kEventLane) asset.tracks[lane.first].curves[lane.second].Normalize();
    }
}

} // namespace

std::vector<double> LaneTimes(const AnimationTrack& track, int lane)
{
    std::vector<double> times;
    if (lane < kEventLane && lane >= 0) {
        for (const CurveKey& k : track.curves[lane].keys) times.push_back(k.time);
    } else {
        WithEventKeys(track, [&](const auto& keys) {
            for (const auto& k : keys) times.push_back(k.time);
        });
    }
    return times;
}

std::vector<int> Lanes(const AnimationTrack& track)
{
    if (!IsCurveTrack(track)) return {kEventLane};
    if (track.kind == AnimationTrackKind::Rotation) return {0, 1, 2};
    int count = 1;
    if (const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(track.property)) {
        count = std::max(1, ChannelCount(p->kind));
    } else {
        for (int c = 0; c < 4; ++c) {
            if (!track.curves[c].Empty()) count = c + 1;
        }
    }
    std::vector<int> lanes;
    for (int c = 0; c < count; ++c) lanes.push_back(c);
    return lanes;
}

bool IsCurveLane(const AnimationTrack& track, int lane)
{
    return IsCurveTrack(track) && lane >= 0 && lane < kEventLane;
}

uint32_t FindOrAddTrack(AnimationAsset& asset, AnimationTrackKind kind, uint32_t slot, const std::string& child,
                        const std::string& property, RotationMode rotationMode)
{
    for (uint32_t i = 0; i < asset.tracks.size(); ++i) {
        const AnimationTrack& t = asset.tracks[i];
        if (t.kind == kind && t.slot == slot && t.childPath == child && t.property == property) return i;
    }
    AnimationTrack track;
    track.kind = kind;
    track.slot = slot;
    track.childPath = child;
    track.property = property;
    track.rotationMode = rotationMode;
    asset.tracks.push_back(std::move(track));
    return static_cast<uint32_t>(asset.tracks.size() - 1);
}

uint32_t BindEntity(AnimationAsset& asset, Scene& scene, Entity entity, Entity owner)
{
    if (asset.kind == AnimationAssetKind::Clip) return 0;
    const bool self = entity == owner;
    const uint64_t id = self ? 0 : scene.EnsureStableId(entity);
    for (uint32_t i = 0; i < asset.bindings.size(); ++i) {
        const BindingSlot& b = asset.bindings[i];
        if (self ? b.self : (!b.self && b.stableId == id)) return i;
    }
    BindingSlot slot;
    slot.name = entity.HasComponent<TagComponent>() ? entity.GetComponent<TagComponent>().tag : std::string("Entity");
    slot.self = self;
    slot.stableId = id;
    if (!self) {
        for (Entity e = entity; e; e = scene.GetParent(e)) {
            const std::string name = e.HasComponent<TagComponent>() ? e.GetComponent<TagComponent>().tag : std::string();
            slot.path = slot.path.empty() ? name : name + "/" + slot.path;
        }
    }
    asset.bindings.push_back(std::move(slot));
    return static_cast<uint32_t>(asset.bindings.size() - 1);
}

std::optional<KeyResult> KeyProperty(AnimationAsset& asset, uint32_t slot, const std::string& child,
                                     const std::string& name, double time, const AnimValue& input,
                                     const std::string& text, CurveInterpolation interpolation, std::string& error,
                                     std::optional<RotationMode> newRotationMode)
{
    const AnimatableProperty* property = AnimatablePropertyRegistry::Instance().Find(name);
    if (!property) {
        error = "Unknown property '" + name + "'";
        return std::nullopt;
    }
    if (slot >= asset.SlotCount()) {
        error = "Slot " + std::to_string(slot) + " does not exist";
        return std::nullopt;
    }
    time = std::max(0.0, time);
    const bool rotation = name == "Transform.rotation";
    const AnimationTrackKind kind = rotation                      ? AnimationTrackKind::Rotation
                                    : IsCurveKind(property->kind) ? AnimationTrackKind::Property
                                                                  : AnimationTrackKind::Discrete;
    KeyResult result;
    result.value = input;
    result.track = FindOrAddTrack(asset, kind, slot, child, name, newRotationMode.value_or(RotationMode::Smooth));
    AnimationTrack& track = asset.tracks[result.track];
    if (kind == AnimationTrackKind::Discrete) {
        auto it = std::find_if(track.discrete.begin(), track.discrete.end(), [time](const DiscreteKey& k) { return Same(k.time, time); });
        if (it != track.discrete.end()) {
            it->value = input[0];
            it->text = text;
        } else {
            track.discrete.push_back({time, input[0], text});
            std::stable_sort(track.discrete.begin(), track.discrete.end(),
                             [](const DiscreteKey& a, const DiscreteKey& b) { return a.time < b.time; });
        }
    } else {
        if (rotation && track.rotationMode == RotationMode::Smooth && !track.curves[0].Empty()) {
            // Unwind against the key before this time (or the first key), so a gizmo's 350 after 0 is -10.
            const EulerDegrees previous = SampleRotation(track, std::max(0.0, time - 1e-3));
            const EulerDegrees unwound = NearestEquivalentEuler({input[0], input[1], input[2]}, previous);
            result.value = {unwound[0], unwound[1], unwound[2], 0.0f};
        }
        for (int c = 0; c < ChannelCount(property->kind); ++c) track.curves[c].SetKey(time, result.value[c], interpolation);
    }
    asset.duration = std::max(asset.duration, time);
    return result;
}

std::optional<KeyResult> KeyCurrentValue(AnimationAsset& asset, uint32_t slot, const std::string& child, Entity target,
                                         const AnimatableProperty& property, double time, std::string& error)
{
    AnimValue value{};
    std::string text;
    const bool ok = property.kind == AnimValueKind::String ? (property.getText && property.getText(target, text))
                                                           : (property.get && property.get(target, value));
    if (!ok) {
        error = "The entity has no " + property.component;
        return std::nullopt;
    }
    return KeyProperty(asset, slot, child, property.component + "." + property.path, time, value, text,
                       CurveInterpolation::Cubic, error);
}

bool HasKeyAt(const AnimationTrack& track, double time)
{
    for (int lane : Lanes(track)) {
        for (double t : LaneTimes(track, lane)) {
            if (Same(t, time)) return true;
        }
    }
    return false;
}

void DeleteKeys(AnimationAsset& asset, std::vector<KeyRef> keys)
{
    for (const auto& [lane, indices] : GroupKeys(asset, keys)) {
        AnimationTrack& track = asset.tracks[lane.first];
        for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
            if (lane.second < kEventLane && IsCurveTrack(track)) {
                AnimationCurve& curve = track.curves[lane.second];
                if (*it < curve.keys.size()) curve.keys.erase(curve.keys.begin() + static_cast<std::ptrdiff_t>(*it));
            } else {
                WithEventKeys(track, [&](auto& list) {
                    if (*it < list.size()) list.erase(list.begin() + static_cast<std::ptrdiff_t>(*it));
                });
            }
        }
        if (lane.second < kEventLane && IsCurveTrack(track)) track.curves[lane.second].Normalize();
    }
}

std::vector<KeyRef> MoveKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys, double deltaTime, float deltaValue)
{
    return RetimeKeys(asset, keys, [deltaTime](double t) { return t + deltaTime; }, deltaValue);
}

std::vector<KeyRef> ScaleKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys, double pivot, double factor)
{
    factor = std::max(0.01, factor);
    return RetimeKeys(asset, keys, [pivot, factor](double t) { return pivot + (t - pivot) * factor; }, 0.0f);
}

void SetInterpolation(AnimationAsset& asset, const std::vector<KeyRef>& keys, CurveInterpolation interpolation)
{
    for (const KeyRef& ref : keys) {
        if (CurveKey* key = CurveKeyOf(asset, ref)) key->interpolation = interpolation;
    }
    NormalizeTouched(asset, keys);
}

void SetTangentMode(AnimationAsset& asset, const std::vector<KeyRef>& keys, TangentMode mode)
{
    for (const KeyRef& ref : keys) {
        if (CurveKey* key = CurveKeyOf(asset, ref)) {
            key->tangentMode = mode;
            if (mode == TangentMode::User) key->outSlope = key->inSlope = (key->inSlope + key->outSlope) * 0.5f;
        }
    }
    NormalizeTouched(asset, keys);
}

void SetTangents(AnimationAsset& asset, const KeyRef& ref, float inSlope, float outSlope, std::optional<float> inWeight,
                 std::optional<float> outWeight)
{
    CurveKey* key = CurveKeyOf(asset, ref);
    if (!key) return;
    if (key->tangentMode != TangentMode::Broken) {
        key->tangentMode = TangentMode::User;
        outSlope = inSlope = (std::fabs(inSlope - key->inSlope) >= std::fabs(outSlope - key->outSlope)) ? inSlope : outSlope;
    }
    key->inSlope = inSlope;
    key->outSlope = outSlope;
    if (inWeight) key->inWeight = std::clamp(*inWeight, 0.01f, 1.0f);
    if (outWeight) key->outWeight = std::clamp(*outWeight, 0.01f, 1.0f);
    if (inWeight || outWeight) key->weighted = true;
}

void SetWeighted(AnimationAsset& asset, const std::vector<KeyRef>& keys, bool weighted)
{
    for (const KeyRef& ref : keys) {
        if (CurveKey* key = CurveKeyOf(asset, ref)) key->weighted = weighted;
    }
}

void SetExtrapolation(AnimationAsset& asset, uint32_t track, int lane, std::optional<Extrapolation> pre,
                      std::optional<Extrapolation> post)
{
    if (track >= asset.tracks.size() || lane < 0 || lane >= kEventLane) return;
    AnimationCurve& curve = asset.tracks[track].curves[lane];
    if (pre) curve.pre = *pre;
    if (post) curve.post = *post;
}

size_t ReduceKeys(AnimationCurve& curve, float tolerance)
{
    size_t removed = 0;
    bool changed = true;
    while (changed && curve.keys.size() > 2) {
        changed = false;
        for (size_t i = 1; i + 1 < curve.keys.size(); ++i) {
            const float v = curve.keys[i].value;
            const bool extreme = (v > curve.keys[i - 1].value && v > curve.keys[i + 1].value) ||
                                 (v < curve.keys[i - 1].value && v < curve.keys[i + 1].value);
            if (extreme) continue;
            AnimationCurve trial = curve;
            trial.keys.erase(trial.keys.begin() + static_cast<std::ptrdiff_t>(i));
            trial.Normalize();
            const double a = curve.keys[i - 1].time, b = curve.keys[i + 1].time;
            bool close = true;
            for (int s = 0; s <= 16 && close; ++s) {
                const double t = a + (b - a) * s / 16.0;
                close = std::fabs(trial.Evaluate(t) - curve.Evaluate(t)) <= tolerance;
            }
            if (close) {
                curve = std::move(trial);
                ++removed;
                changed = true;
                break;
            }
        }
    }
    return removed;
}

Clipboard CopyKeys(const AnimationAsset& asset, const std::vector<KeyRef>& keys)
{
    Clipboard clipboard;
    double earliest = 1e30;
    for (const KeyRef& ref : keys) {
        if (ref.track >= asset.tracks.size()) continue;
        const AnimationTrack& track = asset.tracks[ref.track];
        Clipboard::Item item;
        item.track = ref.track;
        item.lane = ref.lane;
        if (IsCurveLane(track, ref.lane)) {
            if (ref.index >= track.curves[ref.lane].keys.size()) continue;
            item.curve = track.curves[ref.lane].keys[ref.index];
            item.time = item.curve.time;
        } else {
            bool found = false;
            switch (track.kind) {
            case AnimationTrackKind::Discrete: if ((found = ref.index < track.discrete.size())) item.discrete = track.discrete[ref.index], item.time = item.discrete.time; break;
            case AnimationTrackKind::Event: if ((found = ref.index < track.events.size())) item.event = track.events[ref.index], item.time = item.event.time; break;
            case AnimationTrackKind::Effect: if ((found = ref.index < track.effects.size())) item.effect = track.effects[ref.index], item.time = item.effect.time; break;
            case AnimationTrackKind::CharacterClip: if ((found = ref.index < track.clips.size())) item.clip = track.clips[ref.index], item.time = item.clip.time; break;
            case AnimationTrackKind::Clips:
            case AnimationTrackKind::Shots: if ((found = ref.index < track.sections.size())) item.section = track.sections[ref.index], item.time = item.section.time; break;
            case AnimationTrackKind::CameraCut: if ((found = ref.index < track.cuts.size())) item.cut = track.cuts[ref.index], item.time = item.cut.time; break;
            case AnimationTrackKind::Audio: if ((found = ref.index < track.audio.size())) item.audio = track.audio[ref.index], item.time = item.audio.time; break;
            case AnimationTrackKind::Title: if ((found = ref.index < track.titles.size())) item.title = track.titles[ref.index], item.time = item.title.time; break;
            default: break;
            }
            if (!found) continue;
        }
        earliest = std::min(earliest, item.time);
        clipboard.items.push_back(item);
    }
    for (auto& item : clipboard.items) item.time -= earliest;
    return clipboard;
}

std::vector<KeyRef> PasteKeys(AnimationAsset& asset, const Clipboard& clipboard, double time, std::optional<uint32_t> targetTrack)
{
    if (clipboard.Empty()) return {};
    uint32_t firstTrack = clipboard.items.front().track;
    for (const auto& item : clipboard.items) firstTrack = std::min(firstTrack, item.track);
    std::vector<std::pair<uint32_t, std::pair<int, double>>> pasted;
    for (const auto& item : clipboard.items) {
        const uint32_t trackIndex = targetTrack ? *targetTrack + (item.track - firstTrack) : item.track;
        if (trackIndex >= asset.tracks.size()) continue;
        AnimationTrack& track = asset.tracks[trackIndex];
        const double at = time + item.time;
        if (IsCurveLane(track, item.lane)) {
            AnimationCurve& curve = track.curves[item.lane];
            const size_t index = curve.SetKey(at, item.curve.value, item.curve.interpolation);
            CurveKey& key = curve.keys[index];
            const double keyTime = key.time;
            key = item.curve;
            key.time = keyTime;
            curve.Normalize();
        } else if (!IsCurveLane(track, item.lane) && item.lane == kEventLane) {
            auto place = [&](auto& list, auto key) {
                key.time = at;
                list.erase(std::remove_if(list.begin(), list.end(), [&](const auto& k) { return Same(k.time, at); }), list.end());
                list.push_back(key);
                std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
            };
            switch (track.kind) {
            case AnimationTrackKind::Discrete: place(track.discrete, item.discrete); break;
            case AnimationTrackKind::Event: place(track.events, item.event); break;
            case AnimationTrackKind::Effect: place(track.effects, item.effect); break;
            case AnimationTrackKind::CharacterClip: place(track.clips, item.clip); break;
            case AnimationTrackKind::Clips:
            case AnimationTrackKind::Shots: place(track.sections, item.section); break;
            case AnimationTrackKind::CameraCut: place(track.cuts, item.cut); break;
            case AnimationTrackKind::Audio: place(track.audio, item.audio); break;
            case AnimationTrackKind::Title: place(track.titles, item.title); break;
            default: continue;
            }
        } else {
            continue;
        }
        pasted.push_back({trackIndex, {item.lane, at}});
        asset.duration = std::max(asset.duration, at);
    }
    std::vector<KeyRef> result;
    for (const auto& [trackIndex, laneTime] : pasted) {
        const std::vector<double> times = LaneTimes(asset.tracks[trackIndex], laneTime.first);
        for (size_t i = 0; i < times.size(); ++i) {
            if (Same(times[i], laneTime.second)) result.push_back({trackIndex, laneTime.first, i});
        }
    }
    return result;
}

namespace {
std::vector<KeyRef> AllKeys(const AnimationAsset& asset, const std::function<bool(uint32_t, double)>& want)
{
    std::vector<KeyRef> keys;
    for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
        for (int lane : Lanes(asset.tracks[t])) {
            const auto times = LaneTimes(asset.tracks[t], lane);
            for (size_t i = 0; i < times.size(); ++i) {
                if (want(t, times[i])) keys.push_back({t, lane, i});
            }
        }
    }
    return keys;
}
} // namespace

void InsertTime(AnimationAsset& asset, double at, double amount)
{
    if (amount <= 0.0) return;
    MoveKeys(asset, AllKeys(asset, [&](uint32_t, double t) { return t >= at - kSameTime; }), amount, 0.0f);
    for (AnimationMarker& m : asset.markers) {
        if (m.time >= at - kSameTime) m.time += amount;
    }
    asset.duration += amount;
}

void RemoveTime(AnimationAsset& asset, double from, double to)
{
    if (to <= from) return;
    DeleteKeys(asset, AllKeys(asset, [&](uint32_t, double t) { return t > from + kSameTime && t < to - kSameTime; }));
    MoveKeys(asset, AllKeys(asset, [&](uint32_t, double t) { return t >= to - kSameTime; }), -(to - from), 0.0f);
    asset.markers.erase(std::remove_if(asset.markers.begin(), asset.markers.end(),
                                       [&](const AnimationMarker& m) { return m.time > from && m.time < to; }),
                        asset.markers.end());
    for (AnimationMarker& m : asset.markers) {
        if (m.time >= to) m.time -= to - from;
    }
    asset.duration = std::max(0.0, asset.duration - (to - from));
}

void TrimTracks(AnimationAsset& asset, const std::vector<uint32_t>& tracks, double from, double to)
{
    for (uint32_t t : tracks) {
        if (t >= asset.tracks.size()) continue;
        AnimationTrack& track = asset.tracks[t];
        for (int lane : Lanes(track)) {
            if (!IsCurveLane(track, lane) || track.curves[lane].Empty()) continue;
            AnimationCurve& curve = track.curves[lane];
            // Key the curve's own values at the cut points so what remains plays the same.
            for (double cut : {from, to}) {
                if (cut > curve.StartTime() && cut < curve.EndTime()) curve.SetKey(cut, curve.EvaluateKeys(cut));
            }
        }
    }
    std::set<uint32_t> chosen(tracks.begin(), tracks.end());
    DeleteKeys(asset, AllKeys(asset, [&](uint32_t t, double time) {
        return chosen.count(t) && (time < from - kSameTime || time > to + kSameTime);
    }));
}

std::vector<KeyRef> DuplicateKeys(AnimationAsset& asset, const std::vector<KeyRef>& keys, double frame)
{
    if (keys.empty()) return {};
    double first = 1e30, last = -1e30;
    for (const KeyRef& k : keys) {
        if (k.track >= asset.tracks.size()) continue;
        const double t = LaneTimes(asset.tracks[k.track], k.lane)[k.index];
        first = std::min(first, t);
        last = std::max(last, t);
    }
    const Clipboard clip = CopyKeys(asset, keys);
    return PasteKeys(asset, clip, last + frame); // the copy starts a frame after the selection ends
}

namespace {
// A section's clip length, loading its file when the clip is not embedded.
double SectionClipLength(const AnimationSection& section)
{
    if (section.clip) return ClipLength(*section.clip);
    if (const auto loaded = section.clipPath.empty() ? nullptr : AnimationLibrary::Load(section.clipPath)) return ClipLength(*loaded);
    return 0.0;
}
} // namespace

std::pair<uint32_t, size_t> AddSection(AnimationAsset& asset, uint32_t slot, AnimationSection section)
{
    const uint32_t track = FindOrAddTrack(asset, AnimationTrackKind::Clips, slot, {}, {});
    if (section.length <= 0.0) {
        const double clipLength = std::max(SectionClipLength(section), 1e-3);
        section.length = std::max(1e-3, (clipLength - section.clipIn) / std::max(1e-3, section.speed));
    }
    auto& sections = asset.tracks[track].sections;
    const auto at = std::upper_bound(sections.begin(), sections.end(), section.time,
                                     [](double t, const AnimationSection& s) { return t < s.time; });
    const size_t index = static_cast<size_t>(at - sections.begin());
    sections.insert(at, std::move(section));
    asset.duration = std::max(asset.duration, sections[index].End());
    return {track, index};
}

bool SplitSection(AnimationAsset& asset, uint32_t track, size_t index, double time)
{
    if (track >= asset.tracks.size() || index >= asset.tracks[track].sections.size()) return false;
    auto& sections = asset.tracks[track].sections;
    AnimationSection first = sections[index];
    if (time <= first.time + 1e-4 || time >= first.End() - 1e-4) return false;
    AnimationSection second = first;
    const double played = time - first.time;
    first.length = played;
    first.blendOut = 0.0;
    second.time = time;
    second.length -= played;
    second.blendIn = 0.0;
    if (second.repeat) {
        // A repeating section's second half picks up the loop where the first half stops, and still loops
        // over the same part of the clip.
        const double clipLength = SectionClipLength(second);
        const double period = clipLength - first.clipIn;
        second.phase = period > 1e-6 ? std::fmod(first.phase + played * first.speed, period) : 0.0;
    } else {
        second.clipIn = first.clipIn + played * first.speed;
    }
    sections[index] = std::move(first);
    sections.insert(sections.begin() + static_cast<std::ptrdiff_t>(index) + 1, std::move(second));
    return true;
}

std::optional<uint32_t> MakeClipFromTracks(AnimationAsset& asset, const std::vector<uint32_t>& tracks, const std::string& name,
                                           std::shared_ptr<const AnimationAsset>* clipOut, std::string& error)
{
    if (tracks.empty()) {
        error = "Select the tracks to make into a clip";
        return std::nullopt;
    }
    std::vector<uint32_t> sorted = tracks;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    const uint32_t slot = sorted.front() < asset.tracks.size() ? asset.tracks[sorted.front()].slot : 0;
    double first = 1e30, last = -1e30;
    for (uint32_t t : sorted) {
        if (t >= asset.tracks.size() || asset.tracks[t].slot != slot || asset.tracks[t].kind == AnimationTrackKind::Clips) {
            error = "A clip animates one object: choose key tracks of the same object";
            return std::nullopt;
        }
        double a = 0.0, b = 0.0;
        if (asset.tracks[t].KeyRange(a, b)) {
            first = std::min(first, a);
            last = std::max(last, b);
        }
    }
    if (first > last) {
        error = "The tracks have no keys";
        return std::nullopt;
    }
    // The clip holds the tracks moved to start at 0, addressing its object as slot 0.
    auto clip = std::make_shared<AnimationAsset>();
    clip->kind = AnimationAssetKind::Clip;
    clip->name = name;
    clip->frameRate = asset.frameRate;
    clip->duration = std::max(1e-3, last - first);
    for (uint32_t t : sorted) {
        AnimationTrack track = asset.tracks[t];
        track.slot = 0;
        AnimationAsset holder;
        holder.tracks.push_back(std::move(track));
        std::vector<KeyRef> all;
        for (int lane : Lanes(holder.tracks[0])) {
            const size_t n = LaneTimes(holder.tracks[0], lane).size();
            for (size_t i = 0; i < n; ++i) all.push_back({0, lane, i});
        }
        MoveKeys(holder, all, -first, 0.0f);
        clip->tracks.push_back(std::move(holder.tracks[0]));
    }
    for (auto it = sorted.rbegin(); it != sorted.rend(); ++it) asset.tracks.erase(asset.tracks.begin() + *it);
    AnimationSection section;
    section.time = first;
    section.length = std::max(1e-3, last - first);
    section.name = name;
    section.clip = clip;
    if (clipOut) *clipOut = clip;
    return AddSection(asset, slot, std::move(section)).first;
}

bool SameTrack(const AnimationTrack& a, const AnimationTrack& b)
{
    auto sameKey = [](const CurveKey& x, const CurveKey& y) {
        return x.time == y.time && x.value == y.value && x.interpolation == y.interpolation && x.tangentMode == y.tangentMode &&
               x.inSlope == y.inSlope && x.outSlope == y.outSlope && x.inWeight == y.inWeight && x.outWeight == y.outWeight &&
               x.weighted == y.weighted;
    };
    auto sameCurve = [&](const AnimationCurve& x, const AnimationCurve& y) {
        if (x.keys.size() != y.keys.size() || x.pre != y.pre || x.post != y.post || x.modifiers.size() != y.modifiers.size()) return false;
        for (size_t i = 0; i < x.modifiers.size(); ++i) {
            const CurveModifier &p = x.modifiers[i], &q = y.modifiers[i];
            if (p.type != q.type || p.amount != q.amount || p.frequency != q.frequency || p.phase != q.phase || p.damping != q.damping) return false;
        }
        return std::equal(x.keys.begin(), x.keys.end(), y.keys.begin(), sameKey);
    };
    if (a.kind != b.kind || a.name != b.name || a.slot != b.slot || a.childPath != b.childPath || a.property != b.property ||
        a.muted != b.muted || a.solo != b.solo || a.locked != b.locked || a.colour != b.colour || a.group != b.group ||
        a.rotationMode != b.rotationMode || a.faceTravel != b.faceTravel) {
        return false;
    }
    const MotionSettings &ma = a.motion, &mb = b.motion;
    if (ma.kind != mb.kind || ma.target != mb.target || ma.orient != mb.orient || ma.bank != mb.bank || ma.lookAhead != mb.lookAhead ||
        ma.offset != mb.offset || ma.loop != mb.loop || ma.world != mb.world || ma.radius != mb.radius || ma.height != mb.height) {
        return false;
    }
    for (size_t c = 0; c < a.curves.size(); ++c) {
        if (!sameCurve(a.curves[c], b.curves[c])) return false;
    }
    auto sameList = [](const auto& x, const auto& y, auto eq) {
        return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin(), eq);
    };
    return sameList(a.discrete, b.discrete, [](const DiscreteKey& x, const DiscreteKey& y) { return x.time == y.time && x.value == y.value && x.text == y.text; }) &&
           sameList(a.events, b.events, [](const EventKey& x, const EventKey& y) { return x.time == y.time && x.function == y.function && x.previewSafe == y.previewSafe && x.essential == y.essential; }) &&
           sameList(a.effects, b.effects, [](const EffectKey& x, const EffectKey& y) { return x.time == y.time && x.action == y.action && x.burst == y.burst; }) &&
           sameList(a.clips, b.clips, [](const ClipKey& x, const ClipKey& y) { return x.time == y.time && x.clip == y.clip && x.crossFade == y.crossFade; }) &&
           sameList(a.sections, b.sections, [](const AnimationSection& x, const AnimationSection& y) {
               return x.time == y.time && x.length == y.length && x.name == y.name && x.clipPath == y.clipPath && x.clip == y.clip &&
                      x.clipIn == y.clipIn && x.phase == y.phase && x.speed == y.speed && x.repeat == y.repeat && x.blendIn == y.blendIn &&
                      x.blendOut == y.blendOut && x.weight == y.weight && x.blend == y.blend && x.muted == y.muted && x.takes == y.takes;
           }) &&
           sameList(a.cuts, b.cuts, [](const CameraCutKey& x, const CameraCutKey& y) { return x.time == y.time && x.camera == y.camera && x.blend == y.blend; }) &&
           sameList(a.audio, b.audio, [](const AudioSection& x, const AudioSection& y) {
               return x.time == y.time && x.length == y.length && x.sound == y.sound && x.trimIn == y.trimIn && x.volume == y.volume &&
                      x.fadeIn == y.fadeIn && x.fadeOut == y.fadeOut && x.bus == y.bus && x.master == y.master && x.subtitle == y.subtitle &&
                      x.speaker == y.speaker && x.muted == y.muted;
           }) &&
           sameList(a.titles, b.titles, [](const TitleSection& x, const TitleSection& y) {
               return x.time == y.time && x.length == y.length && x.text == y.text && x.style == y.style && x.x == y.x && x.y == y.y &&
                      x.size == y.size && x.colour == y.colour && x.fadeIn == y.fadeIn && x.fadeOut == y.fadeOut && x.muted == y.muted;
           });
}

void RemoveTrack(AnimationAsset& asset, uint32_t track)
{
    if (track < asset.tracks.size()) asset.tracks.erase(asset.tracks.begin() + track);
}

double LastKeyTime(const AnimationAsset& asset)
{
    double last = 0.0;
    for (const AnimationTrack& track : asset.tracks) {
        double first = 0.0, end = 0.0;
        if (track.KeyRange(first, end)) last = std::max(last, end);
    }
    return last;
}

// ── Baking and recording ─────────────────────────────────────────────────────

float Smoothing(const AnimationTrack& track)
{
    for (const AnimationCurve& curve : track.curves) {
        for (const CurveModifier& m : curve.modifiers) {
            if (m.type == CurveModifierType::LegacySmoothing) return m.amount;
        }
    }
    return 0.0f;
}

bool SetSmoothing(AnimationAsset& asset, uint32_t track, float amount)
{
    if (track >= asset.tracks.size()) return false;
    amount = std::clamp(amount, 0.0f, 100.0f);
    bool changed = false;
    for (AnimationCurve& curve : asset.tracks[track].curves) {
        if (curve.keys.empty()) continue;
        auto& mods = curve.modifiers;
        const auto it = std::find_if(mods.begin(), mods.end(), [](const CurveModifier& m) { return m.type == CurveModifierType::LegacySmoothing; });
        if (amount <= 0.0f) {
            if (it == mods.end()) continue;
            mods.erase(it);
        } else if (it == mods.end()) {
            // First, so the other modifiers (noise, springs) move the smoothed path rather than being smoothed away.
            mods.insert(mods.begin(), {CurveModifierType::LegacySmoothing, amount});
        } else if (it->amount != amount) {
            it->amount = amount;
        } else {
            continue;
        }
        changed = true;
    }
    return changed;
}

size_t BakeModifiers(AnimationAsset& asset, uint32_t track, double frameRate, double from, double to)
{
    if (track >= asset.tracks.size() || frameRate <= 0.0) return 0;
    if (to <= from) {
        from = 0.0;
        to = std::max(asset.duration, LastKeyTime(asset));
    }
    AnimationTrack& t = asset.tracks[track];
    size_t baked = 0;
    for (AnimationCurve& curve : t.curves) {
        if (curve.modifiers.empty() || curve.keys.empty()) continue;
        const AnimationCurve live = curve;
        AnimationCurve result;
        result.pre = live.pre;
        result.post = live.post;
        const int frames = static_cast<int>(std::ceil((to - from) * frameRate - 1e-9));
        for (int f = 0; f <= frames; ++f) {
            const double time = std::min(to, from + f / frameRate);
            CurveKey key;
            key.time = time;
            key.value = live.Evaluate(time);
            key.interpolation = CurveInterpolation::Linear;
            result.keys.push_back(key);
        }
        // Keys outside the baked range stay as they were (without modifiers there).
        for (const CurveKey& k : live.keys) {
            if (k.time < from - kSameTime || k.time > to + kSameTime) result.keys.push_back(k);
        }
        result.Normalize();
        curve = std::move(result);
        ++baked;
    }
    return baked;
}

bool BakeMotion(AnimationAsset& asset, Scene& scene, Entity owner, uint32_t track, double frameRate, double from, double to,
                std::string& error)
{
    if (track >= asset.tracks.size() || asset.tracks[track].kind != AnimationTrackKind::Motion || frameRate <= 0.0) {
        error = "not a motion track";
        return false;
    }
    if (to <= from) {
        from = 0.0;
        to = std::max(asset.duration, LastKeyTime(asset));
    }
    const AnimationTrack motion = asset.tracks[track];
    Entity object = SequencePlayer::ResolveChild(scene, SequencePlayer::ResolveSlot(scene, owner, asset, motion.slot), motion.childPath);
    Entity target = SequencePlayer::ResolveSlot(scene, owner, asset, motion.motion.target);
    if (!object || !target || !object.HasComponent<TransformComponent>()) {
        error = "the motion's object or target is not in the scene";
        return false;
    }
    const Vec3 r = object.GetComponent<TransformComponent>().rotation;
    EulerDegrees previous{r.x * 57.29578f, r.y * 57.29578f, r.z * 57.29578f};
    std::vector<std::pair<double, MotionResult>> samples;
    const int frames = static_cast<int>(std::ceil((to - from) * frameRate - 1e-9));
    for (int f = 0; f <= frames; ++f) {
        const double time = std::min(to, from + f / frameRate);
        MotionResult result;
        if (!EvaluateMotion(scene, object, target, motion, time, previous, result)) continue;
        if (result.setsRotation) previous = result.rotation;
        samples.push_back({time, result});
    }
    if (samples.empty()) {
        error = "the motion gives no values";
        return false;
    }
    RemoveTrack(asset, track);
    for (const auto& [time, result] : samples) {
        if (result.setsPosition) {
            KeyProperty(asset, motion.slot, motion.childPath, "Transform.position", time, {result.position.x, result.position.y, result.position.z, 0.0f},
                        {}, CurveInterpolation::Linear, error);
        }
        if (result.setsRotation) {
            KeyProperty(asset, motion.slot, motion.childPath, "Transform.rotation", time, {result.rotation[0], result.rotation[1], result.rotation[2], 0.0f},
                        {}, CurveInterpolation::Linear, error, RotationMode::Spin);
        }
    }
    return true;
}

std::optional<uint32_t> ApplyRecording(AnimationAsset& asset, uint32_t slot, const RecordedChannel& channel, float smoothing,
                                       float tolerance, std::string& error)
{
    const AnimatableProperty* property = AnimatablePropertyRegistry::Instance().Find(channel.property);
    if (!property) {
        error = "unknown property " + channel.property;
        return std::nullopt;
    }
    const bool text = property->kind == AnimValueKind::String;
    const size_t count = text ? channel.text.size() : channel.samples.size();
    if (count < 2) return std::nullopt;
    // Skipped when nothing changed during the take.
    bool changed = false;
    const int channels = ChannelCount(property->kind);
    for (size_t i = 1; i < count && !changed; ++i) {
        if (text) {
            changed = channel.text[i].second != channel.text[0].second;
        } else {
            for (int c = 0; c < channels; ++c) changed |= std::fabs(channel.samples[i].second[c] - channel.samples[0].second[c]) > 1e-5f;
        }
    }
    if (!changed) return std::nullopt;
    const double first = text ? channel.text.front().first : channel.samples.front().first;
    const double last = text ? channel.text.back().first : channel.samples.back().first;
    // Keys already in the take's range are replaced.
    std::optional<uint32_t> existing;
    for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
        if (asset.tracks[t].slot == slot && asset.tracks[t].childPath.empty() && asset.tracks[t].property == channel.property) existing = t;
    }
    if (existing) {
        DeleteKeys(asset, AllKeys(asset, [&](uint32_t t, double time) { return t == *existing && time >= first - kSameTime && time <= last + kSameTime; }));
    }
    // Smoothing: a centred moving average over up to a quarter of a second at full strength.
    std::vector<std::pair<double, AnimValue>> values = channel.samples;
    if (!text && smoothing > 0.0f && values.size() > 2) {
        const double spacing = (last - first) / static_cast<double>(values.size() - 1);
        const int radius = std::max(1, static_cast<int>(std::round(0.25 * std::clamp(smoothing, 0.0f, 1.0f) / std::max(1e-4, spacing))));
        std::vector<std::pair<double, AnimValue>> smoothed = values;
        for (size_t i = 1; i + 1 < values.size(); ++i) {
            const int lo = std::max<int>(0, static_cast<int>(i) - radius), hi = std::min<int>(static_cast<int>(values.size()) - 1, static_cast<int>(i) + radius);
            AnimValue sum{};
            for (int k = lo; k <= hi; ++k) {
                for (int c = 0; c < 4; ++c) sum[c] += values[static_cast<size_t>(k)].second[c];
            }
            for (int c = 0; c < 4; ++c) smoothed[i].second[c] = sum[c] / static_cast<float>(hi - lo + 1);
        }
        values = std::move(smoothed);
    }
    std::optional<uint32_t> written;
    for (size_t i = 0; i < count; ++i) {
        const double time = text ? channel.text[i].first : values[i].first;
        const auto result = KeyProperty(asset, slot, {}, channel.property, time, text ? AnimValue{} : values[i].second,
                                        text ? channel.text[i].second : std::string(), CurveInterpolation::Cubic, error,
                                        RotationMode::Smooth);
        if (!result) return std::nullopt;
        written = result->track;
    }
    if (written && tolerance > 0.0f && !text) {
        for (AnimationCurve& curve : asset.tracks[*written].curves) {
            if (!curve.keys.empty()) ReduceKeys(curve, tolerance);
        }
    }
    return written;
}

// ── Quick Animate ───────────────────────────────────────────────────────────

const char* QuickAnimationName(QuickAnimation kind)
{
    switch (kind) {
    case QuickAnimation::FlyBy: return "Fly-by";
    case QuickAnimation::Orbit: return "Orbit";
    case QuickAnimation::Spin: return "Spin";
    case QuickAnimation::Bob: return "Bob";
    case QuickAnimation::Pulse: return "Pulse";
    case QuickAnimation::Fade: return "Fade";
    default: return "Flicker";
    }
}

bool QuickAnimate(AnimationAsset& asset, uint32_t slot, Entity target, QuickAnimation kind,
                  const QuickAnimateOptions& options, std::string& error)
{
    if (!target || !target.HasComponent<TransformComponent>()) {
        error = "Quick Animate needs an object with a transform";
        return false;
    }
    const auto& transform = target.GetComponent<TransformComponent>();
    const Vec3 p = transform.position;
    const Vec3 s = transform.scale;
    constexpr float kRadToDeg = 57.2957795f;
    const Vec3 r = vscale(transform.rotation, kRadToDeg);
    const double t0 = options.start, d = std::max(0.1, options.duration);
    const float a = options.amount;
    auto key = [&](const char* property, double time, AnimValue value, CurveInterpolation interp = CurveInterpolation::Cubic,
                   std::optional<RotationMode> mode = std::nullopt) {
        return KeyProperty(asset, slot, {}, property, time, value, {}, interp, error, mode).has_value();
    };
    auto cycleTrack = [&](const char* property) {
        for (AnimationTrack& t : asset.tracks) {
            if (t.slot == slot && t.childPath.empty() && t.property == property) {
                for (AnimationCurve& c : t.curves) c.post = c.Empty() ? c.post : Extrapolation::Cycle;
            }
        }
    };
    bool ok = true;
    switch (kind) {
    case QuickAnimation::FlyBy: {
        // A straight pass along the object's own path, starting off to one side and banking into the turn.
        const float reach = 20.0f * a;
        ok &= key("Transform.position", t0, {p.x - reach, p.y, p.z, 0});
        ok &= key("Transform.position", t0 + d, {p.x + reach, p.y, p.z, 0});
        ok &= key("Transform.rotation", t0, {r.x, r.y, r.z + 20.0f, 0});
        ok &= key("Transform.rotation", t0 + d * 0.5, {r.x, r.y, r.z, 0});
        ok &= key("Transform.rotation", t0 + d, {r.x, r.y, r.z - 20.0f, 0});
        break;
    }
    case QuickAnimation::Orbit: {
        // Around the object's current position, facing along the circle; Smooth rotation keeps the turn clean.
        const float radius = 5.0f * a;
        for (int i = 0; i <= 8; ++i) {
            const double angle = i * 3.14159265358979 / 4.0;
            const double time = t0 + d * i / 8.0;
            ok &= key("Transform.position", time,
                      {p.x + radius * static_cast<float>(std::sin(angle)), p.y, p.z + radius * static_cast<float>(std::cos(angle)), 0});
            ok &= key("Transform.rotation", time, {r.x, r.y + static_cast<float>(i * 45.0 + 90.0), r.z, 0},
                      CurveInterpolation::Cubic, RotationMode::Spin);
        }
        break;
    }
    case QuickAnimation::Spin:
        ok &= key("Transform.rotation", t0, {r.x, r.y, r.z, 0}, CurveInterpolation::Linear, RotationMode::Spin);
        ok &= key("Transform.rotation", t0 + d, {r.x, r.y + 360.0f * a, r.z, 0}, CurveInterpolation::Linear, RotationMode::Spin);
        cycleTrack("Transform.rotation");
        break;
    case QuickAnimation::Bob:
        ok &= key("Transform.position", t0, {p.x, p.y, p.z, 0});
        ok &= key("Transform.position", t0 + d * 0.5, {p.x, p.y + 0.5f * a, p.z, 0});
        ok &= key("Transform.position", t0 + d, {p.x, p.y, p.z, 0});
        cycleTrack("Transform.position");
        break;
    case QuickAnimation::Pulse:
        ok &= key("Transform.scale", t0, {s.x, s.y, s.z, 0});
        ok &= key("Transform.scale", t0 + d * 0.5, {s.x * (1.0f + 0.2f * a), s.y * (1.0f + 0.2f * a), s.z * (1.0f + 0.2f * a), 0});
        ok &= key("Transform.scale", t0 + d, {s.x, s.y, s.z, 0});
        cycleTrack("Transform.scale");
        break;
    case QuickAnimation::Fade:
        if (target.HasComponent<MaterialComponent>()) {
            const float opacity = target.GetComponent<MaterialComponent>().opacity;
            ok &= key("Material.opacity", t0, {opacity, 0, 0, 0});
            ok &= key("Material.opacity", t0 + d, {0, 0, 0, 0});
        } else if (target.HasComponent<LightComponent>()) {
            const float intensity = target.GetComponent<LightComponent>().intensity;
            ok &= key("Light.intensity", t0, {intensity, 0, 0, 0});
            ok &= key("Light.intensity", t0 + d, {0, 0, 0, 0});
        } else {
            error = "Fade needs a material or a light";
            return false;
        }
        break;
    case QuickAnimation::Flicker: {
        if (!target.HasComponent<LightComponent>()) {
            error = "Flicker needs a light";
            return false;
        }
        const float base = target.GetComponent<LightComponent>().intensity;
        // Fixed, irregular steps: a repeatable flicker that cycles.
        static const float pattern[] = {1.0f, 0.35f, 0.9f, 0.6f, 1.0f, 0.2f, 0.8f, 1.0f};
        const int steps = static_cast<int>(sizeof(pattern) / sizeof(pattern[0]));
        for (int i = 0; i < steps; ++i) {
            const float level = 1.0f - (1.0f - pattern[i]) * std::clamp(a, 0.0f, 1.0f);
            ok &= key("Light.intensity", t0 + d * i / steps, {base * level, 0, 0, 0}, CurveInterpolation::Constant);
        }
        ok &= key("Light.intensity", t0 + d, {base, 0, 0, 0}, CurveInterpolation::Constant);
        cycleTrack("Light.intensity");
        break;
    }
    }
    if (ok) asset.duration = std::max(asset.duration, t0 + d);
    return ok;
}

} // namespace Hephaestus::AnimationEdit
