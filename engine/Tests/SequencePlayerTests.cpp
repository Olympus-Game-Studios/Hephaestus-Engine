#include "Animation/AnimationEvaluator.h"
#include "Animation/AnimationLibrary.h"
#include "Animation/LegacyTimeline.h"
#include "Animation/SequencePlayer.h"
#include "Animation/Timeline.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/PrefabComponentIO.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const std::string& message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

// Prefab component data as JSON text (numbers, strings, arrays and objects are all it holds).
std::string PrefabText(const JsonValue& value) {
    switch (value.type) {
    case JsonValue::Type::Null: return "null";
    case JsonValue::Type::Bool: return value.boolValue ? "true" : "false";
    case JsonValue::Type::Number: return nlohmann::json(value.numberValue).dump();
    case JsonValue::Type::String: return nlohmann::json(value.stringValue).dump();
    case JsonValue::Type::Array: {
        std::string out = "[";
        for (size_t i = 0; i < value.arrayValue.size(); ++i) out += (i ? "," : "") + PrefabText(value.arrayValue[i]);
        return out + "]";
    }
    default: {
        std::string out = "{";
        bool first = true;
        for (const auto& [key, element] : value.objectValue) {
            out += (first ? "" : ",") + nlohmann::json(key).dump() + ":" + PrefabText(element);
            first = false;
        }
        return out + "}";
    }
    }
}

// Rotation matrix of engine Euler degrees, R = Rx Ry Rz, to compare orientations rather than angles.
Mat4 RotationOf(const EulerDegrees& e) {
    const float k = 3.14159265358979f / 180.0f;
    return Mat4::Multiply(Mat4::RotationX(e[0] * k), Mat4::Multiply(Mat4::RotationY(e[1] * k), Mat4::RotationZ(e[2] * k)));
}
bool SameOrientation(const EulerDegrees& a, const EulerDegrees& b, float eps = 1e-3f) {
    const Mat4 ma = RotationOf(a), mb = RotationOf(b);
    for (int i = 0; i < 16; ++i) {
        if (std::fabs(ma.m[i] - mb.m[i]) > eps) return false;
    }
    return true;
}

TimelineKey Key(float time, Vec3 p, Vec3 r, Vec3 s, TimelineEase ease) {
    TimelineKey key;
    key.time = time;
    key.position = p;
    key.rotation = r;
    key.scale = s;
    key.ease = ease;
    return key;
}

AnimationTrack RotationTrack(RotationMode mode, std::initializer_list<std::pair<double, EulerDegrees>> keys,
                             CurveInterpolation interpolation = CurveInterpolation::Cubic) {
    AnimationTrack track;
    track.kind = AnimationTrackKind::Rotation;
    track.property = "Transform.rotation";
    track.rotationMode = mode;
    for (const auto& [time, e] : keys) {
        for (int c = 0; c < 3; ++c) track.curves[c].SetKey(time, e[c], interpolation);
    }
    return track;
}

// Legacy evaluator against the converted sequence on the same scene.
bool GoldenCompare(const std::vector<TimelineKey>& keys, float smoothing, const std::string& label) {
    Scene scene("Golden");
    Entity director = scene.CreateEntity("Director");
    Entity target = scene.CreateEntity("Target");
    auto& timeline = director.AddComponent<TimelineComponent>();
    timeline.duration = keys.back().time + 0.5f;
    TimelineTrack track;
    track.target = "Target";
    track.smoothing = smoothing;
    track.keys = keys;
    timeline.tracks.push_back(track);

    float worst = 0.0f;
    for (int i = -50; i <= static_cast<int>(timeline.duration * 100.0f) + 50; ++i) {
        const float time = i * 0.01f;
        Vec3 p, r, s;
        Timeline::SampleTransform(track, time, p, r, s);
        Timeline::Evaluate(scene, director, timeline, time);
        const auto& t = target.GetComponent<TransformComponent>();
        const float d[9] = {p.x - t.position.x, p.y - t.position.y, p.z - t.position.z, r.x - t.rotation.x, r.y - t.rotation.y,
                            r.z - t.rotation.z, s.x - t.scale.x,     s.y - t.scale.y,     s.z - t.scale.z};
        for (float v : d) worst = std::max(worst, std::fabs(v));
    }
    return Check(worst <= 1e-4f, label + ": converted timeline matches the old evaluator (worst " + std::to_string(worst) + ")");
}

} // namespace

// Existing projects: each scene given on the command line must load, and every Timeline in it must play the same
// through the converted sequence as through the old evaluator.
bool CheckProjectScenes(int argc, char** argv) {
    bool pass = true;
    for (int a = 1; a < argc; ++a) {
        Scene scene("Project");
        std::string error;
        if (!Check(SceneSerializer::Deserialize(scene, argv[a], error), std::string("loads ") + argv[a] + " " + error)) {
            pass = false;
            continue;
        }
        int timelines = 0, tracks = 0;
        for (auto handle : scene.GetEntitiesWith<TimelineComponent>()) {
            Entity owner(handle, &scene);
            TimelineComponent& timeline = owner.GetComponent<TimelineComponent>();
            ++timelines;
            for (const TimelineTrack& track : timeline.tracks) {
                if (track.type != TimelineTrackType::Transform || track.keys.empty() || track.muted) continue;
                Entity target = Timeline::ResolveTarget(scene, owner, track);
                if (!target) continue;
                ++tracks;
                float worst = 0.0f;
                for (float time = -0.1f; time <= timeline.duration + 0.1f; time += 1.0f / 60.0f) {
                    Vec3 p, r, sc;
                    Timeline::SampleTransform(track, time, p, r, sc);
                    Timeline::Evaluate(scene, owner, timeline, time);
                    const auto& t = target.GetComponent<TransformComponent>();
                    const float d[9] = {p.x - t.position.x, p.y - t.position.y, p.z - t.position.z, r.x - t.rotation.x, r.y - t.rotation.y,
                                        r.z - t.rotation.z, sc.x - t.scale.x,   sc.y - t.scale.y,   sc.z - t.scale.z};
                    for (float v : d) worst = std::max(worst, std::fabs(v));
                }
                pass &= Check(worst <= 1e-3f, std::string(argv[a]) + ": track on '" + track.target + "' matches (worst " + std::to_string(worst) + ")");
            }
        }
        std::cout << argv[a] << ": loaded, " << timelines << " timelines, " << tracks << " transform tracks compared\n";
    }
    return pass;
}

int main(int argc, char** argv) {
    if (argc > 1) {
        const bool ok = CheckProjectScenes(argc, argv);
        std::cout << (ok ? "Project scenes passed\n" : "Project scenes FAILED\n");
        return ok ? 0 : 1;
    }
    bool pass = true;

    // --- Golden: every ease, smoothing levels, multi-turn rotations (old Timeline is per-axis Euler, so Spin).
    const std::vector<TimelineKey> keys = {
        Key(0.0f, {0, 0, 0}, {0, 0, 0}, {1, 1, 1}, TimelineEase::Smooth),
        Key(0.7f, {3, 1, -2}, {0.5f, 6.5f, -1}, {2, 1, 1}, TimelineEase::Linear),
        Key(1.3f, {-1, 4, 0.5f}, {1.2f, 12.6f, 0.3f}, {0.5f, 3, 1}, TimelineEase::Step),
        Key(2.0f, {5, 5, 5}, {-0.4f, 3.1f, 2.0f}, {1, 1, 2}, TimelineEase::Smooth),
        Key(3.1f, {2, -3, 1}, {0.0f, -6.0f, 0.0f}, {1, 2, 1}, TimelineEase::Linear),
    };
    for (float smoothing : {0.0f, 25.0f, 50.0f, 75.0f, 100.0f}) {
        pass &= GoldenCompare(keys, smoothing, "smoothing " + std::to_string(static_cast<int>(smoothing)));
    }
    pass &= GoldenCompare({Key(0.5f, {1, 2, 3}, {0, 1, 0}, {1, 1, 1}, TimelineEase::Smooth)}, 0.0f, "one key");
    pass &= GoldenCompare({Key(0.0f, {0, 0, 0}, {0, 0, 0}, {1, 1, 1}, TimelineEase::Smooth),
                           Key(1.0f, {4, 0, 0}, {0, 3.14159f, 0}, {1, 1, 1}, TimelineEase::Smooth)},
                          50.0f, "two smooth keys");

    // The conversion: slots, kinds and fields.
    {
        TimelineComponent legacy;
        legacy.duration = 4.0f;
        TimelineTrack clip;
        clip.type = TimelineTrackType::Animation;
        clip.target = "Crew";
        TimelineKey wave;
        wave.time = 1.0f;
        wave.text = "Wave";
        wave.value = 0.3f;
        clip.keys = {wave};
        TimelineTrack fx;
        fx.type = TimelineTrackType::Effect;
        TimelineKey burst;
        burst.time = 2.0f;
        burst.action = TimelineEffectAction::Burst;
        burst.value = 12.0f;
        fx.keys = {burst};
        fx.muted = true;
        legacy.tracks = {clip, fx};
        const AnimationAsset asset = ConvertLegacyTimeline(legacy);
        pass &= Check(asset.kind == AnimationAssetKind::Sequence && asset.duration == 4.0 && asset.bindings.size() == 2 &&
                          asset.bindings[0].name == "Crew" && asset.bindings[1].self,
                      "legacy targets become slots; an empty target is the owner");
        pass &= Check(asset.tracks.size() == 2 && asset.tracks[0].clips.size() == 1 && asset.tracks[0].clips[0].clip == "Wave" &&
                          Near(asset.tracks[0].clips[0].crossFade, 0.3f) && asset.tracks[1].muted &&
                          asset.tracks[1].effects[0].action == EffectAction::Burst && asset.tracks[1].effects[0].burst == 12,
                      "clip and effect keys keep their fields");
    }

    // --- Rotation.
    {
        const AnimationTrack spin = RotationTrack(RotationMode::Spin, {{0.0, {0, 0, 0}}, {2.0, {0, 720, 0}}}, CurveInterpolation::Linear);
        pass &= Check(Near(SampleRotation(spin, 0.5)[1], 180.0f) && Near(SampleRotation(spin, 1.0)[1], 360.0f),
                      "spin keeps multi-turn values: 720 degrees is two turns");

        const AnimationTrack linear = RotationTrack(RotationMode::Smooth, {{0.0, {0, 0, 0}}, {1.0, {0, 90, 0}}}, CurveInterpolation::Linear);
        pass &= Check(Near(SampleRotation(linear, 0.5)[1], 45.0f, 1e-3f), "smooth linear turns at a constant rate");
        const AnimationTrack eased = RotationTrack(RotationMode::Smooth, {{0.0, {0, 0, 0}}, {1.0, {0, 90, 0}}});
        pass &= Check(Near(SampleRotation(eased, 0.25)[1], 90.0f * 0.15625f, 1e-3f), "smooth cubic eases in and out");

        // 0 to 270 the short way is -90: halfway is -45 (or the same orientation), never 135.
        const AnimationTrack shortWay = RotationTrack(RotationMode::Smooth, {{0.0, {0, 0, 0}}, {1.0, {0, 0, 270}}}, CurveInterpolation::Linear);
        pass &= Check(SameOrientation(SampleRotation(shortWay, 0.5), {0, 0, -45}), "smooth takes the shortest turn");
        const AnimationTrack longWay = RotationTrack(RotationMode::Spin, {{0.0, {0, 0, 0}}, {1.0, {0, 0, 270}}}, CurveInterpolation::Linear);
        pass &= Check(Near(SampleRotation(longWay, 0.5)[2], 135.0f), "spin turns the way the angles were typed");

        // A banking turn: smooth passes through the keys, and both orientation and angles move without jumps.
        const AnimationTrack bank = RotationTrack(RotationMode::Smooth,
                                                  {{0.0, {0, 0, 0}}, {1.0, {0, 80, 35}}, {2.0, {0, 180, 0}}, {3.0, {20, 270, -30}}});
        bool throughKeys = SameOrientation(SampleRotation(bank, 1.0), {0, 80, 35}) &&
                           SameOrientation(SampleRotation(bank, 2.0), {0, 180, 0});
        // Euler angles legitimately swing fast where a turn passes Y = 90, so check the orientation is smooth and
        // that no angle wraps by a full turn.
        bool continuous = true;
        EulerDegrees previous = SampleRotation(bank, 0.0);
        Mat4 previousMatrix = RotationOf(previous);
        for (int i = 1; i <= 300; ++i) {
            const EulerDegrees e = SampleRotation(bank, i * 0.01);
            const Mat4 m = RotationOf(e);
            for (int c = 0; c < 3; ++c) continuous &= std::fabs(e[c] - previous[c]) < 180.0f;
            for (int k = 0; k < 16; ++k) continuous &= std::fabs(m.m[k] - previousMatrix.m[k]) < 0.05f;
            previous = e;
            previousMatrix = m;
        }
        pass &= Check(throughKeys, "a smooth banking turn passes through its key orientations");
        pass &= Check(continuous, "a smooth banking turn has no flips or angle wraps");
        pass &= Check(Near(SampleRotation(bank, 3.0)[1], 270.0f), "smooth ends on the keyed angles");

        // Through a key at gimbal lock (Y = 90) the Euler angles must trade X for Z, but the orientation stays smooth.
        const AnimationTrack gimbalTurn = RotationTrack(RotationMode::Smooth, {{0.0, {0, 0, 0}}, {1.0, {0, 90, 35}}, {2.0, {0, 180, 0}}});
        float largestStep = 0.0f;
        Mat4 last = RotationOf(SampleRotation(gimbalTurn, 0.0));
        for (int i = 1; i <= 200; ++i) {
            const Mat4 m = RotationOf(SampleRotation(gimbalTurn, i * 0.01));
            for (int k = 0; k < 16; ++k) largestStep = std::max(largestStep, std::fabs(m.m[k] - last.m[k]));
            last = m;
        }
        pass &= Check(largestStep < 0.05f, "a smooth turn through gimbal lock has no orientation jumps");

        // Unwinding keys.
        const EulerDegrees unwound = NearestEquivalentEuler({0, 0, 350}, {0, 0, 0});
        pass &= Check(Near(unwound[2], -10.0f, 1e-3f), "a gizmo key of 350 after 0 unwinds to -10");
        const EulerDegrees turned = NearestEquivalentEuler({10, 20, 30}, {370, 380, 390});
        pass &= Check(Near(turned[0], 370, 1e-3f) && Near(turned[1], 380, 1e-3f) && Near(turned[2], 390, 1e-3f),
                      "unwinding keeps full turns of the previous key");
        const EulerDegrees gimbal = NearestEquivalentEuler({30, 90, 10}, {30, 90, 10});
        pass &= Check(SameOrientation(gimbal, {30, 90, 10}), "unwinding at gimbal lock keeps the orientation");
    }

    // --- Player on a scene: bindings, properties, discrete keys, layers, firing.
    {
        Scene scene("Player");
        Entity owner = scene.CreateEntity("Director");
        Entity ship = scene.CreateEntity("Voyager");
        Entity nacelle = scene.CreateEntity("Nacelle");
        scene.SetParent(nacelle, ship);
        Entity lamp = scene.CreateEntity("Lamp");
        auto& light = lamp.AddComponent<LightComponent>();
        light.intensity = 1.0f;
        light.enabled = true;
        lamp.AddComponent<StableIdComponent>().id = 0xABCDEF0123456789ull;

        AnimationAsset seq;
        seq.kind = AnimationAssetKind::Sequence;
        seq.duration = 4.0;
        seq.bindings.push_back({"Voyager", 0, "Voyager", false});
        seq.bindings.push_back({"Lamp", 0xABCDEF0123456789ull, "", false});

        AnimationTrack move;
        move.property = "Transform.position";
        move.childPath = "Nacelle";
        move.curves[0].SetKey(0.0, 0.0f, CurveInterpolation::Linear);
        move.curves[0].SetKey(2.0, 4.0f, CurveInterpolation::Linear);
        seq.tracks.push_back(move);

        AnimationTrack glow;
        glow.slot = 1;
        glow.property = "Light.intensity";
        glow.curves[0].SetKey(0.0, 2.0f, CurveInterpolation::Linear);
        glow.curves[0].SetKey(2.0, 6.0f, CurveInterpolation::Linear);
        seq.tracks.push_back(glow);

        AnimationTrack toggle;
        toggle.kind = AnimationTrackKind::Discrete;
        toggle.slot = 1;
        toggle.property = "Light.enabled";
        toggle.discrete = {{1.0, 0.0f, ""}, {3.0, 1.0f, ""}};
        seq.tracks.push_back(toggle);

        // An additive bob on the ship (no base track: blends from its rest height) and an override at half weight.
        auto bob = std::make_shared<AnimationAsset>();
        AnimationTrack bobTrack;
        bobTrack.property = "Transform.position";
        bobTrack.curves[1].SetKey(0.0, 10.0f, CurveInterpolation::Linear);
        bobTrack.curves[1].SetKey(1.0, 11.0f, CurveInterpolation::Linear);
        bob->tracks.push_back(bobTrack);
        AnimationLayer additive;
        additive.clip = bob;
        additive.blend = LayerBlend::Additive;
        seq.layers.push_back(additive);

        auto dim = std::make_shared<AnimationAsset>();
        AnimationTrack dimTrack;
        dimTrack.property = "Light.intensity";
        dimTrack.curves[0].SetKey(0.0, 0.0f);
        dim->tracks.push_back(dimTrack);
        AnimationLayer over;
        over.clip = dim;
        over.slot = 1;
        over.weight.SetKey(0.0, 0.5f);
        seq.layers.push_back(over);

        ship.GetComponent<TransformComponent>().position.y = 3.0f;
        std::vector<SequenceRestValue> rest;
        SequencePlayer::Apply(scene, owner, seq, 1.0, rest, true);
        pass &= Check(Near(nacelle.GetComponent<TransformComponent>().position.x, 2.0f), "a child path drives the slot's child");
        pass &= Check(Near(light.intensity, 2.0f), "an override layer at half weight blends halfway (4 to 0 is 2)");
        pass &= Check(!light.enabled, "a discrete key switches the light off");
        pass &= Check(Near(ship.GetComponent<TransformComponent>().position.y, 4.0f), "an additive layer adds its change to the rest value");
        SequencePlayer::Apply(scene, owner, seq, 1.0, rest, true);
        pass &= Check(Near(ship.GetComponent<TransformComponent>().position.y, 4.0f), "additive layers do not compound across frames");
        SequencePlayer::Apply(scene, owner, seq, 3.5, rest, true);
        pass &= Check(light.enabled && Near(light.intensity, 3.0f), "later keys apply");

        // Bindings survive a rename (stable id) and resolve a hierarchy path.
        lamp.GetComponent<TagComponent>().tag = "Renamed lamp";
        pass &= Check(SequencePlayer::ResolveSlot(scene, owner, seq, 1) == lamp, "a stable id binds after a rename");
        pass &= Check(SequencePlayer::ResolveSlot(scene, owner, seq, 0) == ship, "a path binds a root entity");
        pass &= Check(SequencePlayer::ResolveChild(scene, ship, "Nacelle") == nacelle && !SequencePlayer::ResolveChild(scene, ship, "Missing"),
                      "child paths resolve, and a missing child is null");
        AnimationAsset clip;
        pass &= Check(SequencePlayer::ResolveSlot(scene, ship, clip, 0) == ship, "a clip's slot is the object it plays on");

        // Firing: play fires events and effects crossed; preview fires only preview-safe events.
        AnimationTrack cues;
        cues.kind = AnimationTrackKind::Event;
        cues.events = {{0.0, "Start", false}, {1.0, "Flash", true}};
        seq.tracks.push_back(cues);
        std::vector<std::string> fired;
        auto onEvent = [&](Entity, const std::string& f) { fired.push_back(f); };
        SequencePlayer::FireRange(scene, owner, seq, -1e-4, 1.0, onEvent);
        pass &= Check(fired.size() == 2 && fired[0] == "Start" && fired[1] == "Flash", "play fires keys at 0 and those crossed");
        fired.clear();
        SequencePlayer::FireRange(scene, owner, seq, -1e-4, 2.0, onEvent, FireFilter::PreviewSafe);
        pass &= Check(fired.size() == 1 && fired[0] == "Flash", "scrubbing fires only preview-safe events");

        // Stable ids: saved and loaded, not copied by duplicates, and repaired when a file repeats one.
        const uint64_t shipId = scene.EnsureStableId(ship);
        pass &= Check(shipId != 0 && scene.EnsureStableId(ship) == shipId, "an entity keeps the stable id it was given");
        std::vector<Entity> copies = scene.DuplicateEntities({static_cast<entt::entity>(lamp)});
        pass &= Check(copies.size() == 1 && (!copies[0].HasComponent<StableIdComponent>() ||
                                             copies[0].GetComponent<StableIdComponent>().id != 0xABCDEF0123456789ull),
                      "a duplicate does not take the original's stable id");
        const std::string saved = SceneSerializer(scene).SerializeToString();
        Scene loaded("Loaded");
        pass &= Check(SceneSerializer::DeserializeFromString(loaded, saved), "a scene with stable ids loads");
        Entity loadedLamp = loaded.FindEntityByName("Renamed lamp");
        pass &= Check(loadedLamp && loadedLamp.HasComponent<StableIdComponent>() &&
                          loadedLamp.GetComponent<StableIdComponent>().id == 0xABCDEF0123456789ull,
                      "a 64-bit stable id survives saving");
        pass &= Check(SequencePlayer::ResolveSlot(loaded, Entity{}, seq, 1) == loadedLamp, "a sequence binds by stable id after loading");

        lamp.GetComponent<TagComponent>().tag = "Lamp";
        Entity twin = scene.CreateEntity("Twin");
        twin.AddComponent<StableIdComponent>().id = 0xABCDEF0123456789ull;
        Scene repaired("Repaired");
        pass &= Check(SceneSerializer::DeserializeFromString(repaired, SceneSerializer(scene).SerializeToString()), "a scene repeating an id loads");
        uint64_t lampId = 0, twinId = 0;
        if (Entity e = repaired.FindEntityByName("Lamp")) lampId = e.GetComponent<StableIdComponent>().id;
        if (Entity e = repaired.FindEntityByName("Twin")) twinId = e.GetComponent<StableIdComponent>().id;
        pass &= Check(lampId != 0 && twinId != 0 && lampId != twinId &&
                          (lampId == 0xABCDEF0123456789ull || twinId == 0xABCDEF0123456789ull),
                      "a repeated stable id is repaired on load and one entity keeps it");
    }

    // --- A timeline's own sequence: light colour, camera focal length and material emissive, saved and played.
    {
        Scene scene("Cinematic");
        Entity director = scene.CreateEntity("Director");
        Entity lamp = scene.CreateEntity("Lamp");
        lamp.AddComponent<LightComponent>().color = Vec3(1, 1, 1);
        Entity camera = scene.CreateEntity("Shot camera");
        camera.AddComponent<CameraComponent>().physical = true;
        Entity panel = scene.CreateEntity("Panel");
        panel.AddComponent<MaterialComponent>().emissive = Vec3(0, 0, 0);

        auto& timeline = director.AddComponent<TimelineComponent>();
        timeline.duration = 2.0f;
        timeline.playOnStart = true;
        AnimationAsset& seq = timeline.sequence;
        seq.bindings.push_back({"Lamp", scene.EnsureStableId(lamp), "", false});
        seq.bindings.push_back({"Shot camera", 0, "Shot camera", false});
        seq.bindings.push_back({"Panel", 0, "", false});
        auto keyed = [](uint32_t slot, const char* property, int channels, float from, float to) {
            AnimationTrack track;
            track.slot = slot;
            track.property = property;
            for (int c = 0; c < channels; ++c) {
                track.curves[c].SetKey(0.0, from, CurveInterpolation::Linear);
                track.curves[c].SetKey(2.0, to, CurveInterpolation::Linear);
            }
            return track;
        };
        seq.tracks.push_back(keyed(0, "Light.color", 3, 1.0f, 0.0f));
        seq.tracks.push_back(keyed(1, "Camera.focalLengthMm", 1, 24.0f, 85.0f));
        seq.tracks.push_back(keyed(2, "Material.emissive", 3, 0.0f, 4.0f));

        Scene loaded("Loaded cinematic");
        pass &= Check(SceneSerializer::DeserializeFromString(loaded, SceneSerializer(scene).SerializeToString()),
                      "a scene whose timeline has its own sequence loads");
        Entity loadedDirector = loaded.FindEntityByName("Director");
        const bool kept = loadedDirector && loadedDirector.HasComponent<TimelineComponent>() &&
                          loadedDirector.GetComponent<TimelineComponent>().sequence.tracks.size() == 3 &&
                          loadedDirector.GetComponent<TimelineComponent>().sequence.bindings[0].stableId == seq.bindings[0].stableId;
        pass &= Check(kept, "the timeline's sequence survives saving");
        Timeline::Tick(loaded, 1.0f, {});
        const Vec3 colour = loaded.FindEntityByName("Lamp").GetComponent<LightComponent>().color;
        const auto& lens = loaded.FindEntityByName("Shot camera").GetComponent<CameraComponent>();
        const Vec3 glow = loaded.FindEntityByName("Panel").GetComponent<MaterialComponent>().emissive;
        pass &= Check(Near(colour.x, 0.5f) && Near(colour.z, 0.5f), "playing keys the light colour");
        pass &= Check(Near(lens.focalLengthMm, 54.5f) && Near(lens.EffectiveFov(), 2.0f * std::atan(24.0f / (2.0f * 54.5f)) * 57.29578f, 1e-3f),
                      "playing keys the camera's focal length, which sets its field of view");
        pass &= Check(Near(glow.y, 2.0f), "playing keys the material's emissive colour");
    }

    // --- External assets: a shared clip on several objects, a sequence with a scene override, reloads, bad bindings.
    {
        namespace fs = std::filesystem;
        const fs::path project = fs::temp_directory_path() / "heph_sequence_assets_test";
        std::error_code ec;
        fs::remove_all(project, ec);
        AnimationLibrary::SetProjectRoot(project);

        AnimationAsset bob;
        bob.kind = AnimationAssetKind::Clip;
        AnimationTrack rise;
        rise.property = "Transform.position";
        rise.curves[1].SetKey(0.0, 0.0f, CurveInterpolation::Linear);
        rise.curves[1].SetKey(2.0, 2.0f, CurveInterpolation::Linear);
        bob.tracks.push_back(rise);
        std::string error;
        pass &= Check(AnimationLibrary::Save("assets/anim/Bob.heanim", bob, error) && fs::exists(project / "assets/anim/Bob.heanim"),
                      "a clip saves by its portable path");

        Scene scene("Shared");
        Entity a = scene.CreateEntity("BuoyA");
        Entity b = scene.CreateEntity("BuoyB");
        for (Entity e : {a, b}) {
            auto& t = e.AddComponent<TimelineComponent>();
            t.duration = 0.5f; // the asset is longer; the timeline plays all of it
            t.playOnStart = true;
            t.animationPath = "assets/anim/Bob.heanim";
        }
        b.GetComponent<TimelineComponent>().speed = 0.5f;
        Timeline::Tick(scene, 1.0f, {});
        pass &= Check(Near(a.GetComponent<TransformComponent>().position.y, 1.0f) && Near(b.GetComponent<TransformComponent>().position.y, 0.5f),
                      "one clip file plays on two objects, each at its own time");
        Timeline::Tick(scene, 0.9f, {});
        pass &= Check(a.GetComponent<TimelineComponent>().playing, "a timeline plays to the end of a longer asset");

        Entity copy = scene.DuplicateEntities({static_cast<entt::entity>(a)}).front();
        pass &= Check(copy.HasComponent<TimelineComponent>() && copy.GetComponent<TimelineComponent>().animationPath == "assets/anim/Bob.heanim",
                      "a duplicate keeps the clip reference");

        // A sequence with a slot the scene overrides, and one that binds to nothing.
        AnimationAsset seq;
        seq.kind = AnimationAssetKind::Sequence;
        seq.bindings.push_back({"Hero", 0, "", false});
        seq.bindings.push_back({"Ghost", 0, "NoSuch/Thing", false});
        for (uint32_t slot : {0u, 1u}) {
            AnimationTrack move = rise;
            move.slot = slot;
            seq.tracks.push_back(move);
        }
        pass &= Check(AnimationLibrary::Save("assets/anim/Cut.hesequence", seq, error), "a sequence saves");
        Entity director = scene.CreateEntity("Director");
        Entity stunt = scene.CreateEntity("Stunt double");
        auto& cut = director.AddComponent<TimelineComponent>();
        cut.animationPath = "assets/anim/Cut.hesequence";
        cut.bindingOverrides.push_back({"Hero", scene.EnsureStableId(stunt), "", false});
        cut.duration = 2.0f;
        Timeline::Play(cut, 0.0f);
        Timeline::Tick(scene, 1.0f, {});
        pass &= Check(Near(stunt.GetComponent<TransformComponent>().position.y, 1.0f), "a scene override binds the sequence's slot to its own entity");

        Scene loaded("Reloaded");
        pass &= Check(SceneSerializer::DeserializeFromString(loaded, SceneSerializer(scene).SerializeToString()), "a scene referencing animation files loads");
        Entity loadedDirector = loaded.FindEntityByName("Director");
        pass &= Check(loadedDirector && loadedDirector.GetComponent<TimelineComponent>().animationPath == "assets/anim/Cut.hesequence" &&
                          loadedDirector.GetComponent<TimelineComponent>().bindingOverrides.size() == 1,
                      "the asset reference and the scene's binding overrides survive saving");

        // Editing the file is picked up the next time playback starts.
        seq.tracks[0].curves[1].keys[1].value = 10.0f;
        pass &= Check(AnimationLibrary::Save("assets/anim/Cut.hesequence", seq, error), "a changed sequence saves");
        Timeline::Play(cut, 0.0f);
        Timeline::Tick(scene, 1.0f, {});
        pass &= Check(Near(stunt.GetComponent<TransformComponent>().position.y, 5.0f), "playback picks up the changed file");

        // A missing file plays nothing and does not fail.
        cut.animationPath = "assets/anim/Missing.hesequence";
        Timeline::Play(cut, 0.0f);
        Timeline::Tick(scene, 1.0f, {});
        pass &= Check(Near(stunt.GetComponent<TransformComponent>().position.y, 5.0f), "a missing animation file is skipped");
        AnimationLibrary::SetProjectRoot({});
        fs::remove_all(project, ec);
    }

    // --- Every built-in animatable property is a field of its component's saved data, so animation, the Inspector
    // and automation name the same thing.
    {
        Scene scene("Registry");
        Entity everything = scene.CreateEntity("Everything");
        everything.AddComponent<CameraComponent>().physical = true; // physical lens fields are saved only when on
        everything.AddComponent<LightComponent>();
        everything.AddComponent<MaterialComponent>();
        everything.AddComponent<ParticleEmitterComponent>();
        everything.AddComponent<AudioSourceComponent>();
        everything.AddComponent<EnvironmentComponent>();
        const nlohmann::json saved = nlohmann::json::parse(SceneSerializer(scene).SerializeToString());
        nlohmann::json components;
        for (const auto& entity : saved["entities"]) {
            if (entity.value("name", std::string()) == "Everything") components = entity["components"];
        }
        for (const AnimatableProperty* property : AnimatablePropertyRegistry::Instance().All()) {
            // Prefab and override data (what the Inspector and automation edit) where the component has it; the scene
            // file for Transform and Environment, which prefab data does not hold.
            nlohmann::json prefabData;
            PrefabComponentEntry entry;
            if (PrefabComponentIO::CaptureComponent(everything, property->component, entry)) {
                prefabData = nlohmann::json::parse(PrefabText(entry.data));
            }
            const nlohmann::json* field = !prefabData.is_null()                     ? &prefabData
                                          : components.contains(property->component) ? &components[property->component]
                                                                                     : nullptr;
            for (size_t start = 0; field && start <= property->path.size();) {
                const size_t dot = property->path.find('.', start);
                const std::string key = property->path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
                field = field->is_object() && field->contains(key) ? &(*field)[key] : nullptr;
                if (dot == std::string::npos) break;
                start = dot + 1;
            }
            pass &= Check(field != nullptr, property->component + "." + property->path + " is a saved field of its component");
            AnimValue value{};
            pass &= Check(property->get(everything, value) && property->set(everything, value),
                          property->component + "." + property->path + " reads and writes");
        }
    }

    std::cout << (pass ? "SequencePlayerTests passed\n" : "SequencePlayerTests FAILED\n");
    return pass ? 0 : 1;
}
