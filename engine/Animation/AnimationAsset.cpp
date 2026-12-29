#include "AnimationAsset.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace Hephaestus {

using Json = nlohmann::json;

namespace {

constexpr int kFormatVersion = 1;

const char* InterpolationName(CurveInterpolation v)
{
    switch (v) {
    case CurveInterpolation::Constant: return "constant";
    case CurveInterpolation::Linear: return "linear";
    default: return "cubic";
    }
}
CurveInterpolation ParseInterpolation(const std::string& s)
{
    if (s == "constant") return CurveInterpolation::Constant;
    if (s == "linear") return CurveInterpolation::Linear;
    return CurveInterpolation::Cubic;
}
const char* TangentName(TangentMode v)
{
    switch (v) {
    case TangentMode::Auto: return "auto";
    case TangentMode::User: return "user";
    case TangentMode::Broken: return "broken";
    default: return "autoClamped";
    }
}
TangentMode ParseTangent(const std::string& s)
{
    if (s == "auto") return TangentMode::Auto;
    if (s == "user") return TangentMode::User;
    if (s == "broken") return TangentMode::Broken;
    return TangentMode::AutoClamped;
}
const char* ExtrapolationName(Extrapolation v)
{
    switch (v) {
    case Extrapolation::Linear: return "linear";
    case Extrapolation::Cycle: return "cycle";
    case Extrapolation::CycleWithOffset: return "cycleWithOffset";
    case Extrapolation::PingPong: return "pingPong";
    default: return "constant";
    }
}
Extrapolation ParseExtrapolation(const std::string& s)
{
    if (s == "linear") return Extrapolation::Linear;
    if (s == "cycle") return Extrapolation::Cycle;
    if (s == "cycleWithOffset") return Extrapolation::CycleWithOffset;
    if (s == "pingPong") return Extrapolation::PingPong;
    return Extrapolation::Constant;
}
const char* EffectName(EffectAction a)
{
    return a == EffectAction::Stop ? "stop" : a == EffectAction::Burst ? "burst" : "play";
}
EffectAction ParseEffect(const std::string& s)
{
    return s == "stop" ? EffectAction::Stop : s == "burst" ? EffectAction::Burst : EffectAction::Play;
}

bool ParseTrackKind(const std::string& s, AnimationTrackKind& out)
{
    for (AnimationTrackKind kind : {AnimationTrackKind::Property, AnimationTrackKind::Rotation, AnimationTrackKind::Discrete,
                                    AnimationTrackKind::Event, AnimationTrackKind::Effect, AnimationTrackKind::CharacterClip,
                                    AnimationTrackKind::Clips, AnimationTrackKind::CameraCut, AnimationTrackKind::Audio,
                                    AnimationTrackKind::Title, AnimationTrackKind::Shots, AnimationTrackKind::Motion}) {
        if (s == AnimationTrackKindName(kind)) {
            out = kind;
            return true;
        }
    }
    return false;
}

Json CurveToJson(const AnimationCurve& curve)
{
    Json keys = Json::array();
    for (const CurveKey& k : curve.keys) {
        Json key = {{"t", k.time}, {"v", k.value}};
        if (k.interpolation != CurveInterpolation::Cubic) key["interp"] = InterpolationName(k.interpolation);
        if (k.tangentMode != TangentMode::AutoClamped) key["tangent"] = TangentName(k.tangentMode);
        // Automatic slopes are recomputed on load, so only hand-set ones are written.
        if (k.tangentMode == TangentMode::User || k.tangentMode == TangentMode::Broken) {
            key["in"] = k.inSlope;
            key["out"] = k.outSlope;
        }
        if (k.weighted) {
            key["weighted"] = true;
            key["inWeight"] = k.inWeight;
            key["outWeight"] = k.outWeight;
        }
        keys.push_back(std::move(key));
    }
    Json out = {{"keys", std::move(keys)}};
    if (curve.pre != Extrapolation::Constant) out["pre"] = ExtrapolationName(curve.pre);
    if (curve.post != Extrapolation::Constant) out["post"] = ExtrapolationName(curve.post);
    if (!curve.modifiers.empty()) {
        Json modifiers = Json::array();
        for (const CurveModifier& m : curve.modifiers) {
            Json j = {{"type", CurveModifierName(m.type)}, {"amount", m.amount}};
            if (m.type != CurveModifierType::LegacySmoothing) {
                j["frequency"] = m.frequency;
                j["phase"] = m.phase;
                if (m.type == CurveModifierType::Spring) j["damping"] = m.damping;
            }
            modifiers.push_back(std::move(j));
        }
        out["modifiers"] = std::move(modifiers);
    }
    return out;
}

AnimationCurve CurveFromJson(const Json& in)
{
    AnimationCurve curve;
    for (const Json& k : in.value("keys", Json::array())) {
        CurveKey key;
        key.time = k.value("t", 0.0);
        key.value = k.value("v", 0.0f);
        key.interpolation = ParseInterpolation(k.value("interp", std::string("cubic")));
        key.tangentMode = ParseTangent(k.value("tangent", std::string("autoClamped")));
        key.inSlope = k.value("in", 0.0f);
        key.outSlope = k.value("out", key.inSlope);
        key.weighted = k.value("weighted", false);
        key.inWeight = k.value("inWeight", 1.0f / 3.0f);
        key.outWeight = k.value("outWeight", 1.0f / 3.0f);
        curve.keys.push_back(key);
    }
    curve.pre = ParseExtrapolation(in.value("pre", std::string("constant")));
    curve.post = ParseExtrapolation(in.value("post", std::string("constant")));
    for (const Json& m : in.value("modifiers", Json::array())) {
        CurveModifier modifier;
        if (!ParseCurveModifier(m.value("type", std::string()).c_str(), modifier.type)) continue; // a newer kind: skipped
        modifier.amount = m.value("amount", 0.0f);
        modifier.frequency = m.value("frequency", 1.0f);
        modifier.phase = m.value("phase", 0.0f);
        modifier.damping = m.value("damping", 0.5f);
        curve.modifiers.push_back(modifier);
    }
    curve.Normalize();
    return curve;
}

Json AssetToJson(const AnimationAsset& asset);
bool AssetFromJson(const Json& in, AnimationAsset& asset, std::string& error);

Json TrackToJson(const AnimationTrack& t)
{
    Json out = {{"kind", AnimationTrackKindName(t.kind)}};
    if (!t.name.empty()) out["name"] = t.name;
    if (t.slot != 0) out["slot"] = t.slot;
    if (!t.childPath.empty()) out["child"] = t.childPath;
    if (!t.property.empty()) out["property"] = t.property;
    if (t.muted) out["muted"] = true;
    if (t.solo) out["solo"] = true;
    if (t.locked) out["locked"] = true;
    if (t.colour) out["colour"] = t.colour;
    if (!t.group.empty()) out["group"] = t.group;
    if (t.faceTravel) out["faceTravel"] = true;
    switch (t.kind) {
    case AnimationTrackKind::Property:
    case AnimationTrackKind::Rotation: {
        Json curves = Json::array();
        size_t used = 0;
        for (size_t i = 0; i < t.curves.size(); ++i) {
            if (!t.curves[i].Empty()) used = i + 1;
        }
        for (size_t i = 0; i < used; ++i) curves.push_back(CurveToJson(t.curves[i]));
        out["curves"] = std::move(curves);
        if (t.kind == AnimationTrackKind::Rotation) out["rotation"] = t.rotationMode == RotationMode::Spin ? "spin" : "smooth";
        break;
    }
    case AnimationTrackKind::Discrete: {
        Json keys = Json::array();
        for (const DiscreteKey& k : t.discrete) {
            Json key = {{"t", k.time}, {"v", k.value}};
            if (!k.text.empty()) key["text"] = k.text;
            keys.push_back(std::move(key));
        }
        out["keys"] = std::move(keys);
        break;
    }
    case AnimationTrackKind::Event: {
        Json keys = Json::array();
        for (const EventKey& k : t.events) {
            Json key = {{"t", k.time}, {"function", k.function}};
            if (k.previewSafe) key["previewSafe"] = true;
            if (k.essential) key["essential"] = true;
            keys.push_back(std::move(key));
        }
        out["keys"] = std::move(keys);
        break;
    }
    case AnimationTrackKind::Effect: {
        Json keys = Json::array();
        for (const EffectKey& k : t.effects) {
            Json key = {{"t", k.time}, {"action", EffectName(k.action)}};
            if (k.burst != 0) key["burst"] = k.burst;
            keys.push_back(std::move(key));
        }
        out["keys"] = std::move(keys);
        break;
    }
    case AnimationTrackKind::CharacterClip: {
        Json keys = Json::array();
        for (const ClipKey& k : t.clips) keys.push_back({{"t", k.time}, {"clip", k.clip}, {"crossFade", k.crossFade}});
        out["keys"] = std::move(keys);
        break;
    }
    case AnimationTrackKind::CameraCut: {
        Json keys = Json::array();
        for (const CameraCutKey& k : t.cuts) {
            Json key = {{"t", k.time}, {"camera", k.camera}};
            if (k.blend > 0.0) key["blend"] = k.blend;
            keys.push_back(std::move(key));
        }
        out["keys"] = std::move(keys);
        break;
    }
    case AnimationTrackKind::Audio: {
        Json sections = Json::array();
        for (const AudioSection& s : t.audio) {
            Json j = {{"t", s.time}, {"length", s.length}, {"sound", s.sound}};
            if (s.trimIn != 0.0) j["trimIn"] = s.trimIn;
            if (s.volume != 1.0f) j["volume"] = s.volume;
            if (s.fadeIn > 0.0) j["fadeIn"] = s.fadeIn;
            if (s.fadeOut > 0.0) j["fadeOut"] = s.fadeOut;
            if (s.bus != "music") j["bus"] = s.bus;
            if (s.master) j["master"] = true;
            if (!s.subtitle.empty()) j["subtitle"] = s.subtitle;
            if (!s.speaker.empty()) j["speaker"] = s.speaker;
            if (s.muted) j["muted"] = true;
            sections.push_back(std::move(j));
        }
        out["sections"] = std::move(sections);
        if (!t.curves[0].Empty()) out["volume"] = CurveToJson(t.curves[0]);
        break;
    }
    case AnimationTrackKind::Motion: {
        const MotionSettings& m = t.motion;
        const char* kind = m.kind == MotionKind::LookAt ? "lookAt"
                         : m.kind == MotionKind::Orbit  ? "orbit"
                         : m.kind == MotionKind::Chase  ? "chase"
                                                        : "followPath";
        out["motion"] = {{"kind", kind}, {"target", m.target}, {"orient", m.orient}, {"bank", m.bank}, {"lookAhead", m.lookAhead},
                         {"offset", m.offset}, {"loop", m.loop}, {"world", m.world}, {"radius", m.radius}, {"height", m.height}};
        if (!t.curves[0].Empty()) out["progress"] = CurveToJson(t.curves[0]);
        break;
    }
    case AnimationTrackKind::Title: {
        Json sections = Json::array();
        for (const TitleSection& s : t.titles) {
            Json j = {{"t", s.time}, {"length", s.length}, {"text", s.text}, {"style", TitleStyleName(s.style)}};
            if (s.x >= 0.0f) j["x"] = s.x;
            if (s.y >= 0.0f) j["y"] = s.y;
            if (s.size > 0.0f) j["size"] = s.size;
            if (s.colour != 0xFFFFFFFFu) j["colour"] = s.colour;
            j["fadeIn"] = s.fadeIn;
            j["fadeOut"] = s.fadeOut;
            if (s.muted) j["muted"] = true;
            sections.push_back(std::move(j));
        }
        out["sections"] = std::move(sections);
        break;
    }
    case AnimationTrackKind::Clips:
    case AnimationTrackKind::Shots: {
        Json sections = Json::array();
        for (const AnimationSection& s : t.sections) {
            Json j = {{"t", s.time}, {"length", s.length}};
            if (!s.name.empty()) j["name"] = s.name;
            if (!s.clipPath.empty()) j["clipAsset"] = s.clipPath;
            else if (s.clip) j["embedded"] = AssetToJson(*s.clip);
            if (s.clipIn != 0.0) j["clipIn"] = s.clipIn;
            if (s.speed != 1.0) j["speed"] = s.speed;
            if (s.repeat) j["repeat"] = true;
            if (s.phase != 0.0) j["phase"] = s.phase;
            if (s.blendIn > 0.0) j["blendIn"] = s.blendIn;
            if (s.blendOut > 0.0) j["blendOut"] = s.blendOut;
            if (s.weight != 1.0f) j["weight"] = s.weight;
            if (s.blend == LayerBlend::Additive) j["blend"] = "additive";
            if (s.muted) j["muted"] = true;
            if (!s.takes.empty()) j["takes"] = s.takes;
            sections.push_back(std::move(j));
        }
        out["sections"] = std::move(sections);
        break;
    }
    }
    return out;
}

bool TrackFromJson(const Json& in, AnimationTrack& t, std::string& error)
{
    if (!ParseTrackKind(in.value("kind", std::string()), t.kind)) {
        error = "unknown track kind '" + in.value("kind", std::string()) + "'";
        return false;
    }
    t.name = in.value("name", std::string());
    t.slot = in.value("slot", 0u);
    t.childPath = in.value("child", std::string());
    t.property = in.value("property", std::string());
    t.muted = in.value("muted", false);
    t.solo = in.value("solo", false);
    t.locked = in.value("locked", false);
    t.colour = in.value("colour", 0u);
    t.group = in.value("group", std::string());
    t.faceTravel = in.value("faceTravel", false);
    const Json keys = in.value("keys", Json::array());
    switch (t.kind) {
    case AnimationTrackKind::Property:
    case AnimationTrackKind::Rotation: {
        const Json curves = in.value("curves", Json::array());
        for (size_t i = 0; i < curves.size() && i < t.curves.size(); ++i) t.curves[i] = CurveFromJson(curves[i]);
        if (t.kind == AnimationTrackKind::Rotation) {
            t.property = "Transform.rotation";
            t.rotationMode = in.value("rotation", std::string("smooth")) == "spin" ? RotationMode::Spin : RotationMode::Smooth;
        }
        break;
    }
    case AnimationTrackKind::Discrete:
        for (const Json& k : keys) t.discrete.push_back({k.value("t", 0.0), k.value("v", 0.0f), k.value("text", std::string())});
        break;
    case AnimationTrackKind::Event:
        for (const Json& k : keys) {
            t.events.push_back({k.value("t", 0.0), k.value("function", std::string()), k.value("previewSafe", false), k.value("essential", false)});
        }
        break;
    case AnimationTrackKind::Effect:
        for (const Json& k : keys) t.effects.push_back({k.value("t", 0.0), ParseEffect(k.value("action", std::string())), k.value("burst", 0)});
        break;
    case AnimationTrackKind::CharacterClip:
        for (const Json& k : keys) t.clips.push_back({k.value("t", 0.0), k.value("clip", std::string()), k.value("crossFade", 0.0f)});
        break;
    case AnimationTrackKind::CameraCut:
        for (const Json& k : keys) t.cuts.push_back({k.value("t", 0.0), k.value("camera", 0u), std::max(0.0, k.value("blend", 0.0))});
        break;
    case AnimationTrackKind::Audio:
        for (const Json& j : in.value("sections", Json::array())) {
            AudioSection s;
            s.time = j.value("t", 0.0);
            s.length = std::max(1e-3, j.value("length", 1.0));
            s.sound = j.value("sound", std::string());
            s.trimIn = std::max(0.0, j.value("trimIn", 0.0));
            s.volume = std::max(0.0f, j.value("volume", 1.0f));
            s.fadeIn = std::max(0.0, j.value("fadeIn", 0.0));
            s.fadeOut = std::max(0.0, j.value("fadeOut", 0.0));
            s.bus = j.value("bus", std::string("music"));
            s.master = j.value("master", false);
            s.subtitle = j.value("subtitle", std::string());
            s.speaker = j.value("speaker", std::string());
            s.muted = j.value("muted", false);
            t.audio.push_back(std::move(s));
        }
        if (in.contains("volume")) t.curves[0] = CurveFromJson(in["volume"]);
        break;
    case AnimationTrackKind::Motion: {
        const Json m = in.value("motion", Json::object());
        const std::string kind = m.value("kind", std::string("followPath"));
        t.motion.kind = kind == "lookAt" ? MotionKind::LookAt
                      : kind == "orbit"  ? MotionKind::Orbit
                      : kind == "chase"  ? MotionKind::Chase
                                         : MotionKind::FollowPath;
        t.motion.target = m.value("target", 0u);
        t.motion.orient = m.value("orient", true);
        t.motion.bank = m.value("bank", 0.0f);
        t.motion.lookAhead = m.value("lookAhead", 0.0f);
        t.motion.offset = m.value("offset", std::array<float, 3>{0.0f, 0.0f, 0.0f});
        t.motion.loop = m.value("loop", false);
        t.motion.world = m.value("world", true);
        t.motion.radius = m.value("radius", 5.0f);
        t.motion.height = m.value("height", 0.0f);
        if (in.contains("progress")) t.curves[0] = CurveFromJson(in["progress"]);
        break;
    }
    case AnimationTrackKind::Title:
        for (const Json& j : in.value("sections", Json::array())) {
            TitleSection s;
            s.time = j.value("t", 0.0);
            s.length = std::max(1e-3, j.value("length", 3.0));
            s.text = j.value("text", std::string());
            ParseTitleStyle(j.value("style", std::string("title")), s.style);
            s.x = j.value("x", -1.0f);
            s.y = j.value("y", -1.0f);
            s.size = j.value("size", 0.0f);
            s.colour = j.value("colour", 0xFFFFFFFFu);
            s.fadeIn = std::max(0.0, j.value("fadeIn", 0.5));
            s.fadeOut = std::max(0.0, j.value("fadeOut", 0.5));
            s.muted = j.value("muted", false);
            t.titles.push_back(std::move(s));
        }
        break;
    case AnimationTrackKind::Clips:
    case AnimationTrackKind::Shots:
        for (const Json& j : in.value("sections", Json::array())) {
            AnimationSection s;
            s.time = j.value("t", 0.0);
            s.length = std::max(1e-3, j.value("length", 1.0));
            s.name = j.value("name", std::string());
            s.clipPath = j.value("clipAsset", std::string());
            if (j.contains("embedded")) {
                auto clip = std::make_shared<AnimationAsset>();
                if (!AssetFromJson(j["embedded"], *clip, error)) return false;
                s.clip = std::move(clip);
            }
            s.clipIn = std::max(0.0, j.value("clipIn", 0.0));
            s.speed = j.value("speed", 1.0);
            if (s.speed <= 0.0) s.speed = 1.0;
            s.repeat = j.value("repeat", false);
            s.phase = std::max(0.0, j.value("phase", 0.0));
            s.blendIn = std::max(0.0, j.value("blendIn", 0.0));
            s.blendOut = std::max(0.0, j.value("blendOut", 0.0));
            s.weight = j.value("weight", 1.0f);
            s.blend = j.value("blend", std::string()) == "additive" ? LayerBlend::Additive : LayerBlend::Override;
            s.muted = j.value("muted", false);
            s.takes = j.value("takes", std::vector<std::string>{});
            t.sections.push_back(std::move(s));
        }
        break;
    }
    auto byTime = [](const auto& a, const auto& b) { return a.time < b.time; };
    std::stable_sort(t.discrete.begin(), t.discrete.end(), byTime);
    std::stable_sort(t.events.begin(), t.events.end(), byTime);
    std::stable_sort(t.effects.begin(), t.effects.end(), byTime);
    std::stable_sort(t.clips.begin(), t.clips.end(), byTime);
    std::stable_sort(t.sections.begin(), t.sections.end(), byTime);
    std::stable_sort(t.cuts.begin(), t.cuts.end(), byTime);
    std::stable_sort(t.audio.begin(), t.audio.end(), byTime);
    std::stable_sort(t.titles.begin(), t.titles.end(), byTime);
    return true;
}

Json AssetToJson(const AnimationAsset& asset);
bool AssetFromJson(const Json& in, AnimationAsset& asset, std::string& error);

Json LayerToJson(const AnimationLayer& layer)
{
    Json out = {{"slot", layer.slot}, {"blend", layer.blend == LayerBlend::Additive ? "additive" : "override"}};
    if (!layer.name.empty()) out["name"] = layer.name;
    if (!layer.clipPath.empty()) out["clipAsset"] = layer.clipPath;
    else if (layer.clip) out["embedded"] = AssetToJson(*layer.clip);
    if (!layer.weight.Empty()) out["weight"] = CurveToJson(layer.weight);
    if (layer.offset != 0.0) out["offset"] = layer.offset;
    if (!layer.properties.empty()) out["properties"] = layer.properties;
    if (layer.muted) out["muted"] = true;
    return out;
}

Json AssetToJson(const AnimationAsset& asset)
{
    Json out = {{"format", "HephaestusAnimation"},
                {"version", kFormatVersion},
                {"kind", asset.kind == AnimationAssetKind::Sequence ? "sequence" : "clip"},
                {"name", asset.name},
                {"duration", asset.duration},
                {"frameRate", asset.frameRate}};
    if (asset.kind == AnimationAssetKind::Sequence) {
        Json slots = Json::array();
        for (const BindingSlot& s : asset.bindings) {
            Json slot = {{"name", s.name}};
            if (s.stableId != 0) slot["stableId"] = std::to_string(s.stableId); // as text: JSON numbers lose 64-bit ids
            if (!s.path.empty()) slot["path"] = s.path;
            if (s.self) slot["self"] = true;
            slots.push_back(std::move(slot));
        }
        out["slots"] = std::move(slots);
    }
    Json tracks = Json::array();
    for (const AnimationTrack& t : asset.tracks) tracks.push_back(TrackToJson(t));
    out["tracks"] = std::move(tracks);
    if (!asset.markers.empty()) {
        Json markers = Json::array();
        for (const AnimationMarker& m : asset.markers) markers.push_back({{"t", m.time}, {"name", m.name}});
        out["markers"] = std::move(markers);
    }
    if (asset.rangeEnd > asset.rangeStart) out["range"] = Json::array({asset.rangeStart, asset.rangeEnd});
    if (asset.letterbox > 0.0f) out["letterbox"] = asset.letterbox;
    if (!asset.nextScene.empty()) out["nextScene"] = asset.nextScene;
    if (!asset.skipScene.empty()) out["skipScene"] = asset.skipScene;
    if (!asset.layers.empty()) {
        Json layers = Json::array();
        for (const AnimationLayer& l : asset.layers) layers.push_back(LayerToJson(l));
        out["layers"] = std::move(layers);
    }
    return out;
}

bool AssetFromJson(const Json& in, AnimationAsset& asset, std::string& error)
{
    if (!in.is_object() || in.value("format", std::string()) != "HephaestusAnimation") {
        error = "not a Hephaestus animation file";
        return false;
    }
    asset = AnimationAsset{};
    asset.kind = in.value("kind", std::string("clip")) == "sequence" ? AnimationAssetKind::Sequence : AnimationAssetKind::Clip;
    asset.name = in.value("name", std::string());
    asset.duration = std::max(0.0, in.value("duration", 5.0));
    asset.frameRate = in.value("frameRate", 30.0);
    if (asset.frameRate <= 0.0) asset.frameRate = 30.0;
    if (asset.kind == AnimationAssetKind::Sequence) {
        for (const Json& s : in.value("slots", Json::array())) {
            BindingSlot slot;
            slot.name = s.value("name", std::string());
            slot.path = s.value("path", std::string());
            slot.self = s.value("self", false);
            try {
                slot.stableId = std::stoull(s.value("stableId", std::string("0")));
            } catch (...) {
                slot.stableId = 0;
            }
            asset.bindings.push_back(std::move(slot));
        }
    }
    for (const Json& t : in.value("tracks", Json::array())) {
        AnimationTrack track;
        if (!TrackFromJson(t, track, error)) return false;
        // Audio, title, cut and shot tracks bind no object, so they are valid in a sequence that has no slots yet.
        const bool needsSlot = track.kind != AnimationTrackKind::Audio && track.kind != AnimationTrackKind::Title &&
                               track.kind != AnimationTrackKind::CameraCut && track.kind != AnimationTrackKind::Shots;
        if (track.slot >= asset.SlotCount() && (needsSlot || track.slot != 0)) {
            error = "track '" + track.name + "' uses slot " + std::to_string(track.slot) + ", which does not exist";
            return false;
        }
        if (track.kind == AnimationTrackKind::Motion && track.motion.target >= asset.SlotCount()) {
            error = "a motion track's target uses a slot that does not exist";
            return false;
        }
        for (const CameraCutKey& cut : track.cuts) {
            if (cut.camera >= asset.SlotCount()) {
                error = "a camera cut uses slot " + std::to_string(cut.camera) + ", which does not exist";
                return false;
            }
        }
        asset.tracks.push_back(std::move(track));
    }
    for (const Json& m : in.value("markers", Json::array())) asset.markers.push_back({m.value("t", 0.0), m.value("name", std::string())});
    std::sort(asset.markers.begin(), asset.markers.end(), [](const AnimationMarker& a, const AnimationMarker& b) { return a.time < b.time; });
    if (const Json range = in.value("range", Json::array()); range.size() == 2) {
        asset.rangeStart = range[0].get<double>();
        asset.rangeEnd = range[1].get<double>();
    }
    asset.letterbox = std::max(0.0f, in.value("letterbox", 0.0f));
    asset.nextScene = in.value("nextScene", std::string());
    asset.skipScene = in.value("skipScene", std::string());
    for (const Json& l : in.value("layers", Json::array())) {
        AnimationLayer layer;
        layer.name = l.value("name", std::string());
        layer.slot = l.value("slot", 0u);
        layer.blend = l.value("blend", std::string("override")) == "additive" ? LayerBlend::Additive : LayerBlend::Override;
        layer.clipPath = l.value("clipAsset", std::string());
        if (l.contains("embedded")) {
            auto clip = std::make_shared<AnimationAsset>();
            if (!AssetFromJson(l["embedded"], *clip, error)) return false;
            layer.clip = std::move(clip);
        }
        if (l.contains("weight")) layer.weight = CurveFromJson(l["weight"]);
        layer.offset = l.value("offset", 0.0);
        layer.properties = l.value("properties", std::vector<std::string>{});
        layer.muted = l.value("muted", false);
        if (layer.slot >= asset.SlotCount()) {
            error = "layer '" + layer.name + "' uses a slot that does not exist";
            return false;
        }
        asset.layers.push_back(std::move(layer));
    }
    return true;
}

} // namespace

const char* AnimationTrackKindName(AnimationTrackKind kind)
{
    switch (kind) {
    case AnimationTrackKind::Rotation: return "rotation";
    case AnimationTrackKind::Discrete: return "discrete";
    case AnimationTrackKind::Event: return "event";
    case AnimationTrackKind::Effect: return "effect";
    case AnimationTrackKind::CharacterClip: return "characterClip";
    case AnimationTrackKind::Clips: return "clips";
    case AnimationTrackKind::CameraCut: return "cameraCut";
    case AnimationTrackKind::Audio: return "audio";
    case AnimationTrackKind::Title: return "title";
    case AnimationTrackKind::Shots: return "shots";
    case AnimationTrackKind::Motion: return "motion";
    default: return "property";
    }
}

const char* TitleStyleName(TitleStyle style)
{
    switch (style) {
    case TitleStyle::Subtitle: return "subtitle";
    case TitleStyle::Credits: return "credits";
    case TitleStyle::LowerThird: return "lowerThird";
    case TitleStyle::Caption: return "caption";
    default: return "title";
    }
}

bool ParseTitleStyle(const std::string& name, TitleStyle& out)
{
    for (TitleStyle s : {TitleStyle::Title, TitleStyle::Subtitle, TitleStyle::Credits, TitleStyle::LowerThird, TitleStyle::Caption}) {
        if (name == TitleStyleName(s)) {
            out = s;
            return true;
        }
    }
    return false;
}

float FadeWeight(double start, double end, double fadeIn, double fadeOut, double t)
{
    if (t < start || t > end) return 0.0f;
    double w = 1.0;
    if (fadeIn > 0.0) w = std::min(w, (t - start) / fadeIn);
    if (fadeOut > 0.0) w = std::min(w, (end - t) / fadeOut);
    return static_cast<float>(std::clamp(w, 0.0, 1.0));
}

double ClipLength(const AnimationAsset& clip)
{
    double last = 0.0;
    for (const AnimationTrack& t : clip.tracks) {
        double a = 0.0, b = 0.0;
        if (t.KeyRange(a, b)) last = std::max(last, b);
    }
    return last > 0.0 ? last : std::max(clip.duration, 1e-3);
}

double SectionClipTime(const AnimationSection& s, double clipLength, double t)
{
    const double played = std::max(0.0, t - s.time) * s.speed;
    const double period = clipLength - s.clipIn;
    if (s.repeat && period > 1e-6) return s.clipIn + std::fmod(s.phase + played, period);
    return std::min(s.clipIn + played, std::max(clipLength, s.clipIn));
}

float SectionWeight(const AnimationSection& s, double t)
{
    if (s.muted || t < s.time || t > s.End()) return 0.0f;
    double w = s.weight;
    if (s.blendIn > 0.0) w *= std::min(1.0, (t - s.time) / s.blendIn);
    if (s.blendOut > 0.0) w *= std::min(1.0, (s.End() - t) / s.blendOut);
    return static_cast<float>(std::clamp(w, 0.0, 1.0));
}

bool AnimationTrack::KeyRange(double& first, double& last) const
{
    bool any = false;
    auto include = [&](double t) {
        first = any ? std::min(first, t) : t;
        last = any ? std::max(last, t) : t;
        any = true;
    };
    for (const AnimationCurve& c : curves) {
        if (!c.Empty()) {
            include(c.StartTime());
            include(c.EndTime());
        }
    }
    for (const auto& k : discrete) include(k.time);
    for (const auto& k : events) include(k.time);
    for (const auto& k : effects) include(k.time);
    for (const auto& k : clips) include(k.time);
    for (const auto& s : sections) {
        include(s.time);
        include(s.End());
    }
    for (const auto& k : cuts) include(k.time);
    for (const auto& s : audio) {
        include(s.time);
        include(s.End());
    }
    for (const auto& s : titles) {
        include(s.time);
        include(s.End());
    }
    return any;
}

std::string WriteAnimationAsset(const AnimationAsset& asset)
{
    return AssetToJson(asset).dump(2);
}

bool ReadAnimationAsset(const std::string& text, AnimationAsset& asset, std::string& error)
{
    const Json in = Json::parse(text, nullptr, false);
    if (in.is_discarded()) {
        error = "the file is not valid JSON";
        return false;
    }
    // Parse into a copy so a bad file leaves `asset` as it was; a field of the wrong type throws in nlohmann.
    AnimationAsset parsed;
    try {
        if (!AssetFromJson(in, parsed, error)) return false;
    } catch (const Json::exception& e) {
        error = std::string("malformed animation file: ") + e.what();
        return false;
    }
    asset = std::move(parsed);
    return true;
}

bool SaveAnimationAsset(const std::filesystem::path& file, const AnimationAsset& asset, std::string& error)
{
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write " + file.string();
        return false;
    }
    out << WriteAnimationAsset(asset) << '\n';
    return static_cast<bool>(out);
}

bool LoadAnimationAsset(const std::filesystem::path& file, AnimationAsset& asset, std::string& error)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        error = "cannot read " + file.string();
        return false;
    }
    std::stringstream text;
    text << in.rdbuf();
    return ReadAnimationAsset(text.str(), asset, error);
}

} // namespace Hephaestus
