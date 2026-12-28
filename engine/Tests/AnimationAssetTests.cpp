#include "Animation/AnimationAsset.h"

#include <cmath>
#include <iostream>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

AnimationAsset MakeSequence() {
    AnimationAsset asset;
    asset.kind = AnimationAssetKind::Sequence;
    asset.name = "Warp out";
    asset.duration = 12.0;
    asset.frameRate = 24.0;
    asset.bindings.push_back({"Voyager", 0xFEDCBA9876543210ull, "Fleet/Voyager"});
    asset.bindings.push_back({"Bridge light", 0, ""});

    AnimationTrack intensity;
    intensity.slot = 1;
    intensity.property = "Light.intensity";
    intensity.curves[0].SetKey(0.0, 1.0f);
    intensity.curves[0].SetKey(2.0, 8.0f, CurveInterpolation::Linear);
    intensity.curves[0].post = Extrapolation::PingPong;
    intensity.curves[0].modifiers.push_back({CurveModifierType::LegacySmoothing, 25.0f});
    CurveKey user;
    user.time = 4.0;
    user.value = 3.0f;
    user.tangentMode = TangentMode::User;
    user.inSlope = -1.5f;
    user.outSlope = -1.5f;
    user.weighted = true;
    user.outWeight = 0.6f;
    intensity.curves[0].keys.push_back(user);
    intensity.curves[0].Normalize();
    asset.tracks.push_back(intensity);

    AnimationTrack rotation;
    rotation.kind = AnimationTrackKind::Rotation;
    rotation.property = "Transform.rotation";
    rotation.childPath = "Hull/Saucer";
    rotation.rotationMode = RotationMode::Spin;
    for (auto& curve : rotation.curves) curve.SetKey(0.0, 0.0f);
    rotation.curves[1].SetKey(3.0, 720.0f);
    rotation.curves[3] = {}; // only three channels
    asset.tracks.push_back(rotation);

    AnimationTrack events;
    events.kind = AnimationTrackKind::Event;
    events.name = "Cues";
    events.events = {{5.0, "OnFlash", true}, {1.0, "OnStart", false}};
    asset.tracks.push_back(events);

    AnimationTrack effects;
    effects.kind = AnimationTrackKind::Effect;
    effects.effects = {{2.0, EffectAction::Burst, 40}, {3.0, EffectAction::Stop, 0}};
    effects.muted = true;
    asset.tracks.push_back(effects);

    AnimationTrack clips;
    clips.kind = AnimationTrackKind::CharacterClip;
    clips.clips = {{0.5, "Wave", 0.25f}};
    asset.tracks.push_back(clips);

    AnimationTrack discrete;
    discrete.kind = AnimationTrackKind::Discrete;
    discrete.property = "Light.enabled";
    discrete.slot = 1;
    discrete.discrete = {{6.0, 0.0f, ""}, {7.0, 1.0f, ""}};
    asset.tracks.push_back(discrete);

    auto bob = std::make_shared<AnimationAsset>();
    bob->name = "Bob";
    AnimationTrack bobTrack;
    bobTrack.property = "Transform.position";
    bobTrack.curves[1].SetKey(0.0, 0.0f);
    bobTrack.curves[1].SetKey(1.0, 0.5f);
    bob->tracks.push_back(bobTrack);
    AnimationLayer layer;
    layer.name = "Idle bob";
    layer.clip = bob;
    layer.blend = LayerBlend::Additive;
    layer.offset = 1.5;
    layer.weight.SetKey(0.0, 0.0f);
    layer.weight.SetKey(2.0, 1.0f);
    layer.properties = {"Transform.position"};
    asset.layers.push_back(layer);
    return asset;
}

} // namespace

int main() {
    bool pass = true;

    const AnimationAsset original = MakeSequence();
    const std::string text = WriteAnimationAsset(original);
    AnimationAsset loaded;
    std::string error;
    pass &= Check(ReadAnimationAsset(text, loaded, error), "a written sequence reads back");
    // The first read sorts the out-of-order event keys; after that the file is stable.
    const std::string rewritten = WriteAnimationAsset(loaded);
    AnimationAsset again;
    pass &= Check(ReadAnimationAsset(rewritten, again, error) && WriteAnimationAsset(again) == rewritten,
                  "reading and writing again gives the same file");

    pass &= Check(loaded.kind == AnimationAssetKind::Sequence && loaded.name == "Warp out" && loaded.duration == 12.0 &&
                      loaded.frameRate == 24.0, "asset header survives");
    pass &= Check(loaded.bindings.size() == 2 && loaded.bindings[0].stableId == 0xFEDCBA9876543210ull &&
                      loaded.bindings[0].path == "Fleet/Voyager" && loaded.bindings[1].stableId == 0,
                  "slots keep full 64-bit stable ids and paths");
    pass &= Check(loaded.tracks.size() == original.tracks.size(), "every track survives");

    const AnimationCurve& a = original.tracks[0].curves[0];
    const AnimationCurve& b = loaded.tracks[0].curves[0];
    bool same = a.keys.size() == b.keys.size() && b.post == Extrapolation::PingPong && b.modifiers.size() == 1;
    for (int i = 0; i <= 120 && same; ++i) same = Near(a.Evaluate(i * 0.1), b.Evaluate(i * 0.1));
    pass &= Check(same, "curves evaluate the same after loading (user tangents, weights, extrapolation, modifiers)");

    const AnimationTrack& rot = loaded.tracks[1];
    pass &= Check(rot.kind == AnimationTrackKind::Rotation && rot.rotationMode == RotationMode::Spin &&
                      rot.childPath == "Hull/Saucer" && Near(rot.curves[1].Evaluate(3.0), 720.0f) && rot.curves[3].Empty(),
                  "rotation track keeps spin mode, child path and multi-turn keys");
    pass &= Check(loaded.tracks[2].events.size() == 2 && loaded.tracks[2].events[0].function == "OnStart" &&
                      loaded.tracks[2].events[1].previewSafe, "event keys load sorted with their flags");
    pass &= Check(loaded.tracks[3].muted && loaded.tracks[3].effects[0].action == EffectAction::Burst &&
                      loaded.tracks[3].effects[0].burst == 40, "effect keys survive");
    pass &= Check(loaded.tracks[4].clips.size() == 1 && loaded.tracks[4].clips[0].clip == "Wave" &&
                      Near(loaded.tracks[4].clips[0].crossFade, 0.25f), "character clip keys survive");
    pass &= Check(loaded.tracks[5].slot == 1 && loaded.tracks[5].discrete.size() == 2, "discrete keys survive");

    pass &= Check(loaded.layers.size() == 1 && loaded.layers[0].clip && loaded.layers[0].clip->tracks.size() == 1 &&
                      loaded.layers[0].blend == LayerBlend::Additive && loaded.layers[0].offset == 1.5 &&
                      Near(loaded.layers[0].weight.Evaluate(1.0), original.layers[0].weight.Evaluate(1.0)),
                  "embedded layer clips, blend, offset and weight survive");

    double first = 0.0, last = 0.0;
    pass &= Check(loaded.tracks[2].KeyRange(first, last) && first == 1.0 && last == 5.0, "KeyRange spans a track's keys");

    // Bad files fail with a reason and leave the destination alone.
    AnimationAsset untouched = loaded;
    pass &= Check(!ReadAnimationAsset("{ not json", untouched, error) && !error.empty(), "invalid JSON fails");
    pass &= Check(!ReadAnimationAsset(R"({"format":"Other"})", untouched, error), "a foreign file fails");
    pass &= Check(!ReadAnimationAsset(R"({"format":"HephaestusAnimation","tracks":[{"kind":"teleport"}]})", untouched, error),
                  "an unknown track kind fails");
    pass &= Check(!ReadAnimationAsset(R"({"format":"HephaestusAnimation","tracks":[{"kind":"property","slot":3}]})", untouched, error),
                  "a clip track on a slot other than 0 fails");
    pass &= Check(!ReadAnimationAsset(R"({"format":"HephaestusAnimation","duration":"long"})", untouched, error),
                  "a field of the wrong type fails instead of throwing");
    pass &= Check(untouched.name == "Warp out" && untouched.tracks.size() == loaded.tracks.size(), "a failed read leaves the asset unchanged");
    pass &= Check(ReadAnimationAsset(R"({"format":"HephaestusAnimation","future":{"x":1},"tracks":[]})", untouched, error) &&
                      untouched.kind == AnimationAssetKind::Clip, "unknown fields are ignored");

    std::cout << (pass ? "AnimationAssetTests passed\n" : "AnimationAssetTests FAILED\n");
    return pass ? 0 : 1;
}
