// Automation animation-tool tests: list properties, create a clip, key a timeline's sequence, bind a slot by stable
// id and scrub, through the real registry, asset format and player.

#include "Animation/Timeline.h"
#include "Assets/AssetManager.h"
#include "Automation/AnimationAutomation.h"
#include "Automation/AutomationService.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace Hephaestus;
using Automation::Json;

namespace {

bool Check(bool condition, const std::string& message)
{
    if (!condition) std::cerr << "[FAIL] " << message << "\n";
    return condition;
}

class Backend final : public Automation::AutomationBackend {
public:
    explicit Backend(Scene& scene) : m_Scene(scene) {}
    Automation::HostMask Host() const noexcept override { return Automation::HostMask::Editor; }
    Automation::SceneAccess ActiveScene() noexcept override { return {&m_Scene}; }
    PlayState GetPlayState() const noexcept override { return PlayState::Editor; }
    AssetManager* Assets() noexcept override { return &AssetManager::GetInstance(); }
    bool PrepareEditorMutation(std::string_view, std::string&) override { ++mutations; return true; }
    int mutations = 0;

private:
    Scene& m_Scene;
};

Automation::ToolResult Call(Automation::AutomationService& service, const std::string& name, Json arguments)
{
    auto posted = service.Post({name, std::move(arguments)});
    service.Tick();
    Automation::ToolResult result = posted.result.get();
    if (!result.Ok()) std::cerr << "  (" << name << ": " << result.error->message << ")\n";
    return result;
}

} // namespace

int main()
{
    bool ok = true;
    const fs::path project = fs::temp_directory_path() / "heph_automation_animation_test";
    std::error_code ec;
    fs::remove_all(project, ec);
    fs::create_directories(project / "assets");
    auto& assets = AssetManager::GetInstance();
    assets.Clear();
    assets.SetProjectRoot(project.string());
    assets.SetAssetRoot((project / "assets").string());

    Scene scene("Automation");
    Entity director = scene.CreateEntity("Director");
    director.AddComponent<TimelineComponent>().duration = 1.0f;
    Entity lamp = scene.CreateEntity("Lamp");
    lamp.AddComponent<LightComponent>().intensity = 1.0f;
    Entity ship = scene.CreateEntity("Ship");

    Backend backend(scene);
    Automation::AutomationService service(backend);
    Automation::RegisterAnimationAutomation(service);

    auto listed = Call(service, "animation.list_properties", {{"component", "Light"}});
    bool hasColour = false;
    if (listed.Ok()) {
        for (const Json& p : listed.value["properties"]) hasColour |= p["property"] == "Light.color" && p["channels"] == 3;
    }
    ok &= Check(hasColour, "animation.list_properties lists the light's colour with its channels");
    // Refs are bound after the service has seen the scene (its first tick), as entity tools return them.
    Automation::EntityRefTable& refs = service.Entities();
    const std::string directorId = refs.Bind(scene, director).value;
    const std::string lampId = refs.Bind(scene, lamp).value;
    const std::string shipId = refs.Bind(scene, ship).value;

    auto created = Call(service, "animation.create", {{"path", "assets/anim/Bob.heanim"}, {"duration", 2.0}});
    ok &= Check(created.Ok() && fs::exists(project / "assets" / "anim" / "Bob.heanim"), "animation.create writes a clip");
    ok &= Check(!Call(service, "animation.create", {{"path", "assets/anim/Bob.heanim"}}).Ok(), "animation.create will not overwrite");
    ok &= Check(!Call(service, "animation.create", {{"path", "assets/anim/Bad.heanim"}, {"kind", "sequence"}}).Ok(),
                "a sequence must use .hesequence");
    auto clipKey = Call(service, "animation.set_key",
                        {{"path", "assets/anim/Bob.heanim"}, {"property", "Transform.position"}, {"time", 1.0}, {"value", {0, 1, 0}}});
    auto clip = Call(service, "animation.get", {{"path", "assets/anim/Bob.heanim"}});
    ok &= Check(clipKey.Ok() && clip.Ok() && clip.value["animation"]["tracks"].size() == 1, "a clip is keyed and read back");

    // A timeline's sequence: bind the lamp, key its intensity, scrub.
    auto bound = Call(service, "sequence.bind", {{"entity", directorId}, {"slot", "Lamp"}, {"target", lampId}});
    ok &= Check(bound.Ok() && lamp.HasComponent<StableIdComponent>() &&
                    bound.value["stableId"] == std::to_string(lamp.GetComponent<StableIdComponent>().id) &&
                    bound.value["bindingPath"] == "Lamp",
                "sequence.bind gives the entity a stable id and binds the slot to it");
    auto first = Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Light.intensity"}, {"time", 0.0},
                                                     {"value", 2.0}, {"interpolation", "linear"}});
    auto second = Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Light.intensity"}, {"time", 3.0},
                                                      {"value", 8.0}, {"interpolation", "linear"}});
    ok &= Check(first.Ok() && second.Ok() && second.value["track"] == 0, "keys on the same property share a track");
    ok &= Check(director.GetComponent<TimelineComponent>().duration == 3.0f, "the timeline grows to reach a later key");
    ok &= Check(!Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Light.intensity"}, {"slot", 4},
                                                    {"time", 0.0}, {"value", 1.0}}).Ok(),
                "a key on an unbound slot is refused");
    ok &= Check(!Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Light.color"}, {"time", 0.0},
                                                    {"value", 1.0}}).Ok(),
                "a value with the wrong channel count is refused");

    lamp.GetComponent<TagComponent>().tag = "Renamed";
    auto scrubbed = Call(service, "sequence.evaluate", {{"entity", directorId}, {"time", 1.5}});
    ok &= Check(scrubbed.Ok() && std::fabs(lamp.GetComponent<LightComponent>().intensity - 5.0f) < 1e-3f,
                "sequence.evaluate poses the scene, finding the renamed lamp by its stable id");

    // Rotation keys from a gizmo unwind to the previous key on Smooth tracks.
    Call(service, "sequence.bind", {{"entity", directorId}, {"slot", "Ship"}, {"target", shipId}});
    Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Transform.rotation"}, {"slot", 1}, {"time", 0.0},
                                        {"value", {0, 0, 0}}});
    auto unwound = Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Transform.rotation"}, {"slot", 1},
                                                       {"time", 1.0}, {"value", {0, 350, 0}}});
    ok &= Check(unwound.Ok() && std::fabs(unwound.value["value"][1].get<float>() + 10.0f) < 1e-2f,
                "a smooth rotation key of 350 after 0 is stored as -10");
    auto spun = Call(service, "animation.set_key", {{"entity", directorId}, {"property", "Transform.rotation"}, {"slot", 0},
                                                    {"rotationMode", "spin"}, {"time", 1.0}, {"value", {0, 720, 0}}});
    ok &= Check(spun.Ok() && std::fabs(spun.value["value"][1].get<float>() - 720.0f) < 1e-3f, "a spin key keeps whole turns");

    auto removed = Call(service, "animation.remove_key", {{"entity", directorId}, {"track", 0}, {"time", 3.0}});
    ok &= Check(removed.Ok() && removed.value["removed"] == 1 &&
                    director.GetComponent<TimelineComponent>().sequence.tracks[0].curves[0].keys.size() == 1,
                "animation.remove_key removes a key");
    ok &= Check(backend.mutations > 0, "scene edits go through editor mutations (undo)");

    // Every Sequencer editing operation has a tool.
    auto moved = Call(service, "animation.move_keys", {{"entity", directorId}, {"keys", {{{"track", 0}, {"time", 0.0}}}}, {"deltaTime", 0.5}});
    ok &= Check(moved.Ok() && moved.value["keys"][0]["time"] == 0.5, "animation.move_keys moves a key");
    auto retimed = Call(service, "animation.move_keys", {{"entity", directorId}, {"keys", {{{"track", 0}, {"time", 0.5}}}}, {"scale", 2.0}, {"pivot", 0.0}});
    ok &= Check(retimed.Ok() && retimed.value["keys"][0]["time"] == 1.0, "animation.move_keys retimes about a pivot");
    auto shaped = Call(service, "animation.set_key_shape", {{"entity", directorId}, {"keys", {{{"track", 0}, {"time", 1.0}}}},
                                                          {"interpolation", "constant"}, {"tangent", "broken"}, {"post", "pingPong"}});
    ok &= Check(shaped.Ok() && director.GetComponent<TimelineComponent>().sequence.tracks[0].curves[0].keys[0].tangentMode == TangentMode::Broken &&
                    director.GetComponent<TimelineComponent>().sequence.tracks[0].curves[0].post == Extrapolation::PingPong,
                "animation.set_key_shape sets interpolation, tangents and extrapolation");
    auto copied = Call(service, "animation.copy_keys", {{"entity", directorId}, {"keys", {{{"track", 0}, {"time", 1.0}}}}, {"time", 2.0}});
    ok &= Check(copied.Ok() && copied.value["keys"].size() == 1, "animation.copy_keys pastes at a time");
    ok &= Check(Call(service, "animation.delete_keys", {{"entity", directorId}, {"keys", {{{"track", 0}, {"time", 2.0}}}}}).Ok(),
                "animation.delete_keys");
    ok &= Check(Call(service, "animation.reduce_keys", {{"entity", directorId}, {"track", 0}}).Ok(), "animation.reduce_keys");
    auto tracked = Call(service, "animation.set_track", {{"entity", directorId}, {"track", 1}, {"solo", true}, {"group", "Ship"}, {"colour", 0x33aaff}});
    ok &= Check(tracked.Ok() && director.GetComponent<TimelineComponent>().sequence.tracks[1].solo &&
                    director.GetComponent<TimelineComponent>().sequence.tracks[1].group == "Ship",
                "animation.set_track sets solo, group and colour");
    ok &= Check(!Call(service, "animation.set_track", {{"entity", directorId}, {"track", 1}, {"faceTravel", true}}).Ok(),
                "animation.set_track refuses faceTravel on a track that is not Transform.position");
    auto layered = Call(service, "animation.set_layer", {{"entity", directorId}, {"fromTracks", {1}}, {"blend", "additive"}, {"weight", 0.5}});
    ok &= Check(layered.Ok() && director.GetComponent<TimelineComponent>().sequence.layers.size() == 1 &&
                    director.GetComponent<TimelineComponent>().sequence.layers[0].clip->tracks.size() == 1,
                "animation.set_layer makes a layer from tracks");
    auto quick = Call(service, "animation.quick_animate", {{"entity", shipId}, {"timeline", directorId}, {"kind", "orbit"}});
    ok &= Check(quick.Ok(), "animation.quick_animate adds an orbit");
    auto asset = Call(service, "sequence.use_asset", {{"entity", directorId}, {"path", "assets/anim/Director.hesequence"}});
    ok &= Check(asset.Ok() && fs::exists(project / "assets" / "anim" / "Director.hesequence") &&
                    director.GetComponent<TimelineComponent>().animationPath == "assets/anim/Director.hesequence" &&
                    director.GetComponent<TimelineComponent>().sequence.tracks.empty(),
                "sequence.use_asset moves the sequence into a file the Timeline plays");
    ok &= Check(Call(service, "animation.edit_time", {{"path", "assets/anim/Director.hesequence"}, {"operation", "insert"}, {"from", 0.0}, {"amount", 1.0}}).Ok(),
                "animation.edit_time inserts time");
    auto marked = Call(service, "animation.set_markers", {{"path", "assets/anim/Director.hesequence"}, {"addAt", 2.0}, {"name", "Cut"},
                                                          {"rangeStart", 1.0}, {"rangeEnd", 3.0}});
    ok &= Check(marked.Ok() && marked.value["markers"].size() == 1 && marked.value["range"][1] == 3.0, "animation.set_markers adds a marker and range");
    auto clipMade = Call(service, "animation.make_clip", {{"path", "assets/anim/Director.hesequence"}, {"tracks", {0}}, {"clipPath", "assets/anim/Glow.heanim"}});
    ok &= Check(clipMade.Ok() && fs::exists(project / "assets" / "anim" / "Glow.heanim"), "animation.make_clip saves a reusable clip");
    const int clipsTrack = clipMade.Ok() ? clipMade.value["track"].get<int>() : 0;
    double middle = 0.0;
    if (auto got = Call(service, "animation.get", {{"path", "assets/anim/Director.hesequence"}}); got.Ok()) {
        const Json& sec = got.value["animation"]["tracks"][clipsTrack]["sections"][0];
        middle = sec.value("t", 0.0) + sec.value("length", 0.0) * 0.5;
    }
    auto split = Call(service, "animation.set_section", {{"path", "assets/anim/Director.hesequence"}, {"track", clipsTrack}, {"index", 0}, {"split", middle}});
    ok &= Check(split.Ok() && split.value["sections"] == 2, "animation.set_section splits a section");
    auto blended = Call(service, "animation.set_section", {{"path", "assets/anim/Director.hesequence"}, {"track", clipsTrack}, {"index", 1},
                                                           {"repeat", true}, {"blendIn", 0.25}, {"blend", "additive"}, {"speed", 2.0}});
    ok &= Check(blended.Ok(), "animation.set_section sets repeat, blend and speed");
    auto added = Call(service, "animation.set_section", {{"path", "assets/anim/Director.hesequence"}, {"slot", 0}, {"clipAsset", "assets/anim/Glow.heanim"}, {"time", 6.0}});
    ok &= Check(added.Ok(), "animation.set_section adds a section from a clip file");
    TimelineComponent& legacy = lamp.AddComponent<TimelineComponent>();
    TimelineTrack old;
    old.target = "Ship";
    TimelineKey k;
    k.time = 1.0f;
    old.keys.push_back(k);
    legacy.tracks.push_back(old);
    auto converted = Call(service, "sequence.convert_timeline", {{"entity", lampId}});
    ok &= Check(converted.Ok() && lamp.GetComponent<TimelineComponent>().tracks.empty() &&
                    lamp.GetComponent<TimelineComponent>().sequence.tracks.size() == 3,
                "sequence.convert_timeline moves old tracks into the sequence");

    fs::remove_all(project, ec);
    std::cout << (ok ? "AutomationAnimationTests passed\n" : "AutomationAnimationTests FAILED\n");
    return ok ? 0 : 1;
}
