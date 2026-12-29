#include "SequencePlayer.h"

#include "AnimationEvaluator.h"
#include "AnimationLibrary.h"
#include "MotionPaths.h"
#include "Timeline.h"
#include "CharacterPlayback.h"
#include "../Scene/ActiveCameraSync.h"
#include "../Scene/CharacterComponent.h"
#include "../Scene/Components.h"
#include "../Scene/ParticleSimulation.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace Hephaestus::SequencePlayer {
namespace {

bool NameIs(Entity e, std::string_view name)
{
    return e.HasComponent<TagComponent>() && e.GetComponent<TagComponent>().tag == name;
}

Entity ChildNamed(Scene& scene, Entity parent, std::string_view name)
{
    for (Entity child : scene.GetChildren(parent)) {
        if (NameIs(child, name)) return child;
    }
    return {};
}

// Walks '/'-separated names; `from` null starts at the scene's root entities.
Entity WalkPath(Scene& scene, Entity from, std::string_view path)
{
    Entity current = from;
    bool atRoot = !from;
    while (!path.empty()) {
        const size_t slash = path.find('/');
        const std::string_view name = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view() : path.substr(slash + 1);
        if (name.empty()) continue;
        if (atRoot) {
            current = {};
            for (auto handle : scene.GetEntitiesWith<TagComponent>()) {
                Entity e(handle, &scene);
                if (!scene.GetParent(e) && NameIs(e, name)) {
                    current = e;
                    break;
                }
            }
            atRoot = false;
        } else {
            current = ChildNamed(scene, current, name);
        }
        if (!current) return {};
    }
    return current;
}

// The entity a track (or layer track) drives.
Entity TrackTarget(Scene& scene, Entity owner, const AnimationAsset& asset, uint32_t slot, const std::string& childPath)
{
    Entity root = ResolveSlot(scene, owner, asset, slot);
    return root ? ResolveChild(scene, root, childPath) : Entity{};
}

struct Pending {
    Entity target;
    const AnimatableProperty* property = nullptr;
    AnimValue value{};
};

Pending* FindPending(std::vector<Pending>& pending, Entity target, const AnimatableProperty* property)
{
    for (Pending& p : pending) {
        if (p.target == target && p.property == property) return &p;
    }
    return nullptr;
}

// The value a curve track gives on top of `current`; false when the track drives nothing numeric.
bool SampleCurveTrack(const AnimationTrack& track, const AnimatableProperty& property, double time, AnimValue& value)
{
    if (track.kind == AnimationTrackKind::Rotation) {
        const EulerDegrees e = SampleRotation(track, time);
        value = {e[0], e[1], e[2], value[3]};
        return true;
    }
    if (track.kind != AnimationTrackKind::Property || !IsCurveKind(property.kind)) return false;
    SampleTrack(track, time, ChannelCount(property.kind), value);
    return true;
}

void ApplyDiscrete(Entity target, const AnimationTrack& track, const AnimatableProperty& property, double time)
{
    const DiscreteKey* active = nullptr;
    for (const DiscreteKey& key : track.discrete) {
        if (key.time > time) break;
        active = &key;
    }
    if (!active) return;
    if (property.kind == AnimValueKind::String) {
        if (property.setText) property.setText(target, active->text);
    } else if (property.set) {
        AnimValue value{};
        if (property.get) property.get(target, value);
        value[0] = active->value;
        property.set(target, value);
    }
}

void SampleCharacterClip(Entity target, const AnimationTrack& track, double time)
{
    if (!target.HasComponent<CharacterComponent>()) return;
    const ClipKey* active = nullptr;
    for (const ClipKey& key : track.clips) {
        if (key.time > time) break;
        if (!key.clip.empty()) active = &key;
    }
    auto& character = target.GetComponent<CharacterComponent>();
    if (!active || !character.runtimeReady) return;
    std::string error;
    const AnimationClip* clip = FindClip(character.clips, active->clip, error);
    if (!clip) return;
    float local = static_cast<float>(std::max(0.0, time - active->time));
    const float length = CharacterAnimationSystem::ClipDuration(character, active->clip.c_str());
    if (clip->loop && length > 0.0f) local = std::fmod(local, length);
    CharacterAnimationSystem::SampleAtTime(character, active->clip, clip->startTime + local, error);
}

const AnimValue& RestValue(std::vector<SequenceRestValue>& rest, Entity target, const AnimatableProperty* property)
{
    for (const SequenceRestValue& r : rest) {
        if (r.target == static_cast<entt::entity>(target) && r.property == property) return r.value;
    }
    SequenceRestValue r;
    r.target = target;
    r.property = property;
    if (property->get) property->get(target, r.value);
    rest.push_back(r);
    return rest.back().value;
}

bool LayerAllows(const AnimationLayer& layer, const std::string& property)
{
    return layer.properties.empty() ||
           std::find(layer.properties.begin(), layer.properties.end(), property) != layer.properties.end();
}

// The clip a layer or section plays: embedded, or loaded (and cached) from its file.
const AnimationAsset* ClipOf(const std::shared_ptr<const AnimationAsset>& clip, const std::string& path,
                             std::shared_ptr<const AnimationAsset>& hold)
{
    if (clip) return clip.get();
    if (path.empty()) return nullptr;
    hold = AnimationLibrary::Load(path);
    return hold.get();
}

bool Allows(const std::vector<std::string>* mask, const std::string& property)
{
    return !mask || mask->empty() || std::find(mask->begin(), mask->end(), property) != mask->end();
}

// One clip played on `root` at its own time `local`, blended over what is already pending: Override moves values
// toward the clip's by `weight` (rotations on the shortest turn), Additive adds `weight` times the clip's change
// from its first keys. Step properties switch once the clip is at least half in. The clip itself is not changed.
void ApplyClipInstance(Scene& scene, Entity root, const AnimationAsset& clip, double local, double weight, LayerBlend blend,
                       const std::vector<std::string>* mask, std::vector<Pending>& pending, std::vector<SequenceRestValue>& rest)
{
    if (weight <= 0.0 || !root) return;
    for (const AnimationTrack& track : clip.tracks) {
        if (track.muted || !Allows(mask, track.property)) continue;
        const AnimatableProperty* property = AnimatablePropertyRegistry::Instance().Find(track.property);
        if (!property) continue;
        Entity target = ResolveChild(scene, root, track.childPath);
        if (!target) continue;
        if (track.kind == AnimationTrackKind::Discrete) {
            if (weight >= 0.5 && blend == LayerBlend::Override) ApplyDiscrete(target, track, *property, local);
            continue;
        }
        if (!IsCurveKind(property->kind)) continue;
        Pending* entry = FindPending(pending, target, property);
        if (!entry) {
            pending.push_back({target, property, RestValue(rest, target, property)});
            entry = &pending.back();
        }
        AnimValue clipValue = entry->value;
        if (!SampleCurveTrack(track, *property, local, clipValue)) continue;
        if (track.kind == AnimationTrackKind::Rotation && blend == LayerBlend::Override) {
            const EulerDegrees blended = BlendRotation({entry->value[0], entry->value[1], entry->value[2]},
                                                       {clipValue[0], clipValue[1], clipValue[2]}, static_cast<float>(weight));
            entry->value = {blended[0], blended[1], blended[2], entry->value[3]};
            continue;
        }
        const int channels = ChannelCount(property->kind);
        for (int c = 0; c < channels; ++c) {
            if (track.curves[c].Empty()) continue;
            if (blend == LayerBlend::Override) {
                entry->value[c] = static_cast<float>(entry->value[c] + (clipValue[c] - entry->value[c]) * weight);
            } else {
                entry->value[c] = static_cast<float>(entry->value[c] + (clipValue[c] - track.curves[c].keys.front().value) * weight);
            }
        }
    }
}

void ApplyLayer(Scene& scene, Entity owner, const AnimationAsset& asset, const AnimationLayer& layer, double time,
                std::vector<Pending>& pending, std::vector<SequenceRestValue>& rest)
{
    if (layer.muted) return;
    std::shared_ptr<const AnimationAsset> hold;
    const AnimationAsset* clip = ClipOf(layer.clip, layer.clipPath, hold);
    if (!clip) return;
    const double weight = layer.weight.Empty() ? 1.0 : std::clamp(static_cast<double>(layer.weight.Evaluate(time)), 0.0, 1.0);
    ApplyClipInstance(scene, ResolveSlot(scene, owner, asset, layer.slot), *clip, time - layer.offset, weight, layer.blend,
                      &layer.properties, pending, rest);
}

// A Clips track: each section in time order blends over what is pending, so overlapping sections cross-fade.
void ApplySections(Scene& scene, Entity owner, const AnimationAsset& asset, const AnimationTrack& track, double time,
                   std::vector<Pending>& pending, std::vector<SequenceRestValue>& rest)
{
    Entity root = TrackTarget(scene, owner, asset, track.slot, track.childPath);
    if (!root) return;
    for (const AnimationSection& section : track.sections) {
        const float weight = SectionWeight(section, time);
        if (weight <= 0.0f) continue;
        std::shared_ptr<const AnimationAsset> hold;
        const AnimationAsset* clip = ClipOf(section.clip, section.clipPath, hold);
        if (!clip) continue;
        ApplyClipInstance(scene, root, *clip, SectionClipTime(section, ClipLength(*clip), time), weight, section.blend, nullptr,
                          pending, rest);
    }
}

// A Motion track: the object's position and facing from a path, a look-at target or an orbit, over whatever its
// keys and clips set (constraints apply last).
// The value an object's property will be given this frame, starting from what it has now.
Pending* PendingFor(std::vector<Pending>& pending, Entity object, const AnimatableProperty* property)
{
    Pending* p = FindPending(pending, object, property);
    if (!p) {
        Pending made{object, property, {}};
        property->get(object, made.value);
        pending.push_back(made);
        p = &pending.back();
    }
    return p;
}

bool FacesTravel(const AnimationTrack& track)
{
    return track.faceTravel && track.kind == AnimationTrackKind::Property && track.property == "Transform.position";
}

// A position track that faces the way it goes turns its object along its keyed path (after any rotation keys).
void ApplyFaceTravel(Scene& scene, Entity owner, const AnimationAsset& asset, const AnimationTrack& track, double time,
                     std::vector<Pending>& pending)
{
    Entity object = TrackTarget(scene, owner, asset, track.slot, track.childPath);
    const AnimatableProperty* rotation = AnimatablePropertyRegistry::Instance().Find("Transform.rotation");
    Vec3 direction;
    if (!object || !rotation || !object.HasComponent<TransformComponent>() || !TravelDirection(track, time, direction)) return;
    Pending* rot = PendingFor(pending, object, rotation);
    const EulerDegrees facing = FacingAlong(scene, object, direction, {rot->value[0], rot->value[1], rot->value[2]});
    rot->value = {facing[0], facing[1], facing[2], rot->value[3]};
}

void ApplyMotion(Scene& scene, Entity owner, const AnimationAsset& asset, const AnimationTrack& track, double time,
                 std::vector<Pending>& pending)
{
    Entity object = TrackTarget(scene, owner, asset, track.slot, track.childPath);
    Entity target = ResolveSlot(scene, owner, asset, track.motion.target);
    if (!object || !target || !object.HasComponent<TransformComponent>()) return;
    const AnimatablePropertyRegistry& registry = AnimatablePropertyRegistry::Instance();
    const AnimatableProperty* position = registry.Find("Transform.position");
    const AnimatableProperty* rotation = registry.Find("Transform.rotation");
    if (!position || !rotation) return;
    auto entry = [&](const AnimatableProperty* property) { return PendingFor(pending, object, property); };
    Pending* rot = entry(rotation);
    MotionResult result;
    if (!EvaluateMotion(scene, object, target, track, time, {rot->value[0], rot->value[1], rot->value[2]}, result)) return;
    if (result.setsRotation) rot->value = {result.rotation[0], result.rotation[1], result.rotation[2], rot->value[3]};
    if (result.setsPosition) {
        Pending* pos = entry(position);
        pos->value = {result.position.x, result.position.y, result.position.z, pos->value[3]};
    }
}

// The camera a sequence's cuts give at a time.
struct CutState {
    bool any = false;     ///< the asset has cut tracks
    Entity camera;
    Entity from;
    float weight = 1.0f;
};

void EvaluateCuts(Scene& scene, Entity owner, const AnimationAsset& asset, const AnimationTrack& track, double time, CutState& cut)
{
    cut.any = true;
    const CameraCutKey* active = nullptr;
    const CameraCutKey* previous = nullptr;
    for (const CameraCutKey& key : track.cuts) {
        if (key.time > time) break;
        previous = active;
        active = &key;
    }
    if (!active) return;
    cut.camera = ResolveSlot(scene, owner, asset, active->camera);
    cut.from = {};
    cut.weight = 1.0f;
    if (previous && active->blend > 0.0 && time < active->time + active->blend) {
        const float u = static_cast<float>((time - active->time) / active->blend);
        cut.from = ResolveSlot(scene, owner, asset, previous->camera);
        cut.weight = u * u * (3.0f - 2.0f * u);
    }
}

constexpr int kMaxShotDepth = 8;

void ApplyInto(Scene& scene, Entity owner, const AnimationAsset& asset, double time, std::vector<SequenceRestValue>& rest,
               bool sampleCharacterClips, std::vector<Pending>& pending, CutState& cut, int depth);

// A Shots track: the playing shot's sequence applies over what is pending, its own cuts replacing the parent's. Values
// that any shot on the track changes start from their rest value, so a shot's changes end with the shot.
void ApplyShots(Scene& scene, Entity owner, const AnimationTrack& track, double time, std::vector<SequenceRestValue>& rest,
                bool sampleCharacterClips, std::vector<Pending>& pending, CutState& cut, int depth)
{
    if (depth >= kMaxShotDepth) return;
    const AnimationSection* playing = nullptr;
    for (const AnimationSection& section : track.sections) {
        if (section.muted) continue;
        std::shared_ptr<const AnimationAsset> hold;
        const AnimationAsset* shot = ClipOf(section.clip, section.clipPath, hold);
        if (!shot) continue;
        ForEachBoundProperty(scene, owner, *shot, [&](Entity target, const AnimatableProperty& property) {
            if (!IsCurveKind(property.kind) || FindPending(pending, target, &property)) return;
            pending.push_back({target, &property, RestValue(rest, target, &property)});
        });
        if (time >= section.time && time < section.End()) playing = &section;
    }
    if (!playing) return;
    std::shared_ptr<const AnimationAsset> hold;
    const AnimationAsset* shot = ClipOf(playing->clip, playing->clipPath, hold);
    CutState inner;
    ApplyInto(scene, owner, *shot, SectionClipTime(*playing, std::max(shot->duration, 1e-3), time), rest, sampleCharacterClips,
              pending, inner, depth + 1);
    if (inner.camera) cut = inner;
    cut.any = cut.any || inner.any;
}

void FireEffect(Scene& scene, Entity target, const EffectKey& key)
{
    if (!target.HasComponent<ParticleEmitterComponent>()) return;
    auto& emitter = target.GetComponent<ParticleEmitterComponent>();
    const Mat4 world = scene.GetWorldTransform(target);
    if (key.action == EffectAction::Play) {
        Particles::Play(emitter, world);
    } else if (key.action == EffectAction::Stop) {
        Particles::Stop(emitter);
    } else {
        Particles::Burst(emitter, world, key.burst > 0 ? key.burst : std::max(1, emitter.burst));
    }
}

void FireClip(Entity target, const ClipKey& key)
{
    if (!target.HasComponent<CharacterComponent>() || key.clip.empty()) return;
    std::string error;
    auto& character = target.GetComponent<CharacterComponent>();
    if (key.crossFade > 0.0f) {
        CharacterAnimationSystem::CrossFade(character, key.clip, key.crossFade, error);
    } else {
        CharacterAnimationSystem::Play(character, key.clip, error);
    }
}

} // namespace

Entity ResolveSlot(Scene& scene, Entity owner, const AnimationAsset& asset, uint32_t slot)
{
    if (asset.kind == AnimationAssetKind::Clip) return slot == 0 ? owner : Entity{};
    if (slot >= asset.bindings.size()) return {};
    const BindingSlot& binding = asset.bindings[slot];
    if (binding.self) return owner;
    if (binding.stableId != 0) {
        for (auto handle : scene.GetEntitiesWith<StableIdComponent>()) {
            if (scene.GetRegistry().get<StableIdComponent>(handle).id == binding.stableId) return {handle, &scene};
        }
    }
    if (!binding.path.empty()) {
        if (Entity e = WalkPath(scene, {}, binding.path)) return e;
    }
    return binding.name.empty() ? Entity{} : scene.FindEntityByName(binding.name);
}

Entity ResolveChild(Scene& scene, Entity root, const std::string& childPath)
{
    return childPath.empty() ? root : WalkPath(scene, root, childPath);
}

namespace {

void ApplyInto(Scene& scene, Entity owner, const AnimationAsset& asset, double time, std::vector<SequenceRestValue>& rest,
               bool sampleCharacterClips, std::vector<Pending>& pending, CutState& cut, int depth)
{
    const AnimatablePropertyRegistry& registry = AnimatablePropertyRegistry::Instance();
    const bool anySolo = std::any_of(asset.tracks.begin(), asset.tracks.end(), [](const AnimationTrack& t) { return t.solo; });
    // Finding an object searches the scene; an object's tracks usually follow each other.
    const AnimationTrack* found = nullptr;
    Entity foundTarget;
    for (const AnimationTrack& track : asset.tracks) {
        if (track.muted || (anySolo && !track.solo)) continue;
        if (track.kind == AnimationTrackKind::CharacterClip) {
            if (sampleCharacterClips) {
                if (Entity target = TrackTarget(scene, owner, asset, track.slot, track.childPath)) SampleCharacterClip(target, track, time);
            }
            continue;
        }
        if (track.kind == AnimationTrackKind::CameraCut) {
            EvaluateCuts(scene, owner, asset, track, time, cut);
            continue;
        }
        if (track.kind != AnimationTrackKind::Property && track.kind != AnimationTrackKind::Rotation &&
            track.kind != AnimationTrackKind::Discrete) {
            continue;
        }
        const AnimatableProperty* property = registry.Find(track.property);
        if (!property) continue;
        if (!found || found->slot != track.slot || found->childPath != track.childPath) {
            foundTarget = TrackTarget(scene, owner, asset, track.slot, track.childPath);
            found = &track;
        }
        Entity target = foundTarget;
        if (!target) continue;
        if (track.kind == AnimationTrackKind::Discrete) {
            ApplyDiscrete(target, track, *property, time);
            continue;
        }
        Pending* entry = FindPending(pending, target, property);
        if (!entry) {
            Pending p{target, property, {}};
            if (!property->get || !property->get(target, p.value)) continue; // the entity lacks the component
            pending.push_back(p);
            entry = &pending.back();
        }
        SampleCurveTrack(track, *property, time, entry->value);
    }
    for (const AnimationTrack& track : asset.tracks) {
        if (track.muted || (anySolo && !track.solo)) continue;
        if (track.kind == AnimationTrackKind::Clips) ApplySections(scene, owner, asset, track, time, pending, rest);
        if (track.kind == AnimationTrackKind::Shots) ApplyShots(scene, owner, track, time, rest, sampleCharacterClips, pending, cut, depth);
    }
    for (const AnimationLayer& layer : asset.layers) ApplyLayer(scene, owner, asset, layer, time, pending, rest);
    // Motion reads where things are now (a path's points, the object looked at or chased), so what this frame has
    // set so far is written first, and each motion before the next: otherwise a path in a set shown from this frame,
    // or a ship that a camera follows, is where it was a frame ago (at a cut, somewhere else entirely).
    auto write = [&]() {
        for (Pending& p : pending) {
            if (p.property->set) p.property->set(p.target, p.value);
        }
    };
    bool wrote = false;
    for (const AnimationTrack& track : asset.tracks) {
        const bool faces = FacesTravel(track);
        if ((track.kind != AnimationTrackKind::Motion && !faces) || track.muted || (anySolo && !track.solo)) continue;
        if (!wrote) write();
        if (faces) {
            ApplyFaceTravel(scene, owner, asset, track, time, pending);
        } else {
            ApplyMotion(scene, owner, asset, track, time, pending);
        }
        write();
        wrote = true;
    }
}

} // namespace

void Apply(Scene& scene, Entity owner, const AnimationAsset& asset, double time, std::vector<SequenceRestValue>& rest,
           bool sampleCharacterClips)
{
    std::vector<Pending> pending;
    CutState cut;
    ApplyInto(scene, owner, asset, time, rest, sampleCharacterClips, pending, cut, 0);
    for (Pending& p : pending) {
        if (p.property->set) p.property->set(p.target, p.value);
    }
    if (cut.camera) {
        SetCinematicCamera(scene, {owner, cut.camera, cut.from ? static_cast<entt::entity>(cut.from) : entt::null, cut.weight});
    } else if (cut.any) {
        ClearCinematicCamera(scene, owner);
    }
}

void FireRange(Scene& scene, Entity owner, const AnimationAsset& asset, double from, double to,
               const SequenceEventHandler& onEvent, FireFilter filter)
{
    const bool previewOnly = filter == FireFilter::PreviewSafe;
    auto crossed = [&](double t) { return t > from && t <= to; };
    const bool anySolo = std::any_of(asset.tracks.begin(), asset.tracks.end(), [](const AnimationTrack& t) { return t.solo; });
    for (const AnimationTrack& track : asset.tracks) {
        if (track.muted || (anySolo && !track.solo)) continue;
        if (track.kind == AnimationTrackKind::Shots) {
            // Each shot fires its own keys over the part of the range it plays.
            for (const AnimationSection& section : track.sections) {
                if (section.muted || to <= section.time || from >= section.End()) continue;
                std::shared_ptr<const AnimationAsset> hold;
                const AnimationAsset* shot = ClipOf(section.clip, section.clipPath, hold);
                if (!shot) continue;
                const double length = std::max(shot->duration, 1e-3);
                const double a = from < section.time ? section.clipIn - 1e-4 : SectionClipTime(section, length, from);
                FireRange(scene, owner, *shot, a, SectionClipTime(section, length, std::min(to, section.End())), onEvent, filter);
            }
            continue;
        }
        if (track.kind == AnimationTrackKind::Clips) {
            // A section fires its clip's keys at the clip times it passes (both sides of a repeat's wrap).
            Entity root = TrackTarget(scene, owner, asset, track.slot, track.childPath);
            for (const AnimationSection& section : track.sections) {
                if (!root || section.muted || to <= section.time || from >= section.End()) continue;
                std::shared_ptr<const AnimationAsset> hold;
                const AnimationAsset* clip = ClipOf(section.clip, section.clipPath, hold);
                if (!clip) continue;
                const double length = ClipLength(*clip);
                const double end = std::min(to, section.End());
                if (!section.repeat || length - section.clipIn <= 1e-6) {
                    const double a = from < section.time ? section.clipIn - 1e-4 : SectionClipTime(section, length, from);
                    FireRange(scene, root, *clip, a, SectionClipTime(section, length, end), onEvent, filter);
                    continue;
                }
                // Repeating: walk the loops the range covers, each from the loop's start (keys there included).
                const double period = length - section.clipIn;
                const double startPos = from < section.time ? section.phase - 1e-4 : section.phase + (from - section.time) * section.speed;
                const double endPos = section.phase + (end - section.time) * section.speed;
                int guard = 0;
                for (double cycle = std::floor(std::max(startPos, 0.0) / period) * period; cycle < endPos && guard < 10000; cycle += period, ++guard) {
                    const double lo = startPos < cycle ? -1e-4 : startPos - cycle;
                    const double hi = std::min(endPos, cycle + period) - cycle;
                    FireRange(scene, root, *clip, section.clipIn + lo, section.clipIn + hi, onEvent, filter);
                }
            }
            continue;
        }
        if (track.kind != AnimationTrackKind::Event && track.kind != AnimationTrackKind::Effect &&
            track.kind != AnimationTrackKind::CharacterClip) {
            continue;
        }
        if (previewOnly && track.kind != AnimationTrackKind::Event) continue;
        Entity target = TrackTarget(scene, owner, asset, track.slot, track.childPath);
        if (!target) continue;
        for (const EventKey& key : track.events) {
            const bool wanted = filter == FireFilter::All || (previewOnly && key.previewSafe) || (filter == FireFilter::Essential && key.essential);
            if (crossed(key.time) && onEvent && !key.function.empty() && wanted) onEvent(target, key.function);
        }
        if (filter == FireFilter::Essential) {
            // Skipping: only the state the keys leave matters, so the last Play or Stop and the last clip in the range.
            const EffectKey* lastEffect = nullptr;
            for (const EffectKey& key : track.effects) {
                if (crossed(key.time) && key.action != EffectAction::Burst) lastEffect = &key;
            }
            if (lastEffect) FireEffect(scene, target, *lastEffect);
            const ClipKey* lastClip = nullptr;
            for (const ClipKey& key : track.clips) {
                if (crossed(key.time)) lastClip = &key;
            }
            if (lastClip) FireClip(target, *lastClip);
            continue;
        }
        for (const EffectKey& key : track.effects) {
            if (crossed(key.time)) FireEffect(scene, target, key);
        }
        for (const ClipKey& key : track.clips) {
            if (crossed(key.time)) FireClip(target, key);
        }
    }
}

void ForEachBoundProperty(Scene& scene, Entity owner, const AnimationAsset& asset,
                          const std::function<void(Entity, const AnimatableProperty&)>& fn)
{
    const AnimatablePropertyRegistry& registry = AnimatablePropertyRegistry::Instance();
    auto visit = [&](uint32_t slot, const std::string& child, const std::string& name) {
        const AnimatableProperty* property = registry.Find(name);
        if (!property) return;
        if (Entity target = TrackTarget(scene, owner, asset, slot, child)) fn(target, *property);
    };
    for (const AnimationTrack& track : asset.tracks) {
        if (track.kind == AnimationTrackKind::Property || track.kind == AnimationTrackKind::Rotation ||
            track.kind == AnimationTrackKind::Discrete) {
            visit(track.slot, track.childPath, track.property);
        }
        if (FacesTravel(track)) visit(track.slot, track.childPath, "Transform.rotation");
        if (track.kind == AnimationTrackKind::Motion) {
            visit(track.slot, track.childPath, "Transform.position");
            visit(track.slot, track.childPath, "Transform.rotation");
        }
    }
    for (const AnimationLayer& layer : asset.layers) {
        std::shared_ptr<const AnimationAsset> hold;
        const AnimationAsset* clip = ClipOf(layer.clip, layer.clipPath, hold);
        if (!clip) continue;
        for (const AnimationTrack& track : clip->tracks) {
            if (LayerAllows(layer, track.property)) visit(layer.slot, track.childPath, track.property);
        }
    }
    for (const AnimationTrack& shots : asset.tracks) {
        if (shots.kind != AnimationTrackKind::Shots) continue;
        for (const AnimationSection& section : shots.sections) {
            std::shared_ptr<const AnimationAsset> hold;
            if (const AnimationAsset* shot = ClipOf(section.clip, section.clipPath, hold)) ForEachBoundProperty(scene, owner, *shot, fn);
        }
    }
    for (const AnimationTrack& clips : asset.tracks) {
        if (clips.kind != AnimationTrackKind::Clips) continue;
        Entity root = TrackTarget(scene, owner, asset, clips.slot, clips.childPath);
        if (!root) continue;
        for (const AnimationSection& section : clips.sections) {
            std::shared_ptr<const AnimationAsset> hold;
            const AnimationAsset* clip = ClipOf(section.clip, section.clipPath, hold);
            if (!clip) continue;
            for (const AnimationTrack& track : clip->tracks) {
                const AnimatableProperty* property = registry.Find(track.property);
                if (property) {
                    if (Entity target = ResolveChild(scene, root, track.childPath)) fn(target, *property);
                }
            }
        }
    }
}

const AnimationSection* ActiveShot(const AnimationAsset& asset, double time, const AnimationAsset*& shot, double& local,
                                   std::shared_ptr<const AnimationAsset>& hold)
{
    shot = nullptr;
    const AnimationSection* playing = nullptr;
    for (const AnimationTrack& track : asset.tracks) {
        if (track.kind != AnimationTrackKind::Shots || track.muted) continue;
        for (const AnimationSection& section : track.sections) {
            if (!section.muted && time >= section.time && time < section.End()) playing = &section;
        }
    }
    if (!playing) return nullptr;
    shot = ClipOf(playing->clip, playing->clipPath, hold);
    if (!shot) return nullptr;
    local = SectionClipTime(*playing, std::max(shot->duration, 1e-3), time);
    return playing;
}

ActiveTitle TitleTemplate(TitleStyle style)
{
    ActiveTitle t;
    t.style = style;
    switch (style) {
    case TitleStyle::Title: t.x = 0.5f; t.y = 0.45f; t.size = 72.0f; break;
    case TitleStyle::Subtitle: t.x = 0.5f; t.y = 0.86f; t.size = 34.0f; break;
    case TitleStyle::Credits: t.x = 0.5f; t.y = 0.5f; t.size = 40.0f; break;
    case TitleStyle::LowerThird: t.x = 0.28f; t.y = 0.78f; t.size = 38.0f; break;
    case TitleStyle::Caption: t.x = 0.5f; t.y = 0.12f; t.size = 28.0f; break;
    }
    return t;
}

void CollectTitles(const AnimationAsset& asset, double time, std::vector<ActiveTitle>& out)
{
    const bool anySolo = std::any_of(asset.tracks.begin(), asset.tracks.end(), [](const AnimationTrack& t) { return t.solo; });
    for (const AnimationTrack& track : asset.tracks) {
        if (track.muted || (anySolo && !track.solo)) continue;
        for (const TitleSection& s : track.titles) {
            const float w = s.muted ? 0.0f : FadeWeight(s.time, s.End(), s.fadeIn, s.fadeOut, time);
            if (w <= 0.0f || s.text.empty()) continue;
            ActiveTitle t = TitleTemplate(s.style);
            t.text = s.text;
            if (s.x >= 0.0f) t.x = s.x;
            if (s.y >= 0.0f) t.y = s.y;
            if (s.size > 0.0f) t.size = s.size;
            t.colour = s.colour;
            t.opacity = w;
            out.push_back(std::move(t));
        }
        for (const AudioSection& s : track.audio) {
            if (s.muted || s.subtitle.empty() || time < s.time || time >= s.End()) continue;
            ActiveTitle t = TitleTemplate(TitleStyle::Subtitle);
            t.text = s.subtitle;
            t.speaker = s.speaker;
            out.push_back(std::move(t));
        }
    }
    const AnimationAsset* shot = nullptr;
    double local = 0.0;
    std::shared_ptr<const AnimationAsset> hold;
    if (ActiveShot(asset, time, shot, local, hold) && shot != &asset) CollectTitles(*shot, local, out);
}

void CollectUpcomingTitles(const AnimationAsset& asset, double time, double window, std::vector<ActiveTitle>& out)
{
    // shortcut: the sequence's own titles only, not those inside shots; warm shots' titles if they stall too.
    for (const AnimationTrack& track : asset.tracks) {
        if (track.muted) continue;
        for (const TitleSection& s : track.titles) {
            if (s.muted || s.text.empty() || s.time <= time || s.time - time > window) continue;
            ActiveTitle t = TitleTemplate(s.style);
            t.text = s.text;
            if (s.size > 0.0f) t.size = s.size;
            t.opacity = 0.0f;
            out.push_back(std::move(t));
        }
    }
}

} // namespace Hephaestus::SequencePlayer

namespace Hephaestus {

void AnimationPreview::Apply(Scene& scene, Entity owner, const AnimationAsset& asset, double time,
                             const SequenceEventHandler& previewEvents)
{
    if ((m_Scene && m_Scene != &scene) || (m_Scene && m_Generation != scene.GetContentGeneration())) {
        // Another scene, or this one reloaded (undo): the saved handles mean nothing now.
        m_Saved.clear();
        m_Rest.clear();
        m_LastTime = -1.0;
    }
    m_Scene = &scene;
    m_Generation = scene.GetContentGeneration();
    SequencePlayer::ForEachBoundProperty(scene, owner, asset, [&](Entity target, const AnimatableProperty& property) {
        if (Touches(target, &property)) return;
        Saved saved;
        saved.target = target;
        saved.property = &property;
        const bool ok = property.kind == AnimValueKind::String ? (property.getText && property.getText(target, saved.text))
                                                               : (property.get && property.get(target, saved.value));
        if (ok) m_Saved.push_back(std::move(saved));
    });
    SequencePlayer::Apply(scene, owner, asset, time, m_Rest, true);
    // The letterbox and titles show in the editor's viewport as they will in the game.
    CinematicState cinematic;
    cinematic.owner = owner;
    cinematic.letterbox = asset.letterbox;
    SequencePlayer::CollectTitles(asset, time, cinematic.titles);
    if (cinematic.letterbox > 0.0f || !cinematic.titles.empty()) {
        scene.GetRegistry().ctx().insert_or_assign(std::move(cinematic));
    } else {
        scene.GetRegistry().ctx().erase<CinematicState>();
    }
    if (previewEvents && m_LastTime >= 0.0 && time > m_LastTime) {
        SequencePlayer::FireRange(scene, owner, asset, m_LastTime, time, previewEvents, FireFilter::PreviewSafe);
    }
    m_LastTime = time;
}

void AnimationPreview::Restore(Scene& scene)
{
    if (m_Scene == &scene) {
        ClearCinematicCamera(scene);
        scene.GetRegistry().ctx().erase<CinematicState>();
    }
    if (&scene == m_Scene && m_Generation == scene.GetContentGeneration()) {
        auto& registry = scene.GetRegistry();
        for (Saved& saved : m_Saved) {
            if (!registry.valid(saved.target)) continue;
            Entity target(saved.target, &scene);
            if (saved.property->kind == AnimValueKind::String) {
                if (saved.property->setText) saved.property->setText(target, saved.text);
            } else if (saved.property->set) {
                saved.property->set(target, saved.value);
            }
        }
    }
    m_Saved.clear();
    m_Rest.clear();
    m_Scene = nullptr;
    m_LastTime = -1.0;
}

void AnimationPreview::Suspend(Scene& scene, bool suspend)
{
    if (&scene != m_Scene || m_Generation != scene.GetContentGeneration()) return;
    auto& registry = scene.GetRegistry();
    for (Saved& saved : m_Saved) {
        if (!registry.valid(saved.target)) continue;
        Entity target(saved.target, &scene);
        const AnimatableProperty& p = *saved.property;
        if (p.kind == AnimValueKind::String) {
            if (!p.getText || !p.setText) continue;
            if (suspend) {
                p.getText(target, saved.previewText);
                p.setText(target, saved.text);
            } else {
                p.setText(target, saved.previewText);
            }
        } else {
            if (!p.get || !p.set) continue;
            if (suspend) {
                p.get(target, saved.previewValue);
                p.set(target, saved.value);
            } else {
                p.set(target, saved.previewValue);
            }
        }
    }
}

void AnimationPreview::Adopt(Entity target, const AnimatableProperty& property)
{
    for (Saved& saved : m_Saved) {
        if (saved.target == static_cast<entt::entity>(target) && saved.property == &property) {
            if (property.kind == AnimValueKind::String) {
                if (property.getText) property.getText(target, saved.text);
            } else if (property.get) {
                property.get(target, saved.value);
            }
        }
    }
}

bool AnimationPreview::Touches(entt::entity target, const AnimatableProperty* property) const
{
    return std::any_of(m_Saved.begin(), m_Saved.end(),
                       [&](const Saved& s) { return s.target == target && s.property == property; });
}

} // namespace Hephaestus
