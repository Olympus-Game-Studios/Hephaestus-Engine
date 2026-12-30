#include "Animation/AnimationEditing.h"
#include "Animation/AnimationEvaluator.h"
#include "Animation/SequencePlayer.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <string>
#include <utility>

using namespace Hephaestus;
using namespace Hephaestus::AnimationEdit;

namespace {

// The speed limits are the Release build's. Unoptimised code with checked iterators is 7 to 30 times slower than Release,
// so Debug only guards against runaway work.
#ifdef NDEBUG
constexpr double kLimitScale = 1.0;
#else
constexpr double kLimitScale = 2.5;
#endif
constexpr double kGrowthLimit = 12.0; // for 4 times the work: linear is about 4, quadratic 16

bool Check(bool condition, const std::string& message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool CheckBudget(double measuredMs, double budgetMs, const std::string& message) {
    if (!HEPHAESTUS_TIMING_BUDGETS) {
        std::cout << "[timing not enforced in an unoptimised build] " << message << " (" << measuredMs << " ms)\n";
        return true;
    }
    return Check(measuredMs < budgetMs, message + " (" + std::to_string(measuredMs) + " ms)");
}

bool Near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

} // namespace

int main() {
    bool pass = true;
    std::string error;

    Scene scene("Editing");
    Entity owner = scene.CreateEntity("Director");
    Entity ship = scene.CreateEntity("Ship");
    Entity lamp = scene.CreateEntity("Lamp");
    auto& light = lamp.AddComponent<LightComponent>();
    light.intensity = 2.0f;
    light.color = Vec3(1, 1, 1);
    light.enabled = true;

    AnimationAsset seq;
    seq.kind = AnimationAssetKind::Sequence;
    const uint32_t shipSlot = BindEntity(seq, scene, ship, owner);
    const uint32_t lampSlot = BindEntity(seq, scene, lamp, owner);
    pass &= Check(shipSlot == 0 && lampSlot == 1 && BindEntity(seq, scene, ship, owner) == 0 && ship.HasComponent<StableIdComponent>(),
                  "binding an entity gives it a stable id and reuses its slot");
    pass &= Check(BindEntity(seq, scene, owner, owner) == 2 && seq.bindings[2].self, "binding the owner makes a self slot");

    // Keying from the entity's current value, as the Inspector's diamond does.
    const AnimatableProperty* intensity = AnimatablePropertyRegistry::Instance().Find("Light.intensity");
    const auto first = KeyCurrentValue(seq, lampSlot, {}, lamp, *intensity, 0.0, error);
    light.intensity = 6.0f;
    const auto second = KeyCurrentValue(seq, lampSlot, {}, lamp, *intensity, 2.0, error);
    pass &= Check(first && second && first->track == second->track && seq.tracks[first->track].curves[0].keys.size() == 2,
                  "keying a property twice adds keys to one track");
    const uint32_t glow = first->track;
    pass &= Check(HasKeyAt(seq.tracks[glow], 2.0) && !HasKeyAt(seq.tracks[glow], 1.0), "HasKeyAt finds keys at the playhead");
    pass &= Check(!KeyProperty(seq, 9, {}, "Light.intensity", 0.0, {}, {}, CurveInterpolation::Cubic, error), "a key on a missing slot fails");

    // Automatic clamped tangents never overshoot; a hand-set tangent may, on purpose.
    KeyProperty(seq, lampSlot, {}, "Light.intensity", 4.0, {6.0f}, {}, CurveInterpolation::Cubic, error);
    float highest = 0.0f;
    for (int i = 0; i <= 400; ++i) highest = std::max(highest, seq.tracks[glow].curves[0].Evaluate(i * 0.01));
    pass &= Check(Near(highest, 6.0f), "automatic tangents hold a plateau without overshooting");
    SetTangents(seq, {glow, 0, 1}, 8.0f, 8.0f, std::nullopt, std::nullopt);
    highest = 0.0f;
    for (int i = 0; i <= 400; ++i) highest = std::max(highest, seq.tracks[glow].curves[0].Evaluate(i * 0.01));
    pass &= Check(highest > 6.2f && seq.tracks[glow].curves[0].keys[1].tangentMode == TangentMode::User,
                  "a dragged tangent becomes a user tangent and can overshoot");
    SetTangentMode(seq, {{glow, 0, 1}}, TangentMode::AutoClamped);
    pass &= Check(seq.tracks[glow].curves[0].keys[1].outSlope == 0.0f, "back to clamped flattens the plateau key again");
    SetTangentMode(seq, {{glow, 0, 1}}, TangentMode::Broken);
    SetTangents(seq, {glow, 0, 1}, 2.0f, -3.0f, std::nullopt, 0.6f);
    const CurveKey& broken = seq.tracks[glow].curves[0].keys[1];
    pass &= Check(broken.inSlope == 2.0f && broken.outSlope == -3.0f && broken.weighted && Near(broken.outWeight, 0.6f),
                  "broken tangents keep separate sides and weights");

    // Moving, retiming, deleting.
    auto moved = MoveKeys(seq, {{glow, 0, 0}}, 0.5, 1.0f);
    pass &= Check(moved.size() == 1 && Near(static_cast<float>(seq.tracks[glow].curves[0].keys[moved[0].index].time), 0.5f) &&
                      Near(seq.tracks[glow].curves[0].keys[moved[0].index].value, 3.0f),
                  "moving a key changes its time and value");
    moved = MoveKeys(seq, moved, 1.5, 0.0f); // lands on the key at 2.0, replacing it
    pass &= Check(seq.tracks[glow].curves[0].keys.size() == 2 && Near(seq.tracks[glow].curves[0].keys[0].value, 3.0f),
                  "a key moved onto another replaces it");
    auto scaled = ScaleKeys(seq, {{glow, 0, 0}, {glow, 0, 1}}, 0.0, 2.0);
    pass &= Check(scaled.size() == 2 && Near(static_cast<float>(seq.tracks[glow].curves[0].keys[1].time), 8.0f), "retiming scales key times");

    // Copy and paste, onto the same track and onto another.
    Clipboard clip = CopyKeys(seq, scaled);
    auto pasted = PasteKeys(seq, clip, 10.0);
    pass &= Check(pasted.size() == 2 && Near(static_cast<float>(seq.tracks[glow].curves[0].keys.back().time), 14.0f), "pasting copies keys at the playhead");
    const auto range = KeyProperty(seq, lampSlot, {}, "Light.range", 0.0, {5.0f}, {}, CurveInterpolation::Linear, error);
    pasted = PasteKeys(seq, clip, 1.0, range->track);
    pass &= Check(pasted.size() == 2 && seq.tracks[range->track].curves[0].keys.size() == 3, "pasting onto another track");
    DeleteKeys(seq, pasted);
    pass &= Check(seq.tracks[range->track].curves[0].keys.size() == 1, "deleting keys");

    // Discrete and event lanes move and copy too.
    KeyProperty(seq, lampSlot, {}, "Light.enabled", 1.0, {0.0f}, {}, CurveInterpolation::Constant, error);
    const uint32_t enabled = FindOrAddTrack(seq, AnimationTrackKind::Discrete, lampSlot, {}, "Light.enabled");
    pass &= Check(Lanes(seq.tracks[enabled]) == std::vector<int>{kEventLane} && seq.tracks[enabled].discrete.size() == 1,
                  "bool properties get step keys on one lane");
    MoveKeys(seq, {{enabled, kEventLane, 0}}, 2.0, 0.0f);
    pass &= Check(Near(static_cast<float>(seq.tracks[enabled].discrete[0].time), 3.0f), "discrete keys move");

    // Smooth rotation keys unwind; Spin keeps whole turns.
    KeyProperty(seq, shipSlot, {}, "Transform.rotation", 0.0, {0, 0, 0}, {}, CurveInterpolation::Cubic, error);
    const auto turned = KeyProperty(seq, shipSlot, {}, "Transform.rotation", 1.0, {0, 350, 0}, {}, CurveInterpolation::Cubic, error);
    pass &= Check(turned && Near(turned->value[1], -10.0f, 1e-2f), "a smooth rotation key unwinds to the nearest turn");

    // Ripple, trim, duplicate.
    {
        AnimationAsset r;
        r.kind = AnimationAssetKind::Sequence;
        r.duration = 4.0;
        const uint32_t slot = BindEntity(r, scene, ship, owner);
        for (double t : {0.0, 1.0, 2.0, 3.0}) KeyProperty(r, slot, {}, "Transform.scale", t, {static_cast<float>(t + 1), 1, 1, 0}, {}, CurveInterpolation::Linear, error);
        r.markers.push_back({2.0, "Cut"});
        InsertTime(r, 1.5, 1.0);
        pass &= Check(Near(static_cast<float>(r.tracks[0].curves[0].keys[2].time), 3.0f) && Near(static_cast<float>(r.markers[0].time), 3.0f),
                      "inserting time pushes later keys and markers");
        RemoveTime(r, 1.5, 2.5);
        pass &= Check(Near(static_cast<float>(r.tracks[0].curves[0].keys[2].time), 2.0f) && r.tracks[0].curves[0].keys.size() == 4,
                      "removing time pulls them back");
        const float midway = r.tracks[0].curves[0].Evaluate(0.5);
        TrimTracks(r, {0}, 0.5, 2.5);
        pass &= Check(Near(static_cast<float>(r.tracks[0].curves[0].StartTime()), 0.5f) && Near(r.tracks[0].curves[0].Evaluate(0.5), midway) &&
                          Near(static_cast<float>(r.tracks[0].curves[0].EndTime()), 2.5f),
                      "trimming keys the cut points and drops keys outside");
        const auto copies = DuplicateKeys(r, {{0, 0, 0}, {0, 0, 1}}, 1.0 / 30.0);
        pass &= Check(copies.size() == 2 && Near(static_cast<float>(r.tracks[0].curves[0].keys[copies[0].index].time), 1.0f + 1.0f / 30.0f, 1e-3f),
                      "duplicating keys places the copy a frame after the selection");
        AnimationAsset back;
        std::string readError;
        pass &= Check(ReadAnimationAsset(WriteAnimationAsset(r), back, readError) && back.markers.size() == 1 && back.markers[0].name == "Cut",
                      "markers save");
    }

    // Clip sections: arrange, trim, retime, repeat, split, blend, and make clips from tracks.
    {
        Scene stage("Sections");
        Entity director = stage.CreateEntity("Director");
        Entity buoy = stage.CreateEntity("Buoy");
        auto rise = std::make_shared<AnimationAsset>();
        rise->kind = AnimationAssetKind::Clip;
        AnimationTrack up;
        up.property = "Transform.position";
        up.curves[1].SetKey(0.0, 0.0f, CurveInterpolation::Linear);
        up.curves[1].SetKey(2.0, 2.0f, CurveInterpolation::Linear);
        AnimationTrack ping;
        ping.kind = AnimationTrackKind::Event;
        ping.events.push_back({0.5, "Ping", false});
        rise->tracks = {up, ping};

        AnimationAsset seq;
        seq.kind = AnimationAssetKind::Sequence;
        const uint32_t slot = BindEntity(seq, stage, buoy, director);
        AnimationSection section;
        section.time = 1.0;
        section.clip = rise;
        const auto [clipsTrack, first] = AddSection(seq, slot, section);
        pass &= Check(Near(static_cast<float>(seq.tracks[clipsTrack].sections[first].length), 2.0f), "a section plays its whole clip by default");
        std::vector<SequenceRestValue> rest;
        auto y = [&](double t) {
            SequencePlayer::Apply(stage, director, seq, t, rest, false);
            return buoy.GetComponent<TransformComponent>().position.y;
        };
        pass &= Check(Near(y(2.0), 1.0f), "a section plays its clip from where it starts in the sequence");
        AnimationSection& s = seq.tracks[clipsTrack].sections[first];
        s.clipIn = 1.0;
        pass &= Check(Near(y(1.0), 1.0f), "trimming the start plays the clip from later on");
        s.clipIn = 0.0;
        s.speed = 2.0;
        pass &= Check(Near(y(1.5), 1.0f), "retiming plays it faster");
        s.speed = 1.0;
        s.repeat = true;
        s.length = 6.0;
        pass &= Check(Near(y(3.5), 0.5f), "a repeating section loops its clip to fill its length");
        std::vector<float> before;
        for (double t : {1.2, 2.9, 3.4, 5.6, 6.8}) before.push_back(y(t));
        pass &= Check(SplitSection(seq, clipsTrack, first, 3.4) && seq.tracks[clipsTrack].sections.size() == 2, "a section splits in two");
        bool same = true;
        size_t i = 0;
        for (double t : {1.2, 2.9, 3.4, 5.6, 6.8}) same &= Near(y(t), before[i++]);
        pass &= Check(same, "splitting a repeating section changes nothing it plays");
        pass &= Check(!SplitSection(seq, clipsTrack, 0, 50.0), "a split outside the section is refused");

        // Events inside a clip fire when a section passes them: twice for two loops.
        std::vector<std::string> fired;
        SequencePlayer::FireRange(stage, director, seq, 0.0, 5.2, [&](Entity, const std::string& f) { fired.push_back(f); });
        pass &= Check(fired.size() == 2, "a section fires its clip's events each time it passes them (" + std::to_string(fired.size()) + ")");

        // Cross-fade: a second section blending in over the first moves smoothly from one to the other.
        auto hold = [](float value) {
            auto c = std::make_shared<AnimationAsset>();
            c->kind = AnimationAssetKind::Clip;
            AnimationTrack t;
            t.property = "Transform.position";
            t.curves[1].SetKey(0.0, value, CurveInterpolation::Constant);
            t.curves[1].SetKey(4.0, value, CurveInterpolation::Constant);
            c->tracks.push_back(t);
            return c;
        };
        AnimationAsset fade;
        fade.kind = AnimationAssetKind::Sequence;
        const uint32_t fs = BindEntity(fade, stage, buoy, director);
        AnimationSection a, b;
        a.clip = hold(10.0f);
        a.length = 4.0;
        b.clip = hold(20.0f);
        b.time = 2.0;
        b.length = 4.0;
        b.blendIn = 2.0;
        AddSection(fade, fs, a);
        AddSection(fade, fs, b);
        auto fy = [&](double t) {
            SequencePlayer::Apply(stage, director, fade, t, rest, false);
            return buoy.GetComponent<TransformComponent>().position.y;
        };
        pass &= Check(Near(fy(1.0), 10.0f) && Near(fy(3.0), 15.0f) && Near(fy(4.5), 20.0f), "overlapping sections cross-fade");
        fade.tracks[0].sections[1].blend = LayerBlend::Additive;
        pass &= Check(Near(fy(3.9), 10.0f + 0.95f * 0.0f, 1e-3f), "an additive section adds its clip's change (none for a held value)");

        // Making a clip from tracks keeps the motion and makes it reusable.
        AnimationAsset keyed;
        keyed.kind = AnimationAssetKind::Sequence;
        const uint32_t ks = BindEntity(keyed, stage, buoy, director);
        KeyProperty(keyed, ks, {}, "Transform.position", 1.0, {0, 0, 0, 0}, {}, CurveInterpolation::Linear, error);
        KeyProperty(keyed, ks, {}, "Transform.position", 3.0, {4, 2, 0, 0}, {}, CurveInterpolation::Linear, error);
        AnimationAsset original = keyed;
        std::vector<float> motion;
        auto px = [&](const AnimationAsset& asset, double t) {
            SequencePlayer::Apply(stage, director, asset, t, rest, false);
            return buoy.GetComponent<TransformComponent>().position.x;
        };
        for (double t : {1.0, 1.7, 2.5, 3.0}) motion.push_back(px(original, t));
        std::shared_ptr<const AnimationAsset> made;
        const auto clipTrack = MakeClipFromTracks(keyed, {0}, "Slide", &made, error);
        same = clipTrack && made && keyed.tracks.size() == 1 && keyed.tracks[0].kind == AnimationTrackKind::Clips;
        i = 0;
        for (double t : {1.0, 1.7, 2.5, 3.0}) same &= Near(px(keyed, t), motion[i++]);
        pass &= Check(same, "making a clip from tracks keeps the motion");

        // Sections save and load, embedded and by file path.
        keyed.tracks[0].sections.push_back(keyed.tracks[0].sections[0]);
        keyed.tracks[0].sections[1].clip.reset();
        keyed.tracks[0].sections[1].clipPath = "assets/anim/Slide.heanim";
        keyed.tracks[0].sections[1].repeat = true;
        keyed.tracks[0].sections[1].phase = 0.25;
        AnimationAsset back;
        std::string readError;
        pass &= Check(ReadAnimationAsset(WriteAnimationAsset(keyed), back, readError) && back.tracks[0].sections.size() == 2 &&
                          back.tracks[0].sections[0].clip && back.tracks[0].sections[1].clipPath == "assets/anim/Slide.heanim" &&
                          back.tracks[0].sections[1].repeat && back.tracks[0].sections[1].phase == 0.25,
                      "sections save and load");
    }

    // Key reduction keeps the shape.
    AnimationCurve dense;
    for (int i = 0; i <= 60; ++i) dense.SetKey(i / 30.0, static_cast<float>(std::sin(i / 30.0 * 3.14159)), CurveInterpolation::Cubic);
    AnimationCurve original = dense;
    const size_t removed = ReduceKeys(dense, 0.01f);
    float worst = 0.0f;
    for (int i = 0; i <= 200; ++i) worst = std::max(worst, std::fabs(dense.Evaluate(i * 0.01) - original.Evaluate(i * 0.01)));
    pass &= Check(removed > 40 && worst <= 0.02f, "key reduction removes most keys of a smooth curve and keeps its shape (" +
                                                      std::to_string(removed) + " removed, worst " + std::to_string(worst) + ")");

    // Quick Animate makes ordinary, editable keys.
    AnimationAsset quick;
    quick.kind = AnimationAssetKind::Sequence;
    const uint32_t s = BindEntity(quick, scene, ship, owner);
    pass &= Check(QuickAnimate(quick, s, ship, QuickAnimation::Orbit, {}, error) && quick.tracks.size() == 2 &&
                      quick.tracks[0].curves[0].keys.size() == 9,
                  "Quick Animate Orbit makes position and rotation keys");
    pass &= Check(QuickAnimate(quick, BindEntity(quick, scene, lamp, owner), lamp, QuickAnimation::Flicker, {}, error) &&
                      quick.tracks.back().curves[0].post == Extrapolation::Cycle,
                  "Quick Animate Flicker cycles stepped light keys");
    pass &= Check(!QuickAnimate(quick, s, ship, QuickAnimation::Flicker, {}, error), "Flicker refuses an object without a light");
    for (QuickAnimation kind : {QuickAnimation::FlyBy, QuickAnimation::Spin, QuickAnimation::Bob, QuickAnimation::Pulse}) {
        AnimationAsset a;
        a.kind = AnimationAssetKind::Sequence;
        pass &= Check(QuickAnimate(a, BindEntity(a, scene, ship, owner), ship, kind, {}, error) && !a.tracks.empty(),
                      std::string("Quick Animate ") + QuickAnimationName(kind));
    }

    // Preview poses and then restores the scene exactly; nothing is keyed.
    light.intensity = 2.0f;
    ship.GetComponent<TransformComponent>().position = Vec3(1, 2, 3);
    const size_t keysBefore = seq.tracks[glow].curves[0].keys.size();
    AnimationPreview preview;
    preview.Apply(scene, owner, quick, 1.0);
    pass &= Check(preview.Active() && !Near(ship.GetComponent<TransformComponent>().position.x, 1.0f), "preview poses the scene");
    preview.Restore(scene);
    pass &= Check(Near(ship.GetComponent<TransformComponent>().position.x, 1.0f) && Near(ship.GetComponent<TransformComponent>().position.z, 3.0f) &&
                      Near(light.intensity, 2.0f) && seq.tracks[glow].curves[0].keys.size() == keysBefore,
                  "ending a preview puts the scene back and adds no keys");
    preview.Apply(scene, owner, quick, 1.0);
    ship.GetComponent<TransformComponent>().scale = Vec3(3, 3, 3); // not animated: kept
    lamp.GetComponent<LightComponent>().intensity = 9.0f;          // animated: adopt keeps the artist's edit
    preview.Adopt(lamp, *intensity);
    preview.Restore(scene);
    pass &= Check(Near(ship.GetComponent<TransformComponent>().scale.x, 3.0f) && Near(light.intensity, 9.0f),
                  "edits made while previewing survive when adopted");

    // Saving or snapshotting while previewing writes the authored values and leaves the preview showing.
    {
        ship.GetComponent<TransformComponent>().position = Vec3(1, 2, 3);
        AnimationPreview held;
        scene.SetPreviewHook([&](bool suspend) { held.Suspend(scene, suspend); });
        held.Apply(scene, owner, quick, 1.0);
        const float previewed = ship.GetComponent<TransformComponent>().position.x;
        const std::string saved = SceneSerializer(scene).SerializeToString();
        Scene reloaded("Reloaded");
        SceneSerializer::DeserializeFromString(reloaded, saved);
        const Entity savedShip = reloaded.FindEntityByName("Ship");
        pass &= Check(savedShip && Near(Entity(savedShip).GetComponent<TransformComponent>().position.x, 1.0f) && !Near(previewed, 1.0f),
                      "a scene saved while previewing keeps the authored position");
        pass &= Check(Near(ship.GetComponent<TransformComponent>().position.x, previewed), "the preview is showing again after saving");
        held.Restore(scene);
        scene.SetPreviewHook({});
    }

    // Large sequence: 400 tracks x 300 keys evaluates quickly and edits in place.
    const auto measure = [](int objects) {
        Scene big("Big");
        Entity director = big.CreateEntity("Director");
        AnimationAsset huge;
        huge.kind = AnimationAssetKind::Sequence;
        for (int e = 0; e < objects; ++e) {
            Entity target = big.CreateEntity("Prop" + std::to_string(e));
            target.AddComponent<LightComponent>();
            const uint32_t slot = BindEntity(huge, big, target, director);
            for (const char* property : {"Transform.position", "Transform.rotation", "Transform.scale", "Light.intensity"}) {
                const uint32_t t = FindOrAddTrack(huge, std::string(property) == "Transform.rotation" ? AnimationTrackKind::Rotation
                                                                                                     : AnimationTrackKind::Property,
                                                  slot, {}, property);
                for (int lane : Lanes(huge.tracks[t])) {
                    for (int k = 0; k < 300; ++k) huge.tracks[t].curves[lane].keys.push_back({k / 30.0, static_cast<float>(std::sin(k * 0.1 + e))});
                    huge.tracks[t].curves[lane].Normalize();
                }
            }
        }
        std::vector<SequenceRestValue> rest;
        const auto start = std::chrono::steady_clock::now();
        for (int frame = 0; frame < 60; ++frame) SequencePlayer::Apply(big, director, huge, frame / 6.0, rest, false);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 60.0;
        std::cout << 4 * objects << " tracks, " << 3000 * objects << " keys: " << ms << " ms per evaluation\n";
        std::vector<KeyRef> all;
        for (uint32_t t = 0; t < huge.tracks.size(); ++t) {
            for (int lane : Lanes(huge.tracks[t])) {
                for (size_t k = 0; k < 300; k += 10) all.push_back({t, lane, k});
            }
        }
        const auto editStart = std::chrono::steady_clock::now();
        MoveKeys(huge, all, 0.01, 0.0f);
        const double editMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - editStart).count();
        std::cout << "moving " << all.size() << " keys: " << editMs << " ms\n";
        return std::pair{ms, editMs};
    };
    {
        const auto [quarterMs, quarterEditMs] = measure(25);
        const auto [ms, editMs] = measure(100);
        pass &= Check(ms < 8.0 * kLimitScale, "a 400-track, 300,000-key sequence evaluates in under 8 ms (Release) (" + std::to_string(ms) + " ms)");
        pass &= Check(editMs < 250.0 * kLimitScale, "moving 30,000 selected keys takes under 250 ms (Release) (" + std::to_string(editMs) + " ms)");
        // The same in every configuration: four times the work takes about four times as long, not sixteen.
        pass &= Check(ms < quarterMs * kGrowthLimit, "evaluation time grows with the tracks (" + std::to_string(ms / quarterMs) + " times for 4 times as many)");
        pass &= Check(editMs < quarterEditMs * kGrowthLimit, "moving keys grows with the keys (" + std::to_string(editMs / quarterEditMs) + " times for 4 times as many)");
    }

    std::cout << (pass ? "AnimationEditingTests passed\n" : "AnimationEditingTests FAILED\n");
    return pass ? 0 : 1;
}
