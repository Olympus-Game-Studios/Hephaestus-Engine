#include "AnimationAutomation.h"

#include "AutomationToolSupport.h"

#include "Animation/AnimatableProperties.h"
#include "Animation/AnimationAsset.h"
#include "Animation/AnimationEditing.h"
#include "Animation/AnimationLibrary.h"
#include "Animation/LegacyTimeline.h"
#include "Animation/MotionPaths.h"
#include "Animation/AnimationEvaluator.h"
#include "Animation/Timeline.h"
#include "Audio/AudioEngine.h"
#include "Scene/ActiveCameraSync.h"
#include "Scene/Components.h"
#include "Assets/AssetManager.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace Hephaestus::Automation {
namespace {

using namespace Content;

ToolOutcome Failure(ErrorCode code, std::string message)
{
    return ToolResult::Failure(code, std::move(message));
}

const char* KindName(AnimValueKind kind)
{
    switch (kind) {
    case AnimValueKind::Vec2: return "vec2";
    case AnimValueKind::Vec3: return "vec3";
    case AnimValueKind::Vec4: return "vec4";
    case AnimValueKind::Colour3: return "colour3";
    case AnimValueKind::Colour4: return "colour4";
    case AnimValueKind::Bool: return "bool";
    case AnimValueKind::Int: return "int";
    case AnimValueKind::String: return "string";
    default: return "float";
    }
}

/// What an animation tool edits: an asset file, or the sequence of an entity's Timeline in the open scene.
struct Target {
    std::optional<std::filesystem::path> file;
    std::string portable;
    Scene* scene = nullptr;
    entt::entity owner = entt::null;
    AnimationAsset asset;
};

bool OpenTarget(ToolContext& context, const Json& arguments, Target& target, ToolResult& failure)
{
    if (arguments.contains("path") && arguments["path"].is_string()) {
        Hephaestus::AssetManager* assets = context.Backend().Assets();
        if (!assets) {
            failure = ToolResult::Failure(ErrorCode::ToolUnavailable, "No project assets");
            return false;
        }
        std::string error;
        const std::string input = arguments["path"].get<std::string>();
        const auto absolute = ResolveAssetPath(assets->GetProjectRoot(), assets->GetAssetRoot(), input, error);
        if (!absolute || !LoadAnimationAsset(*absolute, target.asset, error)) {
            failure = ToolResult::Failure(ErrorCode::InvalidArguments, error.empty() ? "Cannot read " + input : error);
            return false;
        }
        target.file = *absolute;
        target.portable = AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), absolute->generic_string());
        return true;
    }
    const auto resolved = ResolveEntity(context, arguments, failure);
    if (!resolved) return false;
    auto* timeline = resolved->scene->GetRegistry().try_get<TimelineComponent>(resolved->handle);
    if (!timeline) {
        failure = ToolResult::Failure(ErrorCode::InvalidArguments, "The entity has no Timeline component");
        return false;
    }
    target.scene = resolved->scene;
    target.owner = resolved->handle;
    target.asset = timeline->sequence;
    return true;
}

// Writes the file, or sets the timeline's sequence as one undoable edit.
bool CommitTarget(ToolContext& context, Target& target, std::string_view label, ToolResult& failure,
                  const std::function<void(TimelineComponent&)>& alsoTimeline = {})
{
    if (target.file) {
        std::string error;
        if (!SaveAnimationAsset(*target.file, target.asset, error)) {
            failure = ToolResult::Failure(ErrorCode::InternalError, error);
            return false;
        }
        context.Backend().NotifyAssetChanged();
        return true;
    }
    if (!BeginMutation(context, label, failure)) return false;
    auto& timeline = target.scene->GetRegistry().get<TimelineComponent>(target.owner);
    timeline.sequence = target.asset;
    timeline.sequence.kind = AnimationAssetKind::Sequence;
    if (alsoTimeline) alsoTimeline(timeline);
    timeline.compiledValid = false;
    // The timeline plays to its own duration, so it grows to reach keys set past it.
    for (const AnimationTrack& track : target.asset.tracks) {
        double first = 0.0, last = 0.0;
        if (track.KeyRange(first, last)) timeline.duration = std::max(timeline.duration, static_cast<float>(last));
    }
    context.Backend().CompleteEditorMutation(true);
    return true;
}

Json TargetJson(const Target& target)
{
    return target.file ? Json{{"path", target.portable}} : Json{{"timeline", true}};
}

bool ReadValue(const Json& json, const AnimatableProperty& property, AnimValue& value, std::string& text)
{
    if (property.kind == AnimValueKind::String) {
        if (!json.is_string()) return false;
        text = json.get<std::string>();
        return true;
    }
    const int channels = ChannelCount(property.kind);
    if (json.is_boolean() && channels == 1) {
        value[0] = json.get<bool>() ? 1.0f : 0.0f;
        return true;
    }
    if (json.is_number() && channels == 1) {
        value[0] = json.get<float>();
        return true;
    }
    if (!json.is_array() || static_cast<int>(json.size()) != channels) return false;
    for (int i = 0; i < channels; ++i) {
        if (!json[i].is_number()) return false;
        value[i] = json[i].get<float>();
    }
    return true;
}

CurveInterpolation ParseInterpolation(const Json& arguments)
{
    const std::string name = arguments.value("interpolation", std::string("cubic"));
    return name == "constant" ? CurveInterpolation::Constant
           : name == "linear" ? CurveInterpolation::Linear
                              : CurveInterpolation::Cubic;
}

void RegisterTool(AutomationService& service, std::string name, std::string description, Json schema, ToolHandler handler,
                  bool mutates)
{
    RegisterOrThrow(service, Definition(std::move(name), std::move(description), std::move(schema), std::move(handler), mutates));
}

Json TargetProperties(Json extra)
{
    extra["path"] = {{"type", "string"}, {"description", "A .heanim or .hesequence asset"}};
    extra["entity"] = {{"type", "string"}, {"description", "Or an entity whose Timeline sequence to use"}};
    return extra;
}


// Keys named as {"track": n, "time": t, "lane": l (optional: every lane)} resolve to key references.
bool ResolveKeys(const AnimationAsset& asset, const Json& list, std::vector<AnimationEdit::KeyRef>& out, std::string& error)
{
    if (!list.is_array() || list.empty()) {
        error = "keys must be a non-empty array of {track, time, lane?}";
        return false;
    }
    for (const Json& k : list) {
        const size_t track = k.value("track", size_t{0});
        if (!k.is_object() || track >= asset.tracks.size() || !k.contains("time")) {
            error = "each key needs an existing track and a time";
            return false;
        }
        const double time = k["time"].get<double>();
        bool found = false;
        for (int lane : AnimationEdit::Lanes(asset.tracks[track])) {
            if (k.contains("lane") && k["lane"].get<int>() != lane) continue;
            const auto times = AnimationEdit::LaneTimes(asset.tracks[track], lane);
            for (size_t i = 0; i < times.size(); ++i) {
                if (std::fabs(times[i] - time) <= 5e-4) {
                    out.push_back({static_cast<uint32_t>(track), lane, i});
                    found = true;
                }
            }
        }
        if (!found) {
            error = "track " + std::to_string(track) + " has no key at " + std::to_string(time);
            return false;
        }
    }
    return true;
}

Json KeysJson(const AnimationAsset& asset, const std::vector<AnimationEdit::KeyRef>& keys)
{
    Json out = Json::array();
    for (const auto& k : keys) {
        if (k.track >= asset.tracks.size()) continue;
        const auto times = AnimationEdit::LaneTimes(asset.tracks[k.track], k.lane);
        if (k.index < times.size()) out.push_back({{"track", k.track}, {"lane", k.lane}, {"time", times[k.index]}});
    }
    return out;
}

Json KeyListSchema()
{
    Json properties = {{"track", {{"type", "integer"}}}, {"time", {{"type", "number"}}}, {"lane", {{"type", "integer"}}}};
    Json item = {{"type", "object"}, {"properties", properties}};
    return {{"type", "array"}, {"items", item}};
}

// Runs an edit on an open target and commits it as one step.
ToolOutcome EditTarget(ToolContext& context, const Json& arguments, const char* label,
                       const std::function<bool(AnimationAsset&, Json&, std::string&)>& fn)
{
    Target target;
    ToolResult failure;
    if (!OpenTarget(context, arguments, target, failure)) return failure;
    Json result = TargetJson(target);
    std::string error;
    if (!fn(target.asset, result, error)) return ToolResult::Failure(ErrorCode::InvalidArguments, error);
    if (!CommitTarget(context, target, label, failure)) return failure;
    return ToolResult::Success(std::move(result));
}
} // namespace

void RegisterAnimationAutomation(AutomationService& service)
{
    RegisterTool(service, "animation.list_properties",
        "List the properties animation can key (engine and game-module ones), optionally for one component.",
        ObjectSchema({{"component", {{"type", "string"}}}}),
        [](ToolContext&, const Json& arguments) -> ToolOutcome {
            const std::string component = arguments.value("component", std::string());
            Json list = Json::array();
            for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
                if (!component.empty() && p->component != component) continue;
                Json item = {{"property", p->component + "." + p->path}, {"displayName", p->displayName},
                             {"kind", KindName(p->kind)}, {"channels", ChannelCount(p->kind)}};
                if (!p->unit.empty()) item["unit"] = p->unit;
                if (p->hasRange) item["range"] = Json::array({p->minimum, p->maximum});
                list.push_back(std::move(item));
            }
            return ToolResult::Success({{"properties", std::move(list)}});
        }, false);

    RegisterTool(service, "animation.create",
        "Create an animation asset: a clip (.heanim, plays on the object it is placed on) or a sequence (.hesequence).",
        ObjectSchema({{"path", {{"type", "string"}}},
                      {"kind", {{"type", "string"}, {"enum", Json::array({"clip", "sequence"})}}},
                      {"duration", {{"type", "number"}}},
                      {"frameRate", {{"type", "number"}}}},
                     Json::array({"path"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Hephaestus::AssetManager* assets = context.Backend().Assets();
            if (!assets) return Failure(ErrorCode::ToolUnavailable, "No project assets");
            std::string error;
            const std::string input = arguments.value("path", std::string());
            const auto absolute = ResolveAssetPath(assets->GetProjectRoot(), assets->GetAssetRoot(), input, error);
            if (!absolute) return Failure(ErrorCode::InvalidArguments, error);
            const std::string ext = ToLowerAscii(absolute->extension().string());
            const bool sequence = arguments.value("kind", std::string(ext == ".hesequence" ? "sequence" : "clip")) == "sequence";
            if (ext != (sequence ? ".hesequence" : ".heanim")) {
                return Failure(ErrorCode::InvalidArguments, sequence ? "A sequence's path must end in .hesequence"
                                                                     : "A clip's path must end in .heanim");
            }
            std::error_code ec;
            if (std::filesystem::exists(*absolute, ec)) return Failure(ErrorCode::InvalidArguments, input + " already exists");
            AnimationAsset asset;
            asset.kind = sequence ? AnimationAssetKind::Sequence : AnimationAssetKind::Clip;
            asset.name = absolute->stem().string();
            asset.duration = std::max(0.0, arguments.value("duration", 5.0));
            asset.frameRate = std::max(1.0, arguments.value("frameRate", 30.0));
            std::filesystem::create_directories(absolute->parent_path(), ec);
            if (!SaveAnimationAsset(*absolute, asset, error)) return Failure(ErrorCode::InternalError, error);
            assets->Refresh();
            context.Backend().NotifyAssetChanged();
            return ToolResult::Success(
                {{"path", AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), absolute->generic_string())}});
        }, true);

    RegisterTool(service, "animation.get", "Read an animation asset, or an entity's Timeline sequence, as its saved JSON.",
        ObjectSchema(TargetProperties(Json::object())),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Target target;
            ToolResult failure;
            if (!OpenTarget(context, arguments, target, failure)) return failure;
            Json value = TargetJson(target);
            value["animation"] = Json::parse(WriteAnimationAsset(target.asset));
            return ToolResult::Success(std::move(value));
        }, false);

    RegisterTool(service, "animation.set_key",
        "Key a property at a time. The track (property, slot, child path) is created when missing; rotation is in "
        "degrees and new rotation tracks turn Smooth (shortest way) unless rotationMode is spin.",
        ObjectSchema(TargetProperties({{"property", {{"type", "string"}}},
                                       {"slot", {{"type", "integer"}, {"minimum", 0}}},
                                       {"child", {{"type", "string"}}},
                                       {"time", {{"type", "number"}}},
                                       {"value", Json::object()},
                                       {"interpolation", {{"type", "string"}, {"enum", Json::array({"constant", "linear", "cubic"})}}},
                                       {"rotationMode", {{"type", "string"}, {"enum", Json::array({"smooth", "spin"})}}}}),
                     Json::array({"property", "time", "value"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Target target;
            ToolResult failure;
            if (!OpenTarget(context, arguments, target, failure)) return failure;
            const std::string name = arguments.value("property", std::string());
            const AnimatableProperty* property = AnimatablePropertyRegistry::Instance().Find(name);
            if (!property) return Failure(ErrorCode::InvalidArguments, "Unknown property '" + name + "' (see animation.list_properties)");
            if (!arguments.contains("time") || !arguments["time"].is_number()) return Failure(ErrorCode::InvalidArguments, "A time is required");
            const double time = std::max(0.0, arguments["time"].get<double>());
            const uint32_t slot = arguments.value("slot", 0u);
            if (slot >= target.asset.SlotCount()) {
                return Failure(ErrorCode::InvalidArguments, "Slot " + std::to_string(slot) + " does not exist (bind it with sequence.bind)");
            }
            AnimValue value{};
            std::string text;
            if (!arguments.contains("value") || !ReadValue(arguments["value"], *property, value, text)) {
                return Failure(ErrorCode::InvalidArguments, std::string("The value must be a ") + KindName(property->kind) +
                                                                " (" + std::to_string(ChannelCount(property->kind)) + " numbers)");
            }
            std::string error;
            std::optional<RotationMode> mode;
            if (arguments.contains("rotationMode")) mode = arguments.value("rotationMode", std::string()) == "spin" ? RotationMode::Spin : RotationMode::Smooth;
            const auto keyed = AnimationEdit::KeyProperty(target.asset, slot, arguments.value("child", std::string()), name, time,
                                                          value, text, ParseInterpolation(arguments), error, mode);
            if (!keyed) return Failure(ErrorCode::InvalidArguments, error);
            const size_t index = keyed->track;
            value = keyed->value;
            if (!CommitTarget(context, target, "Set Animation Key", failure)) return failure;
            Json result = TargetJson(target);
            result["track"] = index;
            Json keyedJson = Json::array();
            for (int c = 0; c < std::max(1, ChannelCount(property->kind)); ++c) keyedJson.push_back(value[c]);
            result["value"] = property->kind == AnimValueKind::String ? Json(text) : std::move(keyedJson);
            return ToolResult::Success(std::move(result));
        }, true);

    RegisterTool(service, "animation.remove_key", "Remove the keys of a track at a time (all channels).",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}, {"minimum", 0}}}, {"time", {{"type", "number"}}}}),
                     Json::array({"track", "time"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Target target;
            ToolResult failure;
            if (!OpenTarget(context, arguments, target, failure)) return failure;
            const size_t index = arguments.value("track", size_t{0});
            if (index >= target.asset.tracks.size()) return Failure(ErrorCode::InvalidArguments, "No such track");
            const double time = arguments.value("time", 0.0);
            AnimationTrack& track = target.asset.tracks[index];
            size_t removed = 0;
            auto near = [time](double t) { return std::fabs(t - time) <= 5e-4; };
            for (AnimationCurve& curve : track.curves) {
                for (size_t k = curve.keys.size(); k-- > 0;) {
                    if (near(curve.keys[k].time)) {
                        curve.RemoveKey(k);
                        ++removed;
                    }
                }
            }
            auto erase = [&](auto& keys) {
                const size_t before = keys.size();
                keys.erase(std::remove_if(keys.begin(), keys.end(), [&](const auto& k) { return near(k.time); }), keys.end());
                removed += before - keys.size();
            };
            erase(track.discrete);
            erase(track.events);
            erase(track.effects);
            erase(track.clips);
            if (removed == 0) return Failure(ErrorCode::InvalidArguments, "The track has no key at that time");
            if (!CommitTarget(context, target, "Remove Animation Key", failure)) return failure;
            Json result = TargetJson(target);
            result["removed"] = removed;
            return ToolResult::Success(std::move(result));
        }, true);

    RegisterTool(service, "sequence.bind",
        "Bind a sequence slot (by name; created when missing) to an entity in the open scene. The entity gets a stable "
        "id, so the binding survives renames, reparenting and reloads.",
        ObjectSchema(TargetProperties({{"slot", {{"type", "string"}}}, {"target", {{"type", "string"}}}}),
                     Json::array({"slot", "target"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Target target;
            ToolResult failure;
            if (!OpenTarget(context, arguments, target, failure)) return failure;
            if (target.asset.kind != AnimationAssetKind::Sequence) {
                return Failure(ErrorCode::InvalidArguments, "Only sequences have slots; a clip plays on the object it is placed on");
            }
            const auto bound = ResolveEntity(context, Json{{"entity", arguments.value("target", std::string())}}, failure);
            if (!bound) return failure;
            Scene& scene = *bound->scene;
            Entity entity(bound->handle, &scene);
            std::string path;
            for (Entity e = entity; e; e = scene.GetParent(e)) {
                const std::string name = e.HasComponent<TagComponent>() ? e.GetComponent<TagComponent>().tag : std::string();
                path = path.empty() ? name : name + "/" + path;
            }
            const std::string slotName = arguments.value("slot", std::string());
            size_t index = target.asset.bindings.size();
            for (size_t i = 0; i < target.asset.bindings.size(); ++i) {
                if (target.asset.bindings[i].name == slotName) index = i;
            }
            if (index == target.asset.bindings.size()) target.asset.bindings.push_back({slotName});
            if (!BeginMutation(context, "Bind Sequence Slot", failure)) return failure;
            const uint64_t stableId = scene.EnsureStableId(entity);
            context.Backend().CompleteEditorMutation(true);
            BindingSlot& slot = target.asset.bindings[index];
            slot.stableId = stableId;
            slot.path = path;
            slot.self = target.scene && bound->handle == target.owner;
            if (!CommitTarget(context, target, "Bind Sequence Slot", failure)) return failure;
            Json result = TargetJson(target);
            result["slot"] = index;
            result["stableId"] = std::to_string(stableId);
            result["bindingPath"] = path;
            return ToolResult::Success(std::move(result));
        }, true);

    RegisterTool(service, "sequence.evaluate",
        "Pose the open scene as an entity's Timeline is at a time, as scrubbing does; no events fire. Undo restores "
        "the scene.",
        ObjectSchema({{"entity", {{"type", "string"}}}, {"time", {{"type", "number"}}}}, Json::array({"entity", "time"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            const auto resolved = ResolveEntity(context, arguments, failure);
            if (!resolved) return failure;
            auto* timeline = resolved->scene->GetRegistry().try_get<TimelineComponent>(resolved->handle);
            if (!timeline) return Failure(ErrorCode::InvalidArguments, "The entity has no Timeline component");
            const float time = std::clamp(arguments.value("time", 0.0f), 0.0f, std::max(0.0f, timeline->duration));
            if (!BeginMutation(context, "Scrub Timeline", failure)) return failure;
            Timeline::Evaluate(*resolved->scene, Entity(resolved->handle, resolved->scene), *timeline, time);
            context.Backend().CompleteEditorMutation(true);
            return ToolResult::Success({{"time", time}});
        }, true);

    RegisterTool(service, "animation.move_keys",
        "Move keys in time (and curve keys in value), or retime them by a factor about a pivot, as dragging and "
        "Alt+dragging in the Dope Sheet do. Keys landing on another key replace it.",
        ObjectSchema(TargetProperties({{"keys", KeyListSchema()}, {"deltaTime", {{"type", "number"}}}, {"deltaValue", {{"type", "number"}}},
                                       {"scale", {{"type", "number"}}}, {"pivot", {{"type", "number"}}}}),
                     Json::array({"keys"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Move keys", [&](AnimationAsset& asset, Json& result, std::string& error) {
                std::vector<AnimationEdit::KeyRef> keys;
                if (!ResolveKeys(asset, arguments["keys"], keys, error)) return false;
                std::vector<AnimationEdit::KeyRef> moved;
                if (arguments.contains("scale")) {
                    moved = AnimationEdit::ScaleKeys(asset, keys, arguments.value("pivot", 0.0), arguments["scale"].get<double>());
                } else {
                    moved = AnimationEdit::MoveKeys(asset, keys, arguments.value("deltaTime", 0.0), arguments.value("deltaValue", 0.0f));
                }
                result["keys"] = KeysJson(asset, moved);
                return true;
            });
        }, true);

    RegisterTool(service, "animation.set_key_shape",
        "Set how keys move on: interpolation (constant, linear, cubic), tangent mode (auto, autoClamped, user, "
        "broken), slopes and handle weights; or a curve's extrapolation before and after its keys.",
        ObjectSchema(TargetProperties({{"keys", KeyListSchema()},
                                       {"interpolation", {{"type", "string"}, {"enum", Json::array({"constant", "linear", "cubic"})}}},
                                       {"tangent", {{"type", "string"}, {"enum", Json::array({"auto", "autoClamped", "user", "broken"})}}},
                                       {"inSlope", {{"type", "number"}}}, {"outSlope", {{"type", "number"}}},
                                       {"inWeight", {{"type", "number"}}}, {"outWeight", {{"type", "number"}}},
                                       {"weighted", {{"type", "boolean"}}},
                                       {"pre", {{"type", "string"}}}, {"post", {{"type", "string"}}}}),
                     Json::array({"keys"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Key shape", [&](AnimationAsset& asset, Json& result, std::string& error) {
                std::vector<AnimationEdit::KeyRef> keys;
                if (!ResolveKeys(asset, arguments["keys"], keys, error)) return false;
                if (arguments.contains("interpolation")) AnimationEdit::SetInterpolation(asset, keys, ParseInterpolation(arguments));
                if (arguments.contains("tangent")) {
                    const std::string t = arguments["tangent"].get<std::string>();
                    AnimationEdit::SetTangentMode(asset, keys, t == "auto" ? TangentMode::Auto : t == "user" ? TangentMode::User
                                                              : t == "broken" ? TangentMode::Broken : TangentMode::AutoClamped);
                }
                if (arguments.contains("weighted")) AnimationEdit::SetWeighted(asset, keys, arguments["weighted"].get<bool>());
                if (arguments.contains("inSlope") || arguments.contains("outSlope") || arguments.contains("inWeight") || arguments.contains("outWeight")) {
                    for (const auto& k : keys) {
                        if (!AnimationEdit::IsCurveLane(asset.tracks[k.track], k.lane)) continue;
                        const CurveKey& key = asset.tracks[k.track].curves[k.lane].keys[k.index];
                        std::optional<float> inW, outW;
                        if (arguments.contains("inWeight")) inW = arguments["inWeight"].get<float>();
                        if (arguments.contains("outWeight")) outW = arguments["outWeight"].get<float>();
                        AnimationEdit::SetTangents(asset, k, arguments.value("inSlope", key.inSlope), arguments.value("outSlope", key.outSlope), inW, outW);
                    }
                }
                auto extrapolation = [](const std::string& name) {
                    return name == "linear" ? Extrapolation::Linear : name == "cycle" ? Extrapolation::Cycle
                         : name == "cycleWithOffset" ? Extrapolation::CycleWithOffset : name == "pingPong" ? Extrapolation::PingPong
                                                                                                         : Extrapolation::Constant;
                };
                if (arguments.contains("pre") || arguments.contains("post")) {
                    for (const auto& k : keys) {
                        AnimationEdit::SetExtrapolation(asset, k.track, k.lane,
                                                        arguments.contains("pre") ? std::optional(extrapolation(arguments["pre"])) : std::nullopt,
                                                        arguments.contains("post") ? std::optional(extrapolation(arguments["post"])) : std::nullopt);
                    }
                }
                result["keys"] = KeysJson(asset, keys);
                return true;
            });
        }, true);

    RegisterTool(service, "animation.copy_keys",
        "Copy keys and paste them at a time, on the same tracks or starting at another track (copy and paste).",
        ObjectSchema(TargetProperties({{"keys", KeyListSchema()}, {"time", {{"type", "number"}}}, {"targetTrack", {{"type", "integer"}}}}),
                     Json::array({"keys", "time"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Paste keys", [&](AnimationAsset& asset, Json& result, std::string& error) {
                std::vector<AnimationEdit::KeyRef> keys;
                if (!ResolveKeys(asset, arguments["keys"], keys, error)) return false;
                const auto clipboard = AnimationEdit::CopyKeys(asset, keys);
                std::optional<uint32_t> target;
                if (arguments.contains("targetTrack")) target = arguments["targetTrack"].get<uint32_t>();
                const auto pasted = AnimationEdit::PasteKeys(asset, clipboard, arguments["time"].get<double>(), target);
                result["keys"] = KeysJson(asset, pasted);
                return !pasted.empty() || (error = "nothing was pasted", false);
            });
        }, true);

    RegisterTool(service, "animation.delete_keys", "Delete keys.",
        ObjectSchema(TargetProperties({{"keys", KeyListSchema()}}), Json::array({"keys"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Delete keys", [&](AnimationAsset& asset, Json& result, std::string& error) {
                std::vector<AnimationEdit::KeyRef> keys;
                if (!ResolveKeys(asset, arguments["keys"], keys, error)) return false;
                AnimationEdit::DeleteKeys(asset, keys);
                result["deleted"] = keys.size();
                return true;
            });
        }, true);

    RegisterTool(service, "animation.reduce_keys",
        "Remove keys a curve does not need, keeping its shape within a tolerance (default 0.5% of its range).",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"tolerance", {{"type", "number"}}}}), Json::array({"track"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Reduce keys", [&](AnimationAsset& asset, Json& result, std::string& error) {
                const size_t track = arguments.value("track", size_t{0});
                if (track >= asset.tracks.size()) return (error = "no such track", false);
                size_t removed = 0;
                for (int lane : AnimationEdit::Lanes(asset.tracks[track])) {
                    if (!AnimationEdit::IsCurveLane(asset.tracks[track], lane)) continue;
                    AnimationCurve& curve = asset.tracks[track].curves[lane];
                    float lo = 1e30f, hi = -1e30f;
                    for (const CurveKey& k : curve.keys) {
                        lo = std::min(lo, k.value);
                        hi = std::max(hi, k.value);
                    }
                    removed += AnimationEdit::ReduceKeys(curve, arguments.value("tolerance", std::max(1e-4f, (hi - lo) * 0.005f)));
                }
                result["removed"] = removed;
                return true;
            });
        }, true);

    RegisterTool(service, "animation.set_track",
        "Change a track: mute, solo, lock, colour (0xRRGGBB), group, name, rotation mode (smooth or spin), faceTravel "
        "(a Transform.position track turns its object to face the way it moves), or delete it.",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"muted", {{"type", "boolean"}}}, {"solo", {{"type", "boolean"}}},
                                       {"locked", {{"type", "boolean"}}}, {"colour", {{"type", "integer"}}}, {"group", {{"type", "string"}}},
                                       {"name", {{"type", "string"}}},
                                       {"rotationMode", {{"type", "string"}, {"enum", Json::array({"smooth", "spin"})}}},
                                       {"faceTravel", {{"type", "boolean"}}}, {"delete", {{"type", "boolean"}}}}),
                     Json::array({"track"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Edit track", [&](AnimationAsset& asset, Json& result, std::string& error) {
                const size_t index = arguments.value("track", size_t{0});
                if (index >= asset.tracks.size()) return (error = "no such track", false);
                if (arguments.value("delete", false)) {
                    AnimationEdit::RemoveTrack(asset, static_cast<uint32_t>(index));
                    result["deleted"] = true;
                    return true;
                }
                AnimationTrack& t = asset.tracks[index];
                t.muted = arguments.value("muted", t.muted);
                t.solo = arguments.value("solo", t.solo);
                t.locked = arguments.value("locked", t.locked);
                t.colour = arguments.value("colour", t.colour);
                t.group = arguments.value("group", t.group);
                t.name = arguments.value("name", t.name);
                if (arguments.contains("rotationMode")) t.rotationMode = arguments["rotationMode"] == "spin" ? RotationMode::Spin : RotationMode::Smooth;
                if (arguments.contains("faceTravel")) {
                    if (t.kind != AnimationTrackKind::Property || t.property != "Transform.position") {
                        return (error = "faceTravel is for Transform.position tracks", false);
                    }
                    t.faceTravel = arguments.value("faceTravel", false);
                }
                result["track"] = index;
                return true;
            });
        }, true);

    RegisterTool(service, "animation.set_layer",
        "Add, change or remove a layer: a clip played over the tracks with override or additive blending, a weight "
        "(keyed at a time), a start offset and an optional property mask. Omit layer to add one.",
        ObjectSchema(TargetProperties({{"layer", {{"type", "integer"}}}, {"remove", {{"type", "boolean"}}}, {"name", {{"type", "string"}}},
                                       {"clipAsset", {{"type", "string"}}}, {"fromTracks", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                                       {"slot", {{"type", "integer"}}},
                                       {"blend", {{"type", "string"}, {"enum", Json::array({"override", "additive"})}}},
                                       {"weight", {{"type", "number"}}}, {"weightTime", {{"type", "number"}}}, {"offset", {{"type", "number"}}},
                                       {"properties", {{"type", "array"}, {"items", {{"type", "string"}}}}}, {"muted", {{"type", "boolean"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Edit layer", [&](AnimationAsset& asset, Json& result, std::string& error) {
                size_t index = asset.layers.size();
                if (arguments.contains("layer")) {
                    index = arguments["layer"].get<size_t>();
                    if (index >= asset.layers.size()) return (error = "no such layer", false);
                    if (arguments.value("remove", false)) {
                        asset.layers.erase(asset.layers.begin() + static_cast<std::ptrdiff_t>(index));
                        result["removed"] = true;
                        return true;
                    }
                } else {
                    AnimationLayer layer;
                    if (arguments.contains("fromTracks")) {
                        // Moves tracks of one object into the layer's own clip.
                        auto clip = std::make_shared<AnimationAsset>();
                        std::vector<size_t> tracks = arguments["fromTracks"].get<std::vector<size_t>>();
                        std::sort(tracks.begin(), tracks.end());
                        for (size_t t : tracks) {
                            if (t >= asset.tracks.size() || asset.tracks[t].slot != asset.tracks[tracks.front()].slot) {
                                return (error = "fromTracks must be tracks of one object", false);
                            }
                            AnimationTrack track = asset.tracks[t];
                            layer.slot = track.slot;
                            track.slot = 0;
                            clip->tracks.push_back(track);
                        }
                        for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) asset.tracks.erase(asset.tracks.begin() + static_cast<std::ptrdiff_t>(*it));
                        layer.clip = clip;
                        layer.blend = LayerBlend::Additive;
                    }
                    asset.layers.push_back(layer);
                }
                AnimationLayer& l = asset.layers[index];
                l.name = arguments.value("name", l.name);
                l.clipPath = arguments.value("clipAsset", l.clipPath);
                l.slot = arguments.value("slot", l.slot);
                if (l.slot >= asset.SlotCount()) return (error = "no such slot", false);
                if (arguments.contains("blend")) l.blend = arguments["blend"] == "additive" ? LayerBlend::Additive : LayerBlend::Override;
                if (arguments.contains("weight")) l.weight.SetKey(arguments.value("weightTime", 0.0), arguments["weight"].get<float>());
                l.offset = arguments.value("offset", l.offset);
                if (arguments.contains("properties")) l.properties = arguments["properties"].get<std::vector<std::string>>();
                l.muted = arguments.value("muted", l.muted);
                result["layer"] = index;
                return true;
            });
        }, true);

    RegisterTool(service, "animation.quick_animate",
        "Quick Animate an entity (flyBy, orbit, spin, bob, pulse, fade, flicker): ordinary keys added to a Timeline's "
        "sequence, made on the entity when it has none.",
        ObjectSchema({{"entity", {{"type", "string"}}}, {"timeline", {{"type", "string"}}},
                      {"kind", {{"type", "string"}, {"enum", Json::array({"flyBy", "orbit", "spin", "bob", "pulse", "fade", "flicker"})}}},
                      {"start", {{"type", "number"}}}, {"duration", {{"type", "number"}}}, {"amount", {{"type", "number"}}}},
                     Json::array({"entity", "kind"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            const auto subject = ResolveEntity(context, arguments, failure);
            if (!subject) return failure;
            Json ownerArgs = {{"entity", arguments.value("timeline", arguments["entity"].get<std::string>())}};
            const auto owner = ResolveEntity(context, ownerArgs, failure);
            if (!owner) return failure;
            Scene& scene = *subject->scene;
            if (!BeginMutation(context, "Quick Animate", failure)) return failure;
            auto& reg = scene.GetRegistry();
            if (!reg.all_of<TimelineComponent>(owner->handle)) reg.emplace<TimelineComponent>(owner->handle);
            auto& timeline = reg.get<TimelineComponent>(owner->handle);
            const std::string kindName = arguments.value("kind", std::string());
            const AnimationEdit::QuickAnimation kind = kindName == "flyBy" ? AnimationEdit::QuickAnimation::FlyBy
                : kindName == "orbit" ? AnimationEdit::QuickAnimation::Orbit : kindName == "spin" ? AnimationEdit::QuickAnimation::Spin
                : kindName == "bob" ? AnimationEdit::QuickAnimation::Bob : kindName == "pulse" ? AnimationEdit::QuickAnimation::Pulse
                : kindName == "fade" ? AnimationEdit::QuickAnimation::Fade : AnimationEdit::QuickAnimation::Flicker;
            AnimationEdit::QuickAnimateOptions options;
            options.start = arguments.value("start", 0.0);
            options.duration = arguments.value("duration", 4.0);
            options.amount = arguments.value("amount", 1.0f);
            std::string error;
            AnimationAsset edited = timeline.sequence;
            edited.kind = AnimationAssetKind::Sequence;
            const uint32_t slot = AnimationEdit::BindEntity(edited, scene, Entity(subject->handle, &scene), Entity(owner->handle, &scene));
            if (!AnimationEdit::QuickAnimate(edited, slot, Entity(subject->handle, &scene), kind, options, error)) {
                context.Backend().CompleteEditorMutation(false);
                return Failure(ErrorCode::InvalidArguments, error);
            }
            timeline.sequence = std::move(edited);
            timeline.duration = std::max(timeline.duration, static_cast<float>(options.start + options.duration));
            timeline.compiledValid = false;
            context.Backend().CompleteEditorMutation(true);
            return ToolResult::Success({{"tracks", timeline.sequence.tracks.size()}, {"slot", slot}});
        }, true);

    RegisterTool(service, "animation.edit_time",
        "Ripple and trim: insert time at a point (later keys and markers move later), remove a span (later ones close "
        "the gap), or trim tracks to a span (keyed at its ends so the motion inside is unchanged).",
        ObjectSchema(TargetProperties({{"operation", {{"type", "string"}, {"enum", Json::array({"insert", "remove", "trim"})}}},
                                       {"from", {{"type", "number"}}}, {"to", {{"type", "number"}}}, {"amount", {{"type", "number"}}},
                                       {"tracks", {{"type", "array"}, {"items", {{"type", "integer"}}}}}}),
                     Json::array({"operation", "from"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Edit time", [&](AnimationAsset& asset, Json& result, std::string& error) {
                const std::string op = arguments.value("operation", std::string());
                const double from = arguments.value("from", 0.0);
                if (op == "insert") {
                    AnimationEdit::InsertTime(asset, from, arguments.value("amount", 1.0));
                } else if (op == "remove") {
                    AnimationEdit::RemoveTime(asset, from, arguments.value("to", from + arguments.value("amount", 1.0)));
                } else {
                    if (!arguments.contains("to") || !arguments.contains("tracks")) return (error = "trim needs to and tracks", false);
                    AnimationEdit::TrimTracks(asset, arguments["tracks"].get<std::vector<uint32_t>>(), from, arguments["to"].get<double>());
                }
                result["duration"] = asset.duration;
                return true;
            });
        }, true);

    RegisterTool(service, "animation.set_markers",
        "Add a marker, remove the one at a time, or set the playback range the editor previews and loops.",
        ObjectSchema(TargetProperties({{"addAt", {{"type", "number"}}}, {"name", {{"type", "string"}}}, {"removeAt", {{"type", "number"}}},
                                       {"rangeStart", {{"type", "number"}}}, {"rangeEnd", {{"type", "number"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Markers", [&](AnimationAsset& asset, Json& result, std::string&) {
                if (arguments.contains("addAt")) asset.markers.push_back({arguments["addAt"].get<double>(), arguments.value("name", std::string("Marker"))});
                if (arguments.contains("removeAt")) {
                    const double t = arguments["removeAt"].get<double>();
                    asset.markers.erase(std::remove_if(asset.markers.begin(), asset.markers.end(),
                                                       [t](const AnimationMarker& m) { return std::fabs(m.time - t) <= 5e-4; }),
                                        asset.markers.end());
                }
                std::sort(asset.markers.begin(), asset.markers.end(), [](const AnimationMarker& a, const AnimationMarker& b) { return a.time < b.time; });
                asset.rangeStart = arguments.value("rangeStart", asset.rangeStart);
                asset.rangeEnd = arguments.value("rangeEnd", asset.rangeEnd);
                Json markers = Json::array();
                for (const AnimationMarker& m : asset.markers) markers.push_back({{"time", m.time}, {"name", m.name}});
                result["markers"] = std::move(markers);
                result["range"] = Json::array({asset.rangeStart, asset.rangeEnd});
                return true;
            });
        }, true);

    RegisterTool(service, "animation.set_section",
        "Clip sections (reusable clips placed in time on an object): add one (slot, clipAsset, time, optional "
        "length), or change one (track and index): move (time), trim (length, clipIn), retime (speed), repeat, "
        "blendIn, blendOut, weight, blend (override or additive), name, muted, split (at a time) or remove.",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"index", {{"type", "integer"}}}, {"slot", {{"type", "integer"}}},
                                       {"clipAsset", {{"type", "string"}}}, {"time", {{"type", "number"}}}, {"length", {{"type", "number"}}},
                                       {"clipIn", {{"type", "number"}}}, {"speed", {{"type", "number"}}}, {"repeat", {{"type", "boolean"}}},
                                       {"blendIn", {{"type", "number"}}}, {"blendOut", {{"type", "number"}}}, {"weight", {{"type", "number"}}},
                                       {"blend", {{"type", "string"}, {"enum", Json::array({"override", "additive"})}}},
                                       {"name", {{"type", "string"}}}, {"muted", {{"type", "boolean"}}}, {"split", {{"type", "number"}}},
                                       {"remove", {{"type", "boolean"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Clip section", [&](AnimationAsset& asset, Json& result, std::string& error) {
                uint32_t track = 0;
                size_t index = 0;
                if (!arguments.contains("track")) {
                    if (!arguments.contains("clipAsset")) return (error = "give track and index, or clipAsset to add one", false);
                    const uint32_t slot = arguments.value("slot", 0u);
                    if (slot >= asset.SlotCount()) return (error = "no such slot", false);
                    AnimationSection section;
                    section.clipPath = arguments["clipAsset"].get<std::string>();
                    section.time = arguments.value("time", 0.0);
                    section.length = arguments.value("length", 0.0);
                    std::tie(track, index) = AnimationEdit::AddSection(asset, slot, std::move(section));
                } else {
                    track = arguments["track"].get<uint32_t>();
                    index = arguments.value("index", size_t{0});
                    if (track >= asset.tracks.size() || index >= asset.tracks[track].sections.size()) return (error = "no such section", false);
                }
                auto& sections = asset.tracks[track].sections;
                if (arguments.value("remove", false)) {
                    sections.erase(sections.begin() + static_cast<std::ptrdiff_t>(index));
                    result["removed"] = true;
                    return true;
                }
                if (arguments.contains("split")) {
                    if (!AnimationEdit::SplitSection(asset, track, index, arguments["split"].get<double>())) {
                        return (error = "the split time is not inside the section", false);
                    }
                    result["track"] = track;
                    result["sections"] = sections.size();
                    return true;
                }
                AnimationSection& s = sections[index];
                if (arguments.contains("track")) s.time = arguments.value("time", s.time);
                if (arguments.contains("track") && arguments.contains("length")) s.length = std::max(1e-3, arguments["length"].get<double>());
                s.clipIn = std::max(0.0, arguments.value("clipIn", s.clipIn));
                s.speed = std::max(0.01, arguments.value("speed", s.speed));
                s.repeat = arguments.value("repeat", s.repeat);
                s.blendIn = std::max(0.0, arguments.value("blendIn", s.blendIn));
                s.blendOut = std::max(0.0, arguments.value("blendOut", s.blendOut));
                s.weight = std::clamp(arguments.value("weight", s.weight), 0.0f, 1.0f);
                if (arguments.contains("blend")) s.blend = arguments["blend"] == "additive" ? LayerBlend::Additive : LayerBlend::Override;
                s.name = arguments.value("name", s.name);
                s.muted = arguments.value("muted", s.muted);
                std::stable_sort(sections.begin(), sections.end(), [](const AnimationSection& a, const AnimationSection& b) { return a.time < b.time; });
                result["track"] = track;
                result["sections"] = sections.size();
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.set_cut",
        "Camera cuts: add one (camera: the slot of a bound camera, time, optional blend seconds from the last view), or "
        "change one (track and index): time, camera, blend, or remove.",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"index", {{"type", "integer"}}}, {"camera", {{"type", "integer"}}},
                                       {"time", {{"type", "number"}}}, {"blend", {{"type", "number"}}}, {"remove", {{"type", "boolean"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Camera cut", [&](AnimationAsset& asset, Json& result, std::string& error) {
                uint32_t track = 0;
                size_t index = 0;
                if (!arguments.contains("track")) {
                    if (!arguments.contains("camera")) return (error = "give track and index, or camera to add a cut", false);
                    track = AnimationEdit::FindOrAddTrack(asset, AnimationTrackKind::CameraCut, 0, {}, {});
                    asset.tracks[track].cuts.push_back({arguments.value("time", 0.0), 0u, 0.0});
                    index = asset.tracks[track].cuts.size() - 1;
                } else {
                    track = arguments["track"].get<uint32_t>();
                    index = arguments.value("index", size_t{0});
                    if (track >= asset.tracks.size() || index >= asset.tracks[track].cuts.size()) return (error = "no such cut", false);
                }
                auto& cuts = asset.tracks[track].cuts;
                if (arguments.value("remove", false)) {
                    cuts.erase(cuts.begin() + static_cast<std::ptrdiff_t>(index));
                    result["removed"] = true;
                    return true;
                }
                CameraCutKey& cut = cuts[index];
                if (arguments.contains("time")) cut.time = std::max(0.0, arguments["time"].get<double>());
                if (arguments.contains("camera")) cut.camera = arguments["camera"].get<uint32_t>();
                if (arguments.contains("blend")) cut.blend = std::max(0.0, arguments["blend"].get<double>());
                if (cut.camera >= asset.SlotCount()) return (error = "camera must be the slot of a bound camera", false);
                std::stable_sort(cuts.begin(), cuts.end(), [](const CameraCutKey& a, const CameraCutKey& b) { return a.time < b.time; });
                asset.duration = std::max(asset.duration, cuts.back().time);
                result["track"] = track;
                result["cuts"] = cuts.size();
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.set_audio",
        "Sounds in a sequence: add one (sound, time, optional length; it plays from trimIn), or change one (track and "
        "index): time, length, trimIn, volume, fadeIn, fadeOut, bus, master (the picture follows it), subtitle, "
        "speaker, muted, split (at a time) or remove. volumeKeys [[time, volume], ...] key the track's volume.",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"index", {{"type", "integer"}}}, {"sound", {{"type", "string"}}},
                                       {"time", {{"type", "number"}}}, {"length", {{"type", "number"}}}, {"trimIn", {{"type", "number"}}},
                                       {"volume", {{"type", "number"}}}, {"fadeIn", {{"type", "number"}}}, {"fadeOut", {{"type", "number"}}},
                                       {"bus", {{"type", "string"}}}, {"master", {{"type", "boolean"}}}, {"subtitle", {{"type", "string"}}},
                                       {"speaker", {{"type", "string"}}}, {"muted", {{"type", "boolean"}}}, {"split", {{"type", "number"}}},
                                       {"remove", {{"type", "boolean"}}}, {"volumeKeys", {{"type", "array"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Sequence sound", [&](AnimationAsset& asset, Json& result, std::string& error) {
                uint32_t track = 0;
                size_t index = 0;
                if (!arguments.contains("track")) {
                    if (!arguments.contains("sound")) return (error = "give track and index, or sound to add one", false);
                    track = AnimationEdit::FindOrAddTrack(asset, AnimationTrackKind::Audio, 0, {}, {});
                    AudioSection section;
                    section.sound = arguments["sound"].get<std::string>();
                    double length = 0.0;
                    std::vector<float> peaks;
                    AudioEngine::ReadWaveform(AnimationLibrary::Resolve(section.sound), 0.05, peaks, length);
                    section.length = length > 0.0 ? length : 5.0;
                    asset.tracks[track].audio.push_back(section);
                    index = asset.tracks[track].audio.size() - 1;
                } else {
                    track = arguments["track"].get<uint32_t>();
                    index = arguments.value("index", size_t{0});
                    if (track >= asset.tracks.size() || index >= asset.tracks[track].audio.size()) return (error = "no such sound", false);
                }
                AnimationTrack& t = asset.tracks[track];
                if (arguments.value("remove", false)) {
                    t.audio.erase(t.audio.begin() + static_cast<std::ptrdiff_t>(index));
                    result["removed"] = true;
                    return true;
                }
                AudioSection& a = t.audio[index];
                if (arguments.contains("time")) a.time = std::max(0.0, arguments["time"].get<double>());
                if (arguments.contains("length")) a.length = std::max(1e-3, arguments["length"].get<double>());
                if (arguments.contains("trimIn")) a.trimIn = std::max(0.0, arguments["trimIn"].get<double>());
                if (arguments.contains("volume")) a.volume = std::max(0.0f, arguments["volume"].get<float>());
                if (arguments.contains("fadeIn")) a.fadeIn = std::max(0.0, arguments["fadeIn"].get<double>());
                if (arguments.contains("fadeOut")) a.fadeOut = std::max(0.0, arguments["fadeOut"].get<double>());
                if (arguments.contains("bus")) a.bus = arguments["bus"].get<std::string>();
                if (arguments.contains("master")) a.master = arguments["master"].get<bool>();
                if (arguments.contains("subtitle")) a.subtitle = arguments["subtitle"].get<std::string>();
                if (arguments.contains("speaker")) a.speaker = arguments["speaker"].get<std::string>();
                if (arguments.contains("muted")) a.muted = arguments["muted"].get<bool>();
                if (arguments.contains("split")) {
                    const double at = arguments["split"].get<double>();
                    if (at <= a.time || at >= a.End()) return (error = "the split time is not inside the sound", false);
                    AudioSection second = a;
                    second.time = at;
                    second.length = a.End() - at;
                    second.trimIn = a.trimIn + (at - a.time);
                    second.fadeIn = 0.0;
                    a.length = at - a.time;
                    a.fadeOut = 0.0;
                    t.audio.insert(t.audio.begin() + static_cast<std::ptrdiff_t>(index) + 1, second);
                }
                if (arguments.contains("volumeKeys")) {
                    t.curves[0] = AnimationCurve{};
                    for (const Json& k : arguments["volumeKeys"]) {
                        if (k.is_array() && k.size() == 2) t.curves[0].SetKey(k[0].get<double>(), k[1].get<float>(), CurveInterpolation::Linear);
                    }
                }
                std::stable_sort(t.audio.begin(), t.audio.end(), [](const AudioSection& x, const AudioSection& y) { return x.time < y.time; });
                for (const AudioSection& x : t.audio) asset.duration = std::max(asset.duration, x.End());
                result["track"] = track;
                result["sounds"] = t.audio.size();
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.set_title",
        "Titles on screen: add one (text, time, optional length and style), or change one (track and index): text, "
        "time, length, style (title, subtitle, credits, lowerThird, caption), x and y (0..1, -1 uses the style's), "
        "size (points at 1080 lines, 0 uses the style's), colour (0xRRGGBBAA), fadeIn, fadeOut, muted or remove.",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"index", {{"type", "integer"}}}, {"text", {{"type", "string"}}},
                                       {"time", {{"type", "number"}}}, {"length", {{"type", "number"}}},
                                       {"style", {{"type", "string"}, {"enum", Json::array({"title", "subtitle", "credits", "lowerThird", "caption"})}}},
                                       {"x", {{"type", "number"}}}, {"y", {{"type", "number"}}}, {"size", {{"type", "number"}}},
                                       {"colour", {{"type", "integer"}}}, {"fadeIn", {{"type", "number"}}}, {"fadeOut", {{"type", "number"}}},
                                       {"muted", {{"type", "boolean"}}}, {"remove", {{"type", "boolean"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Title", [&](AnimationAsset& asset, Json& result, std::string& error) {
                uint32_t track = 0;
                size_t index = 0;
                if (!arguments.contains("track")) {
                    if (!arguments.contains("text")) return (error = "give track and index, or text to add one", false);
                    track = AnimationEdit::FindOrAddTrack(asset, AnimationTrackKind::Title, 0, {}, {});
                    asset.tracks[track].titles.push_back(TitleSection{});
                    index = asset.tracks[track].titles.size() - 1;
                } else {
                    track = arguments["track"].get<uint32_t>();
                    index = arguments.value("index", size_t{0});
                    if (track >= asset.tracks.size() || index >= asset.tracks[track].titles.size()) return (error = "no such title", false);
                }
                auto& titles = asset.tracks[track].titles;
                if (arguments.value("remove", false)) {
                    titles.erase(titles.begin() + static_cast<std::ptrdiff_t>(index));
                    result["removed"] = true;
                    return true;
                }
                TitleSection& t = titles[index];
                if (arguments.contains("text")) t.text = arguments["text"].get<std::string>();
                if (arguments.contains("time")) t.time = std::max(0.0, arguments["time"].get<double>());
                if (arguments.contains("length")) t.length = std::max(1e-3, arguments["length"].get<double>());
                if (arguments.contains("style") && !ParseTitleStyle(arguments["style"].get<std::string>(), t.style)) return (error = "unknown style", false);
                if (arguments.contains("x")) t.x = arguments["x"].get<float>();
                if (arguments.contains("y")) t.y = arguments["y"].get<float>();
                if (arguments.contains("size")) t.size = std::max(0.0f, arguments["size"].get<float>());
                if (arguments.contains("colour")) t.colour = arguments["colour"].get<uint32_t>();
                if (arguments.contains("fadeIn")) t.fadeIn = std::max(0.0, arguments["fadeIn"].get<double>());
                if (arguments.contains("fadeOut")) t.fadeOut = std::max(0.0, arguments["fadeOut"].get<double>());
                if (arguments.contains("muted")) t.muted = arguments["muted"].get<bool>();
                std::stable_sort(titles.begin(), titles.end(), [](const TitleSection& x, const TitleSection& y) { return x.time < y.time; });
                for (const TitleSection& x : titles) asset.duration = std::max(asset.duration, x.End());
                result["track"] = track;
                result["titles"] = titles.size();
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.set_shot",
        "Shots (sub-sequences, one playing at a time, each with its own tracks and cuts): add one (shot: a .hesequence, "
        "time, optional length), or change one (track and index): time, length, clipIn, speed, name, muted, takes "
        "(alternate .hesequence files), take (the index of the take to use), split or remove.",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"index", {{"type", "integer"}}}, {"shot", {{"type", "string"}}},
                                       {"time", {{"type", "number"}}}, {"length", {{"type", "number"}}}, {"clipIn", {{"type", "number"}}},
                                       {"speed", {{"type", "number"}}}, {"name", {{"type", "string"}}}, {"muted", {{"type", "boolean"}}},
                                       {"takes", {{"type", "array"}, {"items", {{"type", "string"}}}}}, {"take", {{"type", "integer"}}},
                                       {"split", {{"type", "number"}}}, {"remove", {{"type", "boolean"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Shot", [&](AnimationAsset& asset, Json& result, std::string& error) {
                uint32_t track = 0;
                size_t index = 0;
                if (!arguments.contains("track")) {
                    if (!arguments.contains("shot")) return (error = "give track and index, or shot to add one", false);
                    track = AnimationEdit::FindOrAddTrack(asset, AnimationTrackKind::Shots, 0, {}, {});
                    AnimationSection section;
                    section.clipPath = arguments["shot"].get<std::string>();
                    const auto shot = AnimationLibrary::Load(section.clipPath, &error);
                    if (!shot) return false;
                    if (shot->kind != AnimationAssetKind::Sequence) return (error = "a shot must be a sequence (.hesequence)", false);
                    section.length = std::max(shot->duration, 1e-3);
                    section.name = std::filesystem::path(section.clipPath).stem().string();
                    asset.tracks[track].sections.push_back(section);
                    index = asset.tracks[track].sections.size() - 1;
                } else {
                    track = arguments["track"].get<uint32_t>();
                    index = arguments.value("index", size_t{0});
                    if (track >= asset.tracks.size() || asset.tracks[track].kind != AnimationTrackKind::Shots ||
                        index >= asset.tracks[track].sections.size()) {
                        return (error = "no such shot", false);
                    }
                }
                auto& shots = asset.tracks[track].sections;
                if (arguments.value("remove", false)) {
                    shots.erase(shots.begin() + static_cast<std::ptrdiff_t>(index));
                    result["removed"] = true;
                    return true;
                }
                AnimationSection& s = shots[index];
                if (arguments.contains("time")) s.time = std::max(0.0, arguments["time"].get<double>());
                if (arguments.contains("length")) s.length = std::max(1e-3, arguments["length"].get<double>());
                if (arguments.contains("clipIn")) s.clipIn = std::max(0.0, arguments["clipIn"].get<double>());
                if (arguments.contains("speed")) s.speed = std::max(0.01, arguments["speed"].get<double>());
                if (arguments.contains("name")) s.name = arguments["name"].get<std::string>();
                if (arguments.contains("muted")) s.muted = arguments["muted"].get<bool>();
                if (arguments.contains("takes")) s.takes = arguments["takes"].get<std::vector<std::string>>();
                if (arguments.contains("take")) {
                    const size_t take = arguments["take"].get<size_t>();
                    if (take >= s.takes.size()) return (error = "no such take", false);
                    s.clipPath = s.takes[take];
                    s.clip.reset();
                }
                if (arguments.contains("split") && !AnimationEdit::SplitSection(asset, track, index, arguments["split"].get<double>())) {
                    return (error = "the split time is not inside the shot", false);
                }
                auto& sorted = asset.tracks[track].sections;
                std::stable_sort(sorted.begin(), sorted.end(), [](const AnimationSection& x, const AnimationSection& y) { return x.time < y.time; });
                for (const AnimationSection& x : sorted) asset.duration = std::max(asset.duration, x.End());
                result["track"] = track;
                result["shots"] = sorted.size();
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.set_cinematic",
        "Cinematic settings of a sequence: letterbox (picture shape, 0 for none), nextScene (loaded when it ends), "
        "skipScene (loaded when skipped). For an entity's Timeline also blockInput (players watch), skippable and "
        "startTrigger (the name of a trigger object that starts it).",
        ObjectSchema(TargetProperties({{"letterbox", {{"type", "number"}}}, {"nextScene", {{"type", "string"}}}, {"skipScene", {{"type", "string"}}},
                                       {"blockInput", {{"type", "boolean"}}}, {"skippable", {{"type", "boolean"}}},
                                       {"startTrigger", {{"type", "string"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Target target;
            ToolResult failure;
            if (!OpenTarget(context, arguments, target, failure)) return failure;
            if (arguments.contains("letterbox")) target.asset.letterbox = std::max(0.0f, arguments["letterbox"].get<float>());
            if (arguments.contains("nextScene")) target.asset.nextScene = arguments["nextScene"].get<std::string>();
            if (arguments.contains("skipScene")) target.asset.skipScene = arguments["skipScene"].get<std::string>();
            const bool timelineFields = arguments.contains("blockInput") || arguments.contains("skippable") || arguments.contains("startTrigger");
            if (timelineFields && target.file) return Failure(ErrorCode::InvalidArguments, "blockInput, skippable and startTrigger belong to an entity's Timeline");
            const bool committed = CommitTarget(context, target, "Cinematic settings", failure, [&](TimelineComponent& timeline) {
                if (arguments.contains("blockInput")) timeline.blockInput = arguments["blockInput"].get<bool>();
                if (arguments.contains("skippable")) timeline.skippable = arguments["skippable"].get<bool>();
                if (arguments.contains("startTrigger")) timeline.startTrigger = arguments["startTrigger"].get<std::string>();
            });
            if (!committed) return failure;
            Json result = TargetJson(target);
            result["letterbox"] = target.asset.letterbox;
            return ToolResult::Success(std::move(result));
        }, true);

    RegisterTool(service, "sequence.control",
        "Control a Timeline while the game plays: play (from time), pause, resume, seek (to time), skip (ends as "
        "watching would) or stop; with no action, report its state. Also reports what the cinematic shows: letterbox, "
        "titles and whether it holds input.",
        ObjectSchema({{"entity", {{"type", "string"}}},
                      {"action", {{"type", "string"}, {"enum", Json::array({"play", "pause", "resume", "seek", "skip", "stop"})}}},
                      {"time", {{"type", "number"}}}},
                     Json::array({"entity"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            const auto resolved = ResolveEntity(context, arguments, failure);
            if (!resolved) return failure;
            auto* timeline = resolved->scene->GetRegistry().try_get<TimelineComponent>(resolved->handle);
            if (!timeline) return Failure(ErrorCode::InvalidArguments, "The entity has no Timeline component");
            const std::string action = arguments.value("action", std::string());
            const float time = arguments.value("time", 0.0f);
            if (action == "play") Timeline::Play(*timeline, time);
            else if (action == "pause") Timeline::Pause(*timeline);
            else if (action == "resume") Timeline::Resume(*timeline);
            else if (action == "seek") Timeline::Seek(*timeline, time);
            else if (action == "skip") Timeline::Skip(*timeline);
            else if (action == "stop") Timeline::Stop(*timeline);
            Json result = {{"time", timeline->time}, {"playing", timeline->playing}, {"paused", timeline->paused}};
            if (const CinematicState* cinematic = GetCinematicState(*resolved->scene)) {
                Json titles = Json::array();
                for (const ActiveTitle& t : cinematic->titles) titles.push_back({{"text", t.text}, {"opacity", t.opacity}, {"speaker", t.speaker}});
                result["cinematic"] = {{"letterbox", cinematic->letterbox}, {"blockInput", cinematic->blockInput},
                                       {"skippable", cinematic->skippable}, {"titles", std::move(titles)}};
            }
            if (const CinematicCameraOverride* camera = GetCinematicCamera(*resolved->scene)) {
                const auto* tag = resolved->scene->GetRegistry().try_get<TagComponent>(camera->camera);
                result["camera"] = {{"name", tag ? tag->tag : std::string()}, {"blend", camera->weight}};
            }
            return ToolResult::Success(std::move(result));
        }, false);

    RegisterTool(service, "animation.set_modifier",
        "Curve modifiers (live motion over a track's keys): add one (type noise, oscillate, drift, stepped or spring, "
        "amount, frequency, phase, damping) to every keyed channel of a track or one lane, remove one by index, clear "
        "them, or bake them to keys (frameRate, default the asset's).",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"lane", {{"type", "integer"}}},
                                       {"type", {{"type", "string"}, {"enum", Json::array({"noise", "oscillate", "drift", "stepped", "spring"})}}},
                                       {"amount", {{"type", "number"}}}, {"frequency", {{"type", "number"}}}, {"phase", {{"type", "number"}}},
                                       {"damping", {{"type", "number"}}}, {"remove", {{"type", "integer"}}}, {"clear", {{"type", "boolean"}}},
                                       {"bake", {{"type", "boolean"}}}, {"frameRate", {{"type", "number"}}}}),
                     Json::array({"track"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Curve modifier", [&](AnimationAsset& asset, Json& result, std::string& error) {
                const uint32_t track = arguments["track"].get<uint32_t>();
                if (track >= asset.tracks.size()) return (error = "no such track", false);
                if (arguments.value("bake", false)) {
                    result["baked"] = AnimationEdit::BakeModifiers(asset, track, arguments.value("frameRate", asset.frameRate));
                    return true;
                }
                const int lane = arguments.value("lane", -1);
                for (int c = 0; c < 4; ++c) {
                    AnimationCurve& curve = asset.tracks[track].curves[c];
                    if ((lane >= 0 && c != lane) || curve.keys.empty()) continue;
                    if (arguments.value("clear", false)) curve.modifiers.clear();
                    if (arguments.contains("remove")) {
                        const size_t index = arguments["remove"].get<size_t>();
                        if (index < curve.modifiers.size()) curve.modifiers.erase(curve.modifiers.begin() + static_cast<std::ptrdiff_t>(index));
                    }
                    if (arguments.contains("type")) {
                        CurveModifier m;
                        if (!ParseCurveModifier(arguments["type"].get<std::string>().c_str(), m.type)) return (error = "unknown modifier", false);
                        m.amount = arguments.value("amount", 0.0f);
                        m.frequency = arguments.value("frequency", 1.0f);
                        m.phase = arguments.value("phase", static_cast<float>(c * 13));
                        m.damping = arguments.value("damping", 0.5f);
                        curve.modifiers.push_back(m);
                    }
                }
                Json counts = Json::array();
                for (const AnimationCurve& c : asset.tracks[track].curves) counts.push_back(c.modifiers.size());
                result["modifiers"] = counts;
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.set_motion",
        "Motion tracks: add one (slot: the object, kind followPath, lookAt, orbit or chase, target: the slot of the path, look-at object, orbit centre or chased object; "
        "progress or angle keys as [[time, value], ...]), or change one (track): orient, "
        "bank, lookAhead, offset [along, up, across], loop, world, radius, height, keys; bake turns it into "
        "position and rotation keys (an entity's Timeline only).",
        ObjectSchema(TargetProperties({{"track", {{"type", "integer"}}}, {"slot", {{"type", "integer"}}},
                                       {"kind", {{"type", "string"}, {"enum", Json::array({"followPath", "lookAt", "orbit", "chase"})}}},
                                       {"target", {{"type", "integer"}}}, {"orient", {{"type", "boolean"}}}, {"bank", {{"type", "number"}}},
                                       {"lookAhead", {{"type", "number"}}}, {"offset", {{"type", "array"}}}, {"loop", {{"type", "boolean"}}},
                                       {"world", {{"type", "boolean"}}}, {"radius", {{"type", "number"}}}, {"height", {{"type", "number"}}},
                                       {"keys", {{"type", "array"}}}, {"bake", {{"type", "boolean"}}}})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Target target;
            ToolResult failure;
            if (!OpenTarget(context, arguments, target, failure)) return failure;
            AnimationAsset& asset = target.asset;
            uint32_t track = 0;
            if (!arguments.contains("track")) {
                if (!arguments.contains("kind") || !arguments.contains("target")) {
                    return Failure(ErrorCode::InvalidArguments, "give track, or kind and target to add one");
                }
                AnimationTrack t;
                t.kind = AnimationTrackKind::Motion;
                t.slot = arguments.value("slot", 0u);
                const std::string kind = arguments["kind"].get<std::string>();
                t.motion.kind = kind == "lookAt" ? MotionKind::LookAt : kind == "orbit" ? MotionKind::Orbit : kind == "chase" ? MotionKind::Chase : MotionKind::FollowPath;
                asset.tracks.push_back(t);
                track = static_cast<uint32_t>(asset.tracks.size() - 1);
            } else {
                track = arguments["track"].get<uint32_t>();
                if (track >= asset.tracks.size() || asset.tracks[track].kind != AnimationTrackKind::Motion) {
                    return Failure(ErrorCode::InvalidArguments, "no such motion track");
                }
            }
            AnimationTrack& t = asset.tracks[track];
            MotionSettings& m = t.motion;
            if (arguments.contains("target")) m.target = arguments["target"].get<uint32_t>();
            if (arguments.contains("orient")) m.orient = arguments["orient"].get<bool>();
            if (arguments.contains("bank")) m.bank = arguments["bank"].get<float>();
            if (arguments.contains("lookAhead")) m.lookAhead = arguments["lookAhead"].get<float>();
            if (arguments.contains("offset") && arguments["offset"].size() == 3) m.offset = arguments["offset"].get<std::array<float, 3>>();
            if (arguments.contains("loop")) m.loop = arguments["loop"].get<bool>();
            if (arguments.contains("world")) m.world = arguments["world"].get<bool>();
            if (arguments.contains("radius")) m.radius = arguments["radius"].get<float>();
            if (arguments.contains("height")) m.height = arguments["height"].get<float>();
            if (arguments.contains("keys")) {
                t.curves[0] = AnimationCurve{};
                for (const Json& k : arguments["keys"]) {
                    if (k.is_array() && k.size() == 2) t.curves[0].SetKey(k[0].get<double>(), k[1].get<float>());
                }
            }
            if (t.slot >= asset.SlotCount() || m.target >= asset.SlotCount()) return Failure(ErrorCode::InvalidArguments, "slot or target does not exist");
            asset.duration = std::max(asset.duration, AnimationEdit::LastKeyTime(asset));
            if (arguments.value("bake", false)) {
                if (!target.scene) return Failure(ErrorCode::InvalidArguments, "baking needs an entity's Timeline (the scene it moves in)");
                std::string error;
                if (!AnimationEdit::BakeMotion(asset, *target.scene, Entity(target.owner, target.scene), track, asset.frameRate, 0.0,
                                               std::max(asset.duration, 1e-3), error)) {
                    return Failure(ErrorCode::InvalidArguments, error);
                }
            }
            if (!CommitTarget(context, target, "Motion", failure)) return failure;
            Json result = TargetJson(target);
            result["track"] = track;
            return ToolResult::Success(std::move(result));
        }, true);

    RegisterTool(service, "animation.apply_take",
        "Write a recorded take as keys, as the Sequencer's Record does: samples [[time, value or [values]], ...] of one "
        "property on a slot's object, smoothed (0..1) and reduced to keys within tolerance; keys already in its time "
        "range are replaced.",
        ObjectSchema(TargetProperties({{"slot", {{"type", "integer"}}}, {"property", {{"type", "string"}}}, {"samples", {{"type", "array"}}},
                                       {"smoothing", {{"type", "number"}}}, {"tolerance", {{"type", "number"}}}}),
                     Json::array({"property", "samples"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Recorded take", [&](AnimationAsset& asset, Json& result, std::string& error) {
                AnimationEdit::RecordedChannel channel;
                channel.property = arguments["property"].get<std::string>();
                for (const Json& sample : arguments["samples"]) {
                    if (!sample.is_array() || sample.size() != 2) return (error = "each sample is [time, value]", false);
                    AnimValue v{};
                    if (sample[1].is_array()) {
                        for (size_t c = 0; c < sample[1].size() && c < 4; ++c) v[c] = sample[1][c].get<float>();
                    } else {
                        v[0] = sample[1].get<float>();
                    }
                    channel.samples.push_back({sample[0].get<double>(), v});
                }
                const auto track = AnimationEdit::ApplyRecording(asset, arguments.value("slot", 0u), channel, arguments.value("smoothing", 0.3f),
                                                                 arguments.value("tolerance", 0.01f), error);
                if (!track) return (error = error.empty() ? "nothing changed in the take" : error, false);
                result["track"] = *track;
                size_t keys = 0;
                for (const AnimationCurve& c : asset.tracks[*track].curves) keys = std::max(keys, c.keys.size());
                result["keys"] = keys;
                return true;
            });
        }, true);

    RegisterTool(service, "path.create",
        "Create a path objects can follow: an entity with a Path component and one child per point (positions in "
        "metres, in order), optionally closed into a loop.",
        ObjectSchema({{"name", {{"type", "string"}}}, {"points", {{"type", "array"}}}, {"closed", {{"type", "boolean"}}}},
                     Json::array({"name", "points"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            Scene* scene = RequireScene(context);
            if (!scene) return Failure(ErrorCode::NoActiveScene, "No active scene");
            const Json points = arguments["points"];
            if (!points.is_array() || points.size() < 2) return Failure(ErrorCode::InvalidArguments, "a path needs at least two points");
            for (const Json& p : points) {
                if (!p.is_array() || p.size() != 3) return Failure(ErrorCode::InvalidArguments, "each point is [x, y, z]");
            }
            ToolResult failure;
            if (!BeginMutation(context, "Create Path", failure)) return failure;
            Entity path = scene->CreateEntity(arguments["name"].get<std::string>());
            path.AddComponent<PathComponent>().closed = arguments.value("closed", false);
            int i = 1;
            for (const Json& p : points) {
                Entity point = scene->CreateEntity("Point " + std::to_string(i++));
                scene->SetParent(point, path, false);
                point.GetComponent<TransformComponent>().position = Vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>());
            }
            context.Backend().CompleteEditorMutation(true);
            SplinePath spline;
            BuildPathFromEntity(*scene, path, spline);
            return ToolResult::Success({{"entity", arguments["name"]}, {"points", points.size()}, {"length", spline.Length()}});
        }, true);

    RegisterTool(service, "animation.make_clip",
        "Move key tracks of one object into a reusable clip (saved at clipPath when given, else kept inside the "
        "sequence) and place a section playing it where they were; the motion is unchanged.",
        ObjectSchema(TargetProperties({{"tracks", {{"type", "array"}, {"items", {{"type", "integer"}}}}}, {"clipPath", {{"type", "string"}}},
                                       {"name", {{"type", "string"}}}}),
                     Json::array({"tracks"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            return EditTarget(context, arguments, "Make clip", [&](AnimationAsset& asset, Json& result, std::string& error) {
                std::shared_ptr<const AnimationAsset> clip;
                const auto track = AnimationEdit::MakeClipFromTracks(asset, arguments["tracks"].get<std::vector<uint32_t>>(),
                                                                     arguments.value("name", std::string("Clip")), &clip, error);
                if (!track) return false;
                const std::string path = arguments.value("clipPath", std::string());
                if (!path.empty()) {
                    Hephaestus::AssetManager* assets = context.Backend().Assets();
                    if (!assets) return (error = "No project assets", false);
                    const auto absolute = ResolveAssetPath(assets->GetProjectRoot(), assets->GetAssetRoot(), path, error);
                    if (!absolute) return false;
                    std::error_code ec;
                    std::filesystem::create_directories(absolute->parent_path(), ec);
                    if (!SaveAnimationAsset(*absolute, *clip, error)) return false;
                    const std::string portable = AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), absolute->generic_string());
                    for (AnimationSection& sec : asset.tracks[*track].sections) {
                        if (sec.clip == clip) {
                            sec.clip.reset();
                            sec.clipPath = portable;
                        }
                    }
                    context.Backend().NotifyAssetChanged();
                    result["clipPath"] = portable;
                }
                result["track"] = *track;
                return true;
            });
        }, true);

    RegisterTool(service, "sequence.use_asset",
        "Make an entity's Timeline play a .hesequence or .heanim file (created from its own sequence when the file "
        "does not exist), or stop playing one (empty path).",
        ObjectSchema({{"entity", {{"type", "string"}}}, {"path", {{"type", "string"}}}}, Json::array({"entity", "path"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            const auto owner = ResolveEntity(context, arguments, failure);
            if (!owner) return failure;
            auto* timeline = owner->scene->GetRegistry().try_get<TimelineComponent>(owner->handle);
            if (!timeline) return Failure(ErrorCode::InvalidArguments, "The entity has no Timeline component");
            const std::string path = arguments.value("path", std::string());
            Hephaestus::AssetManager* assets = context.Backend().Assets();
            if (!path.empty() && !assets) return Failure(ErrorCode::ToolUnavailable, "No project assets");
            std::string portable;
            std::filesystem::path absolute;
            if (!path.empty()) {
                std::string error;
                const auto resolved = ResolveAssetPath(assets->GetProjectRoot(), assets->GetAssetRoot(), path, error);
                if (!resolved) return Failure(ErrorCode::InvalidArguments, error);
                absolute = *resolved;
                portable = AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), absolute.generic_string());
            }
            if (!BeginMutation(context, "Use animation asset", failure)) return failure;
            std::error_code ec;
            if (!path.empty() && !std::filesystem::exists(absolute, ec)) {
                AnimationAsset asset = timeline->sequence;
                asset.kind = absolute.extension() == ".heanim" ? AnimationAssetKind::Clip : AnimationAssetKind::Sequence;
                if (asset.kind == AnimationAssetKind::Clip) {
                    asset.bindings.clear();
                    for (AnimationTrack& t : asset.tracks) t.slot = 0;
                }
                std::string error;
                std::filesystem::create_directories(absolute.parent_path(), ec);
                if (!SaveAnimationAsset(absolute, asset, error)) {
                    context.Backend().CompleteEditorMutation(false);
                    return Failure(ErrorCode::InternalError, error);
                }
                timeline->sequence = AnimationAsset{AnimationAssetKind::Sequence};
                context.Backend().NotifyAssetChanged();
            }
            timeline->animationPath = portable;
            if (portable.empty()) timeline->bindingOverrides.clear();
            timeline->compiledValid = false;
            context.Backend().CompleteEditorMutation(true);
            return ToolResult::Success({{"animationPath", portable}});
        }, true);

    RegisterTool(service, "sequence.convert_timeline",
        "Move a Timeline's old Timeline-panel tracks into its sequence, so the Sequencer edits them; they play the same.",
        ObjectSchema({{"entity", {{"type", "string"}}}}, Json::array({"entity"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            const auto owner = ResolveEntity(context, arguments, failure);
            if (!owner) return failure;
            auto* timeline = owner->scene->GetRegistry().try_get<TimelineComponent>(owner->handle);
            if (!timeline) return Failure(ErrorCode::InvalidArguments, "The entity has no Timeline component");
            if (timeline->tracks.empty()) return Failure(ErrorCode::InvalidArguments, "The Timeline has no old tracks");
            if (!BeginMutation(context, "Convert Timeline tracks", failure)) return failure;
            TimelineComponent legacy = *timeline;
            legacy.sequence = AnimationAsset{AnimationAssetKind::Sequence};
            legacy.animationPath.clear();
            AnimationAsset converted = ConvertLegacyTimeline(legacy);
            AnimationLibrary::AppendAsset(converted, timeline->sequence);
            timeline->sequence = std::move(converted);
            timeline->tracks.clear();
            timeline->compiledValid = false;
            context.Backend().CompleteEditorMutation(true);
            return ToolResult::Success({{"tracks", timeline->sequence.tracks.size()}});
        }, true);
}

} // namespace Hephaestus::Automation
