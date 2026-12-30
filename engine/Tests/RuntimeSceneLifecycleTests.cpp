#include "Automation/EntityRef.h"
#include "Core/EditorCameraController.h"
#include "Core/PlayModeManager.h"
#include "Gfx/EngineFrameRenderer.h"
#include "Scene/ActiveCameraSync.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/PrefabOverrideSystem.h"
#include "Scene/SceneSerializer.h"
#include "Scripting/LuaScriptEngine.h"
#include "Scripting/PluginScriptHost.h"
#include "Scripting/LuaScriptComponent.h"
#include "Scripting/ScriptComponent.h"
#include "Scripting/ScriptEngine.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace Automation = Hephaestus::Automation;

namespace {

bool Check(bool condition, const std::string& message)
{
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool Reconstruct(Scene& scene, const fs::path& source, std::string& error)
{
    Scene staged;
    if (!SceneSerializer::Deserialize(staged, source, error)) return false;
    return SceneSerializer::Deserialize(scene, source, error);
}

std::size_t EntityCount(Scene& scene)
{
    return scene.GetEntitiesWith<TagComponent>().size();
}

} // namespace

// PlayModeManager's behavior is the unit under test. Host systems are faked at
// their narrow lifecycle boundaries so this test stays independent of Vulkan,
// Qt, Jolt, and the Lua shared library.
void LuaScriptEngine::OnSimulationStarted() {}
void LuaScriptEngine::OnSimulationStopped() {}
void LuaScriptEngine::Update(Scene&, float) {}
void LuaScriptEngine::LateUpdate(Scene&, float) {}
void LuaScriptEngine::DispatchAnimationFinished(Scene&) {}
void LuaScriptEngine::DispatchContactEvents(
    Scene&, const std::vector<Physics::PhysicsContactEvent>&) {}
void PluginScriptHost::OnSimulationStopped() {}
void ScriptEngine::AwakeScripts() {}
void ScriptEngine::DestroyScripts() {}
void ScriptEngine::UpdateScripts(float) {}
void ScriptEngine::LateUpdateScripts(float) {}

namespace {

// Entity ids in scene text are document keys that every load renumbers, so equality compares canonical text:
// the snapshot loaded into a fresh scene and written again.
std::string Canonical(const Scene& scene)
{
    Scene fresh;
    return SceneSerializer::DeserializeFromString(fresh, SceneSerializer(scene).SerializeToString())
        ? SceneSerializer(fresh).SerializeToString()
        : std::string();
}

std::size_t EntityStorageSize(Scene& scene)
{
    return scene.GetRegistry().storage<entt::entity>().size();
}

// Editor Play: everything the game changes is discarded on Stop, and the authored scene, including components
// the snapshot once dropped (C++ script names), comes back.
bool PlaySnapshotRestoresAuthoredScene()
{
    bool ok = true;
    Scene scene("Snapshot");
    Entity root = scene.CreateEntity("Root");
    Entity child = scene.CreateEntity("Child");
    Entity grandchild = scene.CreateEntity("Grandchild");
    scene.SetParent(child, root);
    scene.SetParent(grandchild, child);
    child.GetComponent<TransformComponent>().position = Vec3(0.0f, 2.0f, 0.0f);

    Entity crate = scene.CreateEntity("Crate");
    auto& renderer = crate.AddComponent<MeshRendererComponent>();
    renderer.meshAssetPath = "assets/meshes/Crate.glb";
    renderer.meshImported = true;
    renderer.appliedMaterialPaths = {"assets/materials/Wood.hpmat", "assets/materials/Metal.hpmat"};
    renderer.materialIndices = {0, 1};
    auto& material = crate.AddComponent<MaterialComponent>();
    material.albedo = Vec3(0.25f, 0.5f, 0.75f);
    material.roughness = 0.3f;

    Entity scripted = scene.CreateEntity("Scripted");
    scripted.AddComponent<ScriptComponent>().scriptNames = {"Spin", "Bob"};
    scripted.AddComponent<LuaScriptComponent>().scriptPath = "assets/scripts/Door.lua";

    Entity body = scene.CreateEntity("Body");
    body.AddComponent<RigidBodyComponent>().mass = 4.0f;
    body.AddComponent<PhysicsShapeComponent>().radius = 0.75f;
    Entity lamp = scene.CreateEntity("Lamp");
    lamp.AddComponent<LightComponent>().intensity = 7.0f;

    // A prefab instance whose asset is unavailable, created the way the loader creates it.
    PrefabInstanceComponent instance;
    instance.prefabPath = "assets/prefabs/Missing.hpprefab";
    instance.instanceId = "instance-1";
    PrefabOverrideSystem::CreateMissingStub(scene, instance, "kept for the test");
    scene.SetSelectedEntity(crate);

    const std::string authored = Canonical(scene);
    ok &= Check(!authored.empty() && authored.find("\"Scripts\"") != std::string::npos,
                "authored snapshot includes the C++ script names");

    Hephaestus::PlayModeManager play;
    play.SetScene(&scene);
    const entt::entity editHandle = static_cast<entt::entity>(scene.FindEntityByName("Crate"));
    const std::size_t entities = EntityCount(scene);
    std::size_t storageAfterFirstCycle = 0;
    for (int cycle = 0; cycle < 20; ++cycle) {
        ok &= Check(play.StartPlayMode(), "start Play for snapshot cycle");
        // Gameplay edits of every kind: transforms, components, hierarchy, creation and destruction.
        scene.FindEntityByName("Root").GetComponent<TransformComponent>().position = Vec3(50.0f, 0.0f, 0.0f);
        Entity playCrate = scene.FindEntityByName("Crate");
        playCrate.RemoveComponent<MaterialComponent>();
        playCrate.GetComponent<MeshRendererComponent>().appliedMaterialPaths.clear();
        scene.FindEntityByName("Scripted").GetComponent<ScriptComponent>().scriptNames.push_back("Runtime");
        scene.FindEntityByName("Body").GetComponent<RigidBodyComponent>().linearVelocity = Vec3(1.0f, 2.0f, 3.0f);
        scene.FindEntityByName("Lamp").AddComponent<CameraComponent>();
        scene.RemoveParent(scene.FindEntityByName("Grandchild"));
        scene.DestroyEntity(scene.FindEntityByName("Child"));
        for (int spawned = 0; spawned < 10; ++spawned) scene.CreateEntity("Spawned");
        for (auto handle : scene.GetEntitiesWith<PrefabInstanceComponent>()) {
            scene.GetRegistry().get<PrefabInstanceComponent>(handle).instanceId = "changed";
        }
        play.StopPlayMode();

        ok &= Check(Canonical(scene) == authored, "Stop restores the authored scene exactly");
        ok &= Check(EntityCount(scene) == entities, "Stop removes spawned entities and restores destroyed ones");
        if (cycle == 0) {
            storageAfterFirstCycle = EntityStorageSize(scene);
        } else {
            ok &= Check(EntityStorageSize(scene) == storageAfterFirstCycle,
                        "repeated Play cycles reuse entity slots instead of growing the registry");
        }
    }

    Entity restored = scene.FindEntityByName("Crate");
    ok &= Check(!scene.GetRegistry().valid(editHandle), "pre-Play entity handles stay invalid after Stop");
    ok &= Check(scene.GetSelectedEntity() == restored, "the editor selection is restored");
    ok &= Check(restored.GetComponent<MeshRendererComponent>().meshAssetPath == "assets/meshes/Crate.glb" &&
                    restored.GetComponent<MeshRendererComponent>().appliedMaterialPaths.size() == 2 &&
                    !restored.GetComponent<MeshRendererComponent>().HasValidMesh() &&
                    restored.GetComponent<MaterialComponent>().albedo.y == 0.5f,
                "asset references and material overrides are restored; renderer handles are not");
    const auto& names = scene.FindEntityByName("Scripted").GetComponent<ScriptComponent>().scriptNames;
    ok &= Check(names == std::vector<std::string>{"Spin", "Bob"}, "C++ script names survive Play");
    Entity restoredChild = scene.FindEntityByName("Child");
    Entity restoredGrandchild = scene.FindEntityByName("Grandchild");
    ok &= Check(scene.GetParent(restoredChild) == scene.FindEntityByName("Root") &&
                    scene.GetParent(restoredGrandchild) == restoredChild &&
                    scene.GetChildren(restoredChild).size() == 1,
                "hierarchy is restored with consistent parent and child links");
    auto links = scene.GetEntitiesWith<PrefabInstanceComponent>();
    ok &= Check(links.size() == 1, "one prefab instance after Stop");
    for (auto handle : links) {
        const auto& link = scene.GetRegistry().get<PrefabInstanceComponent>(handle);
        ok &= Check(link.prefabPath == "assets/prefabs/Missing.hpprefab" && link.instanceId == "instance-1" &&
                        link.missingPrefab,
                    "prefab instance links are restored");
    }

    // A snapshot that cannot be read leaves the scene untouched: parsing finishes before the scene is cleared.
    const std::size_t before = EntityCount(scene);
    ok &= Check(!SceneSerializer::DeserializeFromString(scene, "{\"entities\": [ {\"id\": 1, "),
                "a truncated snapshot is rejected");
    ok &= Check(EntityCount(scene) == before && Canonical(scene) == authored,
                "a rejected snapshot does not modify the scene");
    return ok;
}

} // namespace

int main()
{
    bool ok = true;
    const fs::path root = fs::temp_directory_path() / "hephaestus_runtime_scene_lifecycle_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const fs::path source = root / "Restart.hescene";

    Scene authored("Restart Test");
    Entity player = authored.CreateEntity("Player");
    player.GetComponent<TransformComponent>().position = Vec3(1.0f, 2.0f, 3.0f);
    Entity camera = authored.CreateEntity("Camera");
    camera.GetComponent<TransformComponent>().position = Vec3(10.0f, 4.0f, -2.0f);
    camera.AddComponent<CameraComponent>().isActive = true;
    std::string error;
    ok &= Check(SceneSerializer(authored).Serialize(source, error),
                "write authored test scene: " + error);

    Scene scene;
    ok &= Check(SceneSerializer::Deserialize(scene, source, error),
                "load authored scene: " + error);
    ok &= Check(scene.IsReloadable() && scene.GetSourceAssetPath() ==
                    fs::weakly_canonical(source).generic_string(),
                "loaded scene retains canonical authored source identity");

    Hephaestus::PlayModeManager play;
    play.SetScene(&scene);
    bool nestedReloadAccepted = true;
    std::string loadedPath;
    play.SetSceneReloadCallback([&](const std::string& scenePath, std::string& outError) {
        nestedReloadAccepted = play.RequestSceneReload();
        loadedPath = scenePath;
        return Reconstruct(scene, scenePath.empty() ? source : fs::path(scenePath), outError);
    });
    ok &= Check(play.StartPlayMode(), "start Play Mode");
    play.SetRealtime(false);

    const entt::entity oldPlayer = static_cast<entt::entity>(scene.FindEntityByName("Player"));
    Automation::EntityRefTable refs;
    const Automation::EntityRef oldRef = refs.Bind(scene, oldPlayer);
    scene.FindEntityByName("Player").GetComponent<TransformComponent>().position =
        Vec3(99.0f, 88.0f, 77.0f);
    const std::uint64_t generation = scene.GetRuntimeGeneration();
    ok &= Check(play.RequestSceneReload() && play.HasPendingSceneReload(),
                "reload request is accepted and remains pending until the host boundary");
    ok &= Check(scene.FindEntityByName("Player").GetComponent<TransformComponent>().position.x == 99.0f,
                "requesting reload does not destroy entities inside the caller stack");
    play.AdvanceFrameTime(1.0f / 60.0f);
    ok &= Check(play.ProcessSceneReload(), "process reload at the host boundary");
    ok &= Check(!nestedReloadAccepted && !play.HasPendingSceneReload(),
                "teardown cannot queue a nested scene reload");
    ok &= Check(scene.GetRuntimeGeneration() > generation && EntityCount(scene) == 2,
                "reconstruction advances generation without duplicating entities");
    ok &= Check(scene.FindEntityByName("Player").GetComponent<TransformComponent>().position.x == 1.0f,
                "authored player transform is restored");
    ok &= Check(refs.Resolve(oldRef, &scene).status == Automation::EntityResolutionStatus::Destroyed &&
                    !scene.GetRegistry().valid(oldPlayer),
                "prior-generation automation and EnTT entity references stay invalid");
    ok &= Check(!play.IsRealtime(), "manual execution mode survives scene reconstruction");
    ok &= Check(play.GetRuntimeCamera().posX == 10.0f && play.GetRuntimeCamera().posY == 4.0f,
                "runtime camera pose is reselected from the reconstructed scene");

    for (int reload = 0; reload < 3; ++reload) {
        scene.FindEntityByName("Player").GetComponent<TransformComponent>().position.x =
            200.0f + static_cast<float>(reload);
        ok &= Check(play.RequestSceneReload(), "repeat reload request accepted");
        ok &= Check(play.ProcessSceneReload(), "repeat reload completes");
        ok &= Check(EntityCount(scene) == 2 &&
                        scene.FindEntityByName("Player").GetComponent<TransformComponent>().position.x == 1.0f,
                    "repeated reload restores authored state with stable entity count");
    }

    // Scene.load: another scene replaces this one during Play, and Stop gives the edited scene its own path back.
    const fs::path other = root / "Other.hescene";
    {
        Scene otherScene("Other");
        otherScene.CreateEntity("OnlyInOther");
        ok &= Check(SceneSerializer(otherScene).Serialize(other, error), "write a second scene");
    }
    ok &= Check(play.RequestSceneReload(other.string()) && play.ProcessSceneReload() && loadedPath == other.string(),
                "Scene.load passes the requested scene to the host");
    ok &= Check(static_cast<bool>(scene.FindEntityByName("OnlyInOther")) &&
                    fs::path(scene.GetSourceAssetPath()) == fs::weakly_canonical(other),
                "the requested scene replaces the current one");

    play.StopPlayMode();
    ok &= Check(play.IsRealtime(), "Editor Stop restores realtime execution semantics");
    ok &= Check(fs::path(scene.GetSourceAssetPath()) == fs::weakly_canonical(source) && static_cast<bool>(scene.FindEntityByName("Player")),
                "Stop restores the edited scene and its own source path after a Scene.load");

    // Entering and leaving Play repeatedly, with a scene change each time (activated from a copy read ahead, as the
    // game does), always gives the edited scene back unchanged.
    for (int round = 0; round < 5; ++round) {
        ok &= Check(play.StartPlayMode(), "enter Play again (round " + std::to_string(round) + ")");
        Scene readAhead;
        ok &= Check(SceneSerializer::Deserialize(readAhead, other, error), "read the next scene ahead");
        scene.TakeContents(readAhead);
        ok &= Check(static_cast<bool>(scene.FindEntityByName("OnlyInOther")) && EntityCount(readAhead) == 0 &&
                        fs::path(scene.GetSourceAssetPath()) == fs::weakly_canonical(other),
                    "activating a scene read ahead replaces the running one and leaves the copy empty");
        play.StopPlayMode();
        ok &= Check(fs::path(scene.GetSourceAssetPath()) == fs::weakly_canonical(source) && EntityCount(scene) == 2 &&
                        static_cast<bool>(scene.FindEntityByName("Player")),
                    "leave Play: the edited scene is back (round " + std::to_string(round) + ")");
    }

    Scene inMemory("Unsaved");
    Hephaestus::PlayModeManager unsavedPlay;
    unsavedPlay.SetScene(&inMemory);
    unsavedPlay.SetSceneReloadCallback([](const std::string&, std::string&) { return true; });
    ok &= Check(unsavedPlay.StartPlayMode() && !unsavedPlay.RequestSceneReload(),
                "in-memory scene rejects reload without an authored source");
    ok &= Check(unsavedPlay.RequestSceneReload(other.string()),
                "an in-memory scene can still load a saved scene");
    unsavedPlay.StopPlayMode();

    Scene missingSource;
    ok &= Check(SceneSerializer::Deserialize(missingSource, source, error),
                "load scene before testing a removed source");
    Hephaestus::PlayModeManager missingPlay;
    missingPlay.SetScene(&missingSource);
    missingPlay.SetSceneReloadCallback([&](const std::string&, std::string& outError) {
        return Reconstruct(missingSource, source, outError);
    });
    ok &= Check(missingPlay.StartPlayMode(), "start Play Mode for missing-source check");
    fs::remove(source, ec);
    ok &= Check(missingPlay.RequestSceneReload() && missingPlay.ProcessSceneReload() &&
                    missingPlay.IsPaused() && EntityCount(missingSource) == 2,
                "missing source fails before teardown and freezes gameplay safely");
    missingPlay.StopPlayMode();

    ok &= PlaySnapshotRestoresAuthoredScene();

    // A script camera's roll must not stay on the editor view once the fly camera takes over again.
    Hephaestus::RenderCamera rendered;
    rendered.rollDeg = 180.0f;
    Hephaestus::EditorCameraController flyCamera;
    flyCamera.BuildRenderCamera(rendered);
    ok &= Check(rendered.rollDeg == 0.0f, "the editor camera clears roll left by a script camera");

    fs::remove_all(root, ec);
    if (ok) {
        std::cout << "RuntimeSceneLifecycleTests passed\n";
        return 0;
    }
    return 1;
}
