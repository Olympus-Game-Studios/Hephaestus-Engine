// Shared render scene: extraction, stable identity, incremental synchronization and lifetime. No GPU needed.
//
// HEPHAESTUS_RENDER_SCENE_COUNTS="1000,25000" overrides the scalability ladder.
// HEPHAESTUS_RENDER_SCENE_BENCH=1 also prints steady-state and dynamic synchronization timings.
#include "Gfx/GpuMeshLibrary.h"
#include "Render/RenderPreparation.h"
#include "Render/Renderer.h"
#include "Render/RenderScene.h"
#include "Scene/SceneSync.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using Hephaestus::RenderObject;
using Hephaestus::RenderObjectId;
using Hephaestus::RenderScene;
using Hephaestus::SceneSync;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << ": " #cond "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

bool SameMatrix(const Mat4& a, const Mat4& b) { return std::memcmp(a.m, b.m, sizeof(a.m)) == 0; }

double MsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

Entity AddMesh(Scene& scene, const std::string& name, const Vec3& position, size_t meshHandle = 3)
{
    Entity entity = scene.CreateEntity(name);
    entity.GetComponent<TransformComponent>().position = position;
    auto& mesh = entity.AddComponent<MeshRendererComponent>();
    mesh.meshHandle = meshHandle;
    mesh.meshAssetPath = "builtin://cube";
    mesh.localBounds = AABB(Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f));
    return entity;
}

void ExpectMatchesFresh(SceneSync& renderScene, Scene& scene, const char* where)
{
    const std::string difference = renderScene.CompareWithFreshExtraction(scene, {true});
    if (!difference.empty()) {
        std::cerr << "[FAIL] " << where << ": incremental state differs from a fresh extraction: " << difference << "\n";
        ++g_failures;
    }
}

void InitialExtraction()
{
    Scene scene("Initial");
    Entity parent = scene.CreateEntity("Parent");
    parent.GetComponent<TransformComponent>().position = Vec3(1, 2, 3);
    parent.GetComponent<TransformComponent>().rotation = Vec3(0.1f, 0.2f, 0.3f);
    Entity a = AddMesh(scene, "A", Vec3(0, 1, 0));
    Entity b = AddMesh(scene, "B", Vec3(2, 0, 0));
    scene.SetParent(b, parent);
    Entity light = scene.CreateEntity("Sun");
    light.AddComponent<LightComponent>(LightComponent::CreateDirectional(Vec3(0, -1, 0)));
    light.GetComponent<TransformComponent>().rotation = Vec3(-0.7f, 0.3f, 0.0f);
    Entity env = scene.CreateEntity("Environment");
    env.AddComponent<EnvironmentComponent>().post.bloomIntensity = 0.5f;
    Entity camera = scene.CreateEntity("Camera");
    camera.AddComponent<CameraComponent>(CameraComponent::CreateActive());

    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});
    CHECK(renderScene.Objects().size() == 2);
    CHECK(renderScene.Stats().fullRebuild);
    CHECK(renderScene.Stats().created == 2);

    // Same order as the registry view the passes used to walk, and bit-identical world matrices.
    size_t i = 0;
    for (entt::entity handle : scene.GetRegistry().view<TransformComponent, MeshRendererComponent>()) {
        CHECK(i < renderScene.Objects().size() && renderScene.Objects()[i]->entityId == static_cast<Hephaestus::RenderId>(handle));
        const RenderObject* object = renderScene.FindByEntity(handle);
        CHECK(object && SameMatrix(object->world, scene.GetWorldTransform(Entity(handle, &scene))));
        CHECK(object && SameMatrix(object->model, object->world));
        ++i;
    }
    const RenderObject* objectA = renderScene.FindByEntity(a);
    CHECK(objectA && objectA->meshParts.size() == 1 && objectA->meshParts[0] == 3);
    CHECK(objectA && renderScene.Path(objectA->meshAsset) == "builtin://cube");
    CHECK(objectA && objectA->worldBounds.min.y == 0.5f && objectA->worldBounds.max.y == 1.5f);
    CHECK(objectA && !objectA->historyValid);
    CHECK(renderScene.ParentOf(static_cast<uint32_t>(b)) == static_cast<uint32_t>(parent) &&
          renderScene.ParentOf(static_cast<uint32_t>(a)) == Hephaestus::kNoRenderId);
    CHECK(renderScene.ParentOf(Hephaestus::kNoRenderId) == Hephaestus::kNoRenderId);

    CHECK(renderScene.Lights().size() == 1);
    CHECK(renderScene.Lights().size() == 1 && renderScene.Lights()[0].hasTransform &&
          SameMatrix(renderScene.Lights()[0].world, scene.GetWorldTransform(light)));
    CHECK(renderScene.Environment() && renderScene.Environment()->post.bloomIntensity == 0.5f);
    CHECK(renderScene.ViewCamera() && renderScene.ViewCamera()->id == static_cast<uint32_t>(camera));
    CHECK(renderScene.Cameras().size() == 1);
    // Editor icons: the light and the environment (cameras show a mesh instead).
    CHECK(renderScene.EditorIcons().size() == 2);
    ExpectMatchesFresh(renderScene, scene, __func__);
}

// MaterialComponent's comparison is written by hand for speed: every kind of field must still count as a change.
void EveryMaterialFieldIsCompared()
{
    using Change = void (*)(MaterialComponent&);
    const Change changes[] = {
        [](MaterialComponent& m) { m.albedo.x = 0.5f; }, [](MaterialComponent& m) { m.refraction = 1.0f; },
        [](MaterialComponent& m) { m.emissiveLight = 1.0f; },
        [](MaterialComponent& m) { m.blendMode = MaterialBlendMode::Masked; }, [](MaterialComponent& m) { m.aoChannel = 2; },
        [](MaterialComponent& m) { m.worldTextureScale = 2.0f; }, [](MaterialComponent& m) { m.useAlbedoTexture = true; },
        [](MaterialComponent& m) { m.useWorldAlignedTexture = true; }, [](MaterialComponent& m) { m.albedoTexturePath = "a"; },
        [](MaterialComponent& m) { m.normalTexturePath = "a"; }, [](MaterialComponent& m) { m.roughnessTexturePath = "a"; },
        [](MaterialComponent& m) { m.metallicTexturePath = "a"; }, [](MaterialComponent& m) { m.aoTexturePath = "a"; },
        [](MaterialComponent& m) { m.lightmapTexturePath = "a"; }, [](MaterialComponent& m) { m.emissiveTexturePath = "a"; },
        [](MaterialComponent& m) { m.useEmissiveTexture = true; }, [](MaterialComponent& m) { m.layers.resize(1); },
        [](MaterialComponent& m) { m.deformWave.phase = 1.0f; }, [](MaterialComponent& m) { m.deformSpread = 1.0f; }};
    CHECK(MaterialComponent() == MaterialComponent());
    for (const Change change : changes) {
        MaterialComponent changed;
        change(changed);
        CHECK(changed != MaterialComponent() && changed == MaterialComponent(changed));
    }
}

void StableIdentityAndNoOp()
{
    Scene scene("Stable");
    for (int i = 0; i < 50; ++i) AddMesh(scene, "M" + std::to_string(i), Vec3(float(i), 0, 0));
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    std::vector<RenderObjectId> ids;
    for (const RenderObject* object : renderScene.Objects()) ids.push_back(object->id);
    renderScene.Synchronize(scene); // first steady sync may still grow scratch capacity
    const size_t memory = renderScene.Stats().memoryBytes;

    renderScene.Synchronize(scene);
    const auto& stats = renderScene.Stats();
    CHECK(!stats.fullRebuild);
    CHECK(stats.created == 0 && stats.destroyed == 0);
    CHECK(stats.transformChanged == 0 && stats.contentChanged == 0 && stats.posesChanged == 0);
    CHECK(stats.worldMatricesEvaluated == 0);
    CHECK(stats.memoryBytes == memory);
    for (size_t i = 0; i < ids.size(); ++i) {
        CHECK(renderScene.Objects()[i]->id == ids[i]);
        CHECK(renderScene.Objects()[i]->historyValid);
        CHECK(renderScene.IsValid(ids[i]));
    }
}

void DeletionAndRecreation()
{
    Scene scene("Delete");
    Entity a = AddMesh(scene, "A", Vec3(0, 0, 0));
    AddMesh(scene, "B", Vec3(1, 0, 0));
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    const RenderObjectId oldId = renderScene.FindByEntity(a)->id;
    const entt::entity oldHandle = a;

    scene.DestroyEntity(a);
    renderScene.Synchronize(scene);
    CHECK(renderScene.Stats().destroyed == 1);
    CHECK(renderScene.Objects().size() == 1);
    CHECK(!renderScene.IsValid(oldId));
    CHECK(renderScene.Find(oldId) == nullptr);
    CHECK(renderScene.FindByEntity(oldHandle) == nullptr);

    // EnTT reuses the slot with a new version: a new record, never the stale one.
    Entity reused = AddMesh(scene, "A2", Vec3(5, 0, 0));
    CHECK(entt::to_entity(static_cast<entt::entity>(reused)) == entt::to_entity(oldHandle));
    renderScene.Synchronize(scene);
    const RenderObject* object = renderScene.FindByEntity(reused);
    CHECK(object && object->id != oldId && !object->historyValid);
    CHECK(!renderScene.IsValid(oldId));
    CHECK(renderScene.FindByEntity(oldHandle) == nullptr);
    ExpectMatchesFresh(renderScene, scene, __func__);
}

void ComponentAddAndRemove()
{
    Scene scene("Components");
    Entity e = scene.CreateEntity("E");
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    CHECK(renderScene.Objects().empty());

    auto& mesh = e.AddComponent<MeshRendererComponent>();
    mesh.meshHandle = 1;
    renderScene.Synchronize(scene);
    CHECK(renderScene.Stats().created == 1);
    const RenderObjectId id = renderScene.FindByEntity(e)->id;
    CHECK(!renderScene.FindByEntity(e)->material);

    e.AddComponent<MaterialComponent>(Vec3(0.2f, 0.4f, 0.6f));
    renderScene.Synchronize(scene);
    const RenderObject* object = renderScene.FindByEntity(e);
    CHECK(object && object->id == id && object->material && object->material->albedo.y == 0.4f);
    CHECK(renderScene.Stats().contentChanged == 1);
    const MaterialComponent* copy = object ? object->material.get() : nullptr;

    e.GetComponent<MaterialComponent>().roughness = 0.9f;
    renderScene.Synchronize(scene);
    object = renderScene.FindByEntity(e);
    CHECK(object && object->material.get() == copy); // updated in place: stable address for renderer keys
    CHECK(object && object->material && object->material->roughness == 0.9f);

    e.RemoveComponent<MaterialComponent>();
    renderScene.Synchronize(scene);
    CHECK(renderScene.FindByEntity(e) && !renderScene.FindByEntity(e)->material);

    e.AddComponent<CharacterControllerComponent>();
    renderScene.Synchronize(scene);
    CHECK(renderScene.FindByEntity(e) && renderScene.FindByEntity(e)->Has(Hephaestus::kRenderCharacterController));

    e.RemoveComponent<MeshRendererComponent>();
    renderScene.Synchronize(scene);
    CHECK(renderScene.Objects().empty() && !renderScene.IsValid(id));

    e.AddComponent<LightComponent>(LightComponent::CreatePoint());
    renderScene.Synchronize(scene);
    CHECK(renderScene.Lights().size() == 1 && renderScene.Stats().tracedLights == 0);
    e.GetComponent<LightComponent>().rayTracedShadows = true;
    renderScene.Synchronize(scene);
    CHECK(renderScene.Stats().tracedLights == 1);
    e.RemoveComponent<LightComponent>();
    renderScene.Synchronize(scene);
    CHECK(renderScene.Stats().tracedLights == 0);
    CHECK(renderScene.Lights().empty());
}

void TransformSynchronization()
{
    Scene scene("Transforms");
    Entity e = AddMesh(scene, "E", Vec3(0, 0, 0));
    AddMesh(scene, "Still", Vec3(3, 0, 0));
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    const Mat4 before = renderScene.FindByEntity(e)->world;

    e.GetComponent<TransformComponent>().position = Vec3(4, 5, 6);
    renderScene.Synchronize(scene);
    const RenderObject* object = renderScene.FindByEntity(e);
    CHECK(renderScene.Stats().transformChanged == 1);
    CHECK(object && SameMatrix(object->world, scene.GetWorldTransform(e)));
    CHECK(object && SameMatrix(object->previousWorld, before));
    CHECK(object && object->worldBounds.min.x == 3.5f);

    renderScene.Synchronize(scene); // no motion: previous catches up
    object = renderScene.FindByEntity(e);
    CHECK(renderScene.Stats().transformChanged == 0);
    CHECK(object && SameMatrix(object->previousWorld, object->world));
}

// The previous world matrix is what motion vectors are built from: it must be the last synchronization's world while an
// object moves and equal to the current one as soon as it stops, whatever else happens to the object meanwhile.
void MotionHistory()
{
    Scene scene("Motion");
    Entity e = AddMesh(scene, "E", Vec3(0, 0, 0));
    Entity still = AddMesh(scene, "Still", Vec3(3, 0, 0));
    e.AddComponent<MaterialComponent>();
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    auto settled = [&](Entity entity) {
        const RenderObject* object = renderScene.FindByEntity(entity);
        return object && SameMatrix(object->previousWorld, object->world);
    };
    auto move = [&](Entity entity, float x) { entity.GetComponent<TransformComponent>().position.x = x; };
    CHECK(settled(e) && !renderScene.FindByEntity(e)->historyValid); // new: no motion and no history

    // Moving every frame: previous is always exactly one synchronization behind.
    for (int frame = 1; frame <= 3; ++frame) {
        const Mat4 before = renderScene.FindByEntity(e)->world;
        move(e, float(frame));
        renderScene.Synchronize(scene);
        const RenderObject* object = renderScene.FindByEntity(e);
        CHECK(object->historyValid && SameMatrix(object->previousWorld, before) && !SameMatrix(object->world, before));
        CHECK(settled(still));
    }

    // It stops, and something else about it changes in the same synchronization, then nothing changes.
    e.GetComponent<MaterialComponent>().roughness = 0.9f;
    renderScene.Synchronize(scene);
    CHECK(renderScene.Stats().contentChanged == 1 && settled(e));
    renderScene.Synchronize(scene);
    CHECK(settled(e));

    // It stops while its material keeps changing.
    move(e, 10.0f);
    renderScene.Synchronize(scene);
    for (int frame = 0; frame < 3; ++frame) {
        e.GetComponent<MaterialComponent>().roughness = 0.1f * static_cast<float>(frame);
        renderScene.Synchronize(scene);
        CHECK(settled(e));
    }

    // Removed right after moving; the object that takes its slot starts with no motion and no history.
    move(e, 20.0f);
    renderScene.Synchronize(scene);
    const uint32_t slot = renderScene.FindByEntity(e)->id.index;
    scene.DestroyEntity(e);
    renderScene.Synchronize(scene);
    Entity next = AddMesh(scene, "Next", Vec3(-5, 0, 0));
    renderScene.Synchronize(scene);
    CHECK(renderScene.FindByEntity(next)->id.index == slot && settled(next));
    CHECK(!renderScene.FindByEntity(next)->historyValid && settled(still));
}

void HierarchyUpdates()
{
    Scene scene("Hierarchy");
    Entity root = scene.CreateEntity("Root");
    Entity middle = scene.CreateEntity("Middle"); // no mesh: transforms only
    Entity leaf = AddMesh(scene, "Leaf", Vec3(0, 1, 0));
    scene.SetParent(middle, root);
    scene.SetParent(leaf, middle);
    SceneSync renderScene;
    renderScene.Synchronize(scene);

    root.GetComponent<TransformComponent>().position = Vec3(10, 0, 0);
    middle.GetComponent<TransformComponent>().rotation = Vec3(0, 1.0f, 0);
    renderScene.Synchronize(scene);
    CHECK(SameMatrix(renderScene.FindByEntity(leaf)->world, scene.GetWorldTransform(leaf)));
    CHECK(renderScene.Stats().transformChanged == 1);

    scene.RemoveParent(leaf);
    renderScene.Synchronize(scene);
    CHECK(SameMatrix(renderScene.FindByEntity(leaf)->world, scene.GetWorldTransform(leaf)));

    scene.SetParent(leaf, root, true);
    renderScene.Synchronize(scene);
    CHECK(SameMatrix(renderScene.FindByEntity(leaf)->world, scene.GetWorldTransform(leaf)));

    // Destroying a parent reparents its children to the root.
    scene.DestroyEntity(root);
    renderScene.Synchronize(scene);
    CHECK(SameMatrix(renderScene.FindByEntity(leaf)->world, scene.GetWorldTransform(leaf)));
    ExpectMatchesFresh(renderScene, scene, __func__);
}

void MaterialOverridesAndMeshReplacement()
{
    Scene scene("Materials");
    Entity e = AddMesh(scene, "E", Vec3(0, 0, 0));
    auto& mesh = e.GetComponent<MeshRendererComponent>();
    mesh.submeshCount = 2;
    mesh.appliedMaterialPaths = {"materials/Red.hematerial", ""};
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    const RenderObject* object = renderScene.FindByEntity(e);
    CHECK(object && object->materialPaths.size() == 2);
    CHECK(object && renderScene.Path(object->materialPaths[0]) == "materials/Red.hematerial");
    CHECK(object && object->materialPaths[1] == 0);

    e.GetComponent<MeshRendererComponent>().appliedMaterialPaths[1] = "materials/Blue.hematerial";
    renderScene.Synchronize(scene);
    object = renderScene.FindByEntity(e);
    CHECK(renderScene.Stats().contentChanged == 1);
    CHECK(object && renderScene.Path(object->materialPaths[1]) == "materials/Blue.hematerial");
    // Identical paths share one id: a grouping key for batching.
    Entity other = AddMesh(scene, "Other", Vec3(1, 0, 0));
    other.GetComponent<MeshRendererComponent>().appliedMaterialPaths = {"materials/Red.hematerial"};
    renderScene.Synchronize(scene);
    CHECK(renderScene.FindByEntity(other)->materialPaths[0] == renderScene.FindByEntity(e)->materialPaths[0]);

    // Mesh replacement (re-import or a different asset): new handle, parts and bounds.
    auto& replaced = e.GetComponent<MeshRendererComponent>();
    replaced.SetMesh(9, AABB(Vec3(-2, -2, -2), Vec3(2, 2, 2)), "assets/meshes/Rock.glb", true, 1);
    renderScene.Synchronize(scene);
    object = renderScene.FindByEntity(e);
    CHECK(object && object->meshHandle == 9 && object->meshParts == std::vector<size_t>{9});
    CHECK(object && renderScene.Path(object->meshAsset) == "assets/meshes/Rock.glb");
    CHECK(object && object->worldBounds.max.x == 2.0f);

    // Asset reload that keeps the handle changes nothing in the scene (the renderer swaps the GPU data).
    renderScene.Synchronize(scene);
    CHECK(renderScene.Stats().contentChanged == 0);

    // Skinned parts uploaded again by a reload.
    e.GetComponent<MeshRendererComponent>().meshPartHandles = {11, 12};
    renderScene.Synchronize(scene);
    object = renderScene.FindByEntity(e);
    CHECK(object && (object->meshParts == std::vector<size_t>{11, 12}));
    ExpectMatchesFresh(renderScene, scene, __func__);
}

void AnimationAndSkinning()
{
    Scene scene("Skinning");
    Entity e = AddMesh(scene, "Character", Vec3(0, 0, 0));
    auto& mesh = e.GetComponent<MeshRendererComponent>();
    mesh.runtimeGenerated = true;
    mesh.meshPartHandles = {4, 5};
    auto& character = e.AddComponent<CharacterComponent>();
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    const RenderObject* object = renderScene.FindByEntity(e);
    CHECK(object && object->Has(Hephaestus::kRenderCharacter) && !object->pose);
    CHECK(object && object->RayTraceEligible() && !object->ProbeStatic());

    character.runtimeReady = true;
    character.bonePalette.assign(3, Mat4::Identity());
    character.worldPose.assign(3, Mat4::Identity());
    character.worldPose[1].m[13] = -0.9f; // a foot below the origin lifts the draw matrix
    renderScene.Synchronize(scene);
    object = renderScene.FindByEntity(e);
    CHECK(object && object->pose && object->pose->bonePalette.size() == 3);
    const uint64_t version = object && object->pose ? object->pose->version : 0;
    CHECK(version > 0);
    CHECK(object && object->model.m[13] == 0.9f && object->world.m[13] == 0.0f);
    CHECK(renderScene.Stats().posesChanged == 1);

    renderScene.Synchronize(scene); // unchanged pose: same version, nothing to upload
    CHECK(renderScene.FindByEntity(e)->pose->version == version);
    CHECK(renderScene.Stats().posesChanged == 0);

    character.bonePalette[2].m[12] = 0.25f;
    renderScene.Synchronize(scene);
    CHECK(renderScene.FindByEntity(e)->pose->version == version + 1);
    CHECK(renderScene.FindByEntity(e)->pose->bonePalette[2].m[12] == 0.25f);

    character.runtimeReady = false;
    renderScene.Synchronize(scene);
    CHECK(!renderScene.FindByEntity(e)->pose);
    ExpectMatchesFresh(renderScene, scene, __func__);
}

void VisibilityAndEligibility()
{
    Scene scene("Eligibility");
    Entity hidden = AddMesh(scene, "Hidden", Vec3(0, 0, 0));
    hidden.GetComponent<MeshRendererComponent>().visible = false;
    Entity noShadow = AddMesh(scene, "NoShadow", Vec3(1, 0, 0));
    noShadow.GetComponent<MeshRendererComponent>().castShadows = false;
    Entity viewModel = AddMesh(scene, "ViewModel", Vec3(2, 0, 0));
    viewModel.GetComponent<MeshRendererComponent>().viewModel = true;
    Entity editorOnly = AddMesh(scene, "EditorOnly", Vec3(3, 0, 0));
    Entity offscreen = AddMesh(scene, "Offscreen", Vec3(7, 0, 0));
    offscreen.GetComponent<MeshRendererComponent>().renderTarget = "monitor";
    editorOnly.GetComponent<MeshRendererComponent>().hideInGame = true;
    Entity dynamic = AddMesh(scene, "Dynamic", Vec3(4, 0, 0));
    auto& body = dynamic.AddComponent<RigidBodyComponent>();
    body.isStatic = false;
    body.mass = 1.0f;
    Entity noMesh = AddMesh(scene, "NoMesh", Vec3(5, 0, 0), MeshRendererComponent::InvalidMesh);
    Entity plain = AddMesh(scene, "Plain", Vec3(6, 0, 0));

    SceneSync renderScene;
    renderScene.Synchronize(scene);
    auto get = [&](Entity e) { return renderScene.FindByEntity(e); };
    CHECK(!get(hidden)->ShadowEligible() && !get(hidden)->RayTraceEligible());
    CHECK(!get(noShadow)->ShadowEligible() && get(noShadow)->RayTraceEligible());
    CHECK(!get(viewModel)->ShadowEligible() && !get(viewModel)->RayTraceEligible());
    CHECK(get(offscreen)->Has(Hephaestus::kRenderToTarget) && renderScene.Path(get(offscreen)->renderTarget) == "monitor");
    CHECK(!get(offscreen)->ShadowEligible() && !get(offscreen)->RayTraceEligible() && !get(offscreen)->ProbeStatic());
    CHECK(get(editorOnly)->ShadowEligible() && !get(editorOnly)->RayTraceEligible());
    CHECK(get(dynamic)->RayTraceEligible() && !get(dynamic)->ProbeStatic());
    CHECK(!get(noMesh)->Has(Hephaestus::kRenderHasMesh) && !get(noMesh)->ShadowEligible());
    CHECK(get(plain)->ShadowEligible() && get(plain)->RayTraceEligible() && get(plain)->ProbeStatic());

    hidden.GetComponent<MeshRendererComponent>().visible = true;
    renderScene.Synchronize(scene);
    CHECK(get(hidden)->ShadowEligible());
    CHECK(renderScene.Stats().contentChanged == 1);

    offscreen.GetComponent<MeshRendererComponent>().renderTarget = "mirror";
    renderScene.Synchronize(scene);
    CHECK(renderScene.Path(get(offscreen)->renderTarget) == "mirror" && renderScene.Stats().contentChanged == 1);
    offscreen.GetComponent<MeshRendererComponent>().renderTarget.clear();
    renderScene.Synchronize(scene);
    CHECK(!get(offscreen)->Has(Hephaestus::kRenderToTarget) && get(offscreen)->ShadowEligible());
    ExpectMatchesFresh(renderScene, scene, "render targets");
}

void SceneSwitchingAndUnloading()
{
    Scene first("First");
    AddMesh(first, "A", Vec3(0, 0, 0));
    Scene second("Second");
    AddMesh(second, "B", Vec3(0, 0, 0));
    AddMesh(second, "C", Vec3(1, 0, 0));

    SceneSync renderScene;
    renderScene.Synchronize(first);
    const RenderObjectId firstId = renderScene.Objects()[0]->id;
    renderScene.Synchronize(second);
    CHECK(renderScene.Stats().fullRebuild);
    CHECK(renderScene.Objects().size() == 2);
    CHECK(!renderScene.IsValid(firstId)); // same slot index, newer generation
    CHECK(renderScene.SceneName() == "Second");

    // A scene reconstructed from its source starts over too.
    const RenderObjectId secondId = renderScene.Objects()[0]->id;
    second.MarkReconstructedFromSource();
    renderScene.Synchronize(second);
    CHECK(renderScene.Stats().fullRebuild && !renderScene.IsValid(secondId));

    second.Clear(); // unload
    renderScene.Synchronize(second);
    CHECK(renderScene.Objects().empty() && renderScene.Lights().empty());

    renderScene.Reset();
    CHECK(renderScene.Objects().empty() && renderScene.Stats().objects == 0);

    // Switching from a large scene to a small one must not keep the large scene's storage.
    Scene large("Large");
    for (int i = 0; i < 2000; ++i) AddMesh(large, "L", Vec3(float(i), 0, 0));
    renderScene.Synchronize(large);
    const size_t largeMemory = renderScene.Stats().memoryBytes;
    Scene small("Small");
    AddMesh(small, "S", Vec3(0, 0, 0));
    renderScene.Synchronize(small);
    CHECK(renderScene.Stats().memoryBytes * 20 < largeMemory);
}

void PlayModeTransitions()
{
    Scene scene("Play");
    Entity e = AddMesh(scene, "Hero", Vec3(0, 0, 0));
    Entity light = scene.CreateEntity("Lamp");
    light.AddComponent<LightComponent>(LightComponent::CreatePoint());
    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});

    // Enter: snapshot, then gameplay moves and spawns things.
    const std::string snapshot = SceneSerializer(scene).SerializeToString();
    e.GetComponent<TransformComponent>().position = Vec3(3, 0, 0);
    AddMesh(scene, "Spawned", Vec3(0, 2, 0));
    renderScene.Synchronize(scene, {true});
    CHECK(renderScene.Objects().size() == 2);
    ExpectMatchesFresh(renderScene, scene, "PlayModeTransitions (playing)");

    // Leave: restore from the snapshot in place, as PlayModeManager does, with the host's reset.
    scene.Clear();
    CHECK(SceneSerializer::DeserializeFromString(scene, snapshot));
    renderScene.Reset();
    renderScene.Synchronize(scene, {true});
    CHECK(renderScene.Objects().size() == 1);
    CHECK(renderScene.Objects().size() == 1 && renderScene.Objects()[0]->world.m[12] == 0.0f);
    ExpectMatchesFresh(renderScene, scene, "PlayModeTransitions (restored)");

    // Repeated transitions without a host reset are still consistent (diffed against the registry).
    for (int round = 0; round < 3; ++round) {
        const std::string again = SceneSerializer(scene).SerializeToString();
        AddMesh(scene, "Temp", Vec3(float(round), 0, 0));
        renderScene.Synchronize(scene, {true});
        scene.Clear();
        CHECK(SceneSerializer::DeserializeFromString(scene, again));
        renderScene.Synchronize(scene, {true});
        ExpectMatchesFresh(renderScene, scene, "PlayModeTransitions (repeated)");
    }
}

void ParticlesAndProbeVolumes()
{
    Scene scene("Particles");
    Entity emitter = scene.CreateEntity("Sparks");
    auto& component = emitter.AddComponent<ParticleEmitterComponent>();
    component.materialPath = "materials/Spark.hematerial";
    Entity volume = scene.CreateEntity("Probes");
    volume.AddComponent<ProbeVolumeComponent>().bakePath = "probes.hpprobes";
    volume.GetComponent<TransformComponent>().position = Vec3(1, 2, 3);
    SceneSync renderScene;
    renderScene.Synchronize(scene);
    CHECK(renderScene.ParticleEmitters().empty()); // nothing alive to draw
    CHECK(renderScene.ProbeVolumes().size() == 1 && renderScene.ProbeVolumes()[0].world.m[13] == 2.0f);

    component.particles.resize(4);
    component.particles[2].position = Vec3(0, 7, 0);
    renderScene.Synchronize(scene);
    CHECK(renderScene.ParticleEmitters().size() == 1);
    CHECK(renderScene.ParticleEmitters().size() == 1 && renderScene.ParticleEmitters()[0].particles.size() == 4 &&
          renderScene.ParticleEmitters()[0].particles[2].position.y == 7.0f &&
          renderScene.Path(renderScene.ParticleEmitters()[0].materialPath) == "materials/Spark.hematerial");
}

// Deterministic random edits, each followed by a comparison with a fresh full extraction.
void RandomEditsMatchFreshExtraction()
{
    Scene scene("Random");
    std::vector<entt::entity> live;
    for (int i = 0; i < 64; ++i) live.push_back(AddMesh(scene, "R" + std::to_string(i), Vec3(float(i), 0, 0)));
    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});
    uint32_t rng = 12345;
    auto next = [&]() { return rng = rng * 1664525u + 1013904223u, rng >> 8; };
    for (int step = 0; step < 300; ++step) {
        const uint32_t op = next() % 7;
        if (live.empty()) live.push_back(AddMesh(scene, "N", Vec3(0, 0, 0)));
        Entity target(live[next() % live.size()], &scene);
        switch (op) {
        case 0: target.GetComponent<TransformComponent>().position.x += 0.5f; break;
        case 1: target.GetComponent<MeshRendererComponent>().visible ^= true; break;
        case 2: {
            Entity parent(live[next() % live.size()], &scene);
            scene.SetParent(target, parent);
            break;
        }
        case 3:
            scene.DestroyEntity(target);
            live.erase(std::find(live.begin(), live.end(), static_cast<entt::entity>(target)));
            break;
        case 4: live.push_back(AddMesh(scene, "S" + std::to_string(step), Vec3(0, float(step), 0))); break;
        case 5: target.GetComponent<MeshRendererComponent>().meshHandle = next() % 5; break;
        case 6: target.AddComponent<MaterialComponent>().metallic = float(next() % 3) * 0.5f; break;
        }
        renderScene.Synchronize(scene, {true});
        if (step % 10 == 0) ExpectMatchesFresh(renderScene, scene, "RandomEdits");
    }
    ExpectMatchesFresh(renderScene, scene, "RandomEdits (final)");
}

std::vector<int> LadderCounts()
{
    std::vector<int> counts = {1000, 5000, 10000, 25000};
    if (const char* text = std::getenv("HEPHAESTUS_RENDER_SCENE_COUNTS")) {
        counts.clear();
        std::stringstream in(text);
        for (std::string item; std::getline(in, item, ',');) counts.push_back(std::stoi(item));
    }
    return counts;
}

// Same shape as the load ladder (tools/rendering_baseline.py, SceneLoadScaling): every 10th entity parented.
void BuildLadderScene(Scene& scene, int count)
{
    std::vector<Entity> entities;
    entities.reserve(count);
    for (int i = 0; i < count; ++i) {
        Entity e = AddMesh(scene, "Sphere_" + std::to_string(i), Vec3(float(i % 100), 0.5f, float(i / 100)));
        e.GetComponent<TransformComponent>().scale = Vec3(0.9f, 0.9f, 0.9f);
        e.AddComponent<MaterialComponent>(Vec3(0.7f, 0.3f, 0.6f));
        if (i % 10 == 9) scene.SetParent(e, entities[i - 1]);
        entities.push_back(e);
    }
}

struct FakeMeshBounds : Hephaestus::RenderMeshBoundsSource {
    float extent = 1.0f;
    uint64_t revision = 1;
    bool MeshBounds(size_t handle, Hephaestus::RenderMeshBounds& out) const override
    {
        if (handle > 8) return false;
        out.bounds = AABB(Vec3(-extent, -extent, -extent), Vec3(extent, extent, extent));
        return true;
    }
    uint64_t MeshBoundsRevision() const override { return revision; }
};

bool Contains(const std::vector<RenderObjectId>& ids, RenderObjectId id)
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// A5.2: a static scene costs a comparison and writes nothing; the change lists are empty.
void UnchangedSceneWritesNothing()
{
    Scene scene("Static");
    BuildLadderScene(scene, 9000); // large enough for the comparison to run on several threads
    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});
    CHECK(renderScene.ChangedObjects().size() == 9000);
    renderScene.Synchronize(scene, {true}); // created records validate their history once
    std::vector<uint64_t> changed;
    for (const RenderObject* object : renderScene.Objects()) changed.push_back(object->changedSync);
    for (int frame = 0; frame < 3; ++frame) {
        renderScene.Synchronize(scene, {true});
        const auto& stats = renderScene.Stats();
        CHECK(stats.created == 0 && stats.destroyed == 0 && stats.transformChanged == 0 && stats.contentChanged == 0);
        CHECK(stats.recordsUpdated == 0 && renderScene.ChangedObjects().empty() && renderScene.DestroyedObjects().empty());
        CHECK(!stats.removalScan && stats.worldMatricesEvaluated == 0);
        CHECK(stats.entitiesVisited == 2 * 9000); // every transform and every mesh instance is still compared
    }
    for (size_t i = 0; i < changed.size(); ++i) {
        CHECK(renderScene.Objects()[i]->changedSync == changed[i] && renderScene.Objects()[i]->historyValid);
    }
    ExpectMatchesFresh(renderScene, scene, __func__);
}

// Writes that bypass every notification (as scripts and plugins can make through the registry) are still found:
// in-place edits that keep a string's length, vector elements, values flipped and flipped back (undo, redo).
void InPlaceWritesAreFound()
{
    Scene scene("InPlace");
    std::vector<Entity> entities;
    for (int i = 0; i < 9000; ++i) {
        Entity e = AddMesh(scene, "Name_" + std::to_string(10000 + i), Vec3(float(i), 0, 0));
        auto& mesh = e.GetComponent<MeshRendererComponent>();
        mesh.meshAssetPath = "assets/meshes/LongEnoughForTheHeap.glb";
        mesh.appliedMaterialPaths = {"assets/materials/LongEnoughForTheHeap.hematerial"};
        e.AddComponent<MaterialComponent>().albedoTexturePath = "assets/textures/LongEnoughForTheHeap.png";
        entities.push_back(e);
    }
    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});
    renderScene.Synchronize(scene, {true});
    auto expectChanged = [&](Entity e, const char* what) {
        renderScene.Synchronize(scene, {true});
        const RenderObject* object = renderScene.FindByEntity(e);
        if (!object || !Contains(renderScene.ChangedObjects(), object->id) || renderScene.Stats().recordsUpdated != 1) {
            std::cerr << "[FAIL] InPlaceWritesAreFound: " << what << " was missed\n";
            ++g_failures;
        }
        ExpectMatchesFresh(renderScene, scene, what);
    };
    Entity e = entities[7777];
    e.GetComponent<MeshRendererComponent>().meshAssetPath[14] = 'Q';
    expectChanged(e, "mesh path character");
    e.GetComponent<MeshRendererComponent>().appliedMaterialPaths[0][17] = 'Q';
    expectChanged(e, "material path character");
    e.GetComponent<MaterialComponent>().albedoTexturePath[16] = 'Q';
    expectChanged(e, "texture path character");
    e.GetComponent<MaterialComponent>().roughness = 0.125f;
    expectChanged(e, "material value");
    e.GetComponent<MaterialComponent>().roughness = 0.5f; // undo
    expectChanged(e, "material undo");
    e.GetComponent<MeshRendererComponent>().castShadows = false;
    expectChanged(e, "flag");
    e.GetComponent<MeshRendererComponent>().localBounds.max.x = 0.75f;
    expectChanged(e, "authored bounds");
    e.GetComponent<TransformComponent>().scale.z = 2.0f;
    expectChanged(e, "scale");
    e.AddComponent<RigidBodyComponent>().isStatic = false;
    expectChanged(e, "dynamic body added");
    CHECK(renderScene.FindByEntity(e)->Has(Hephaestus::kRenderDynamicBody));
    e.GetComponent<RigidBodyComponent>().isStatic = true;
    expectChanged(e, "body made static");
}

// New geometry behind the handles (upload, hot reload) changes bounds of records whose components did not change.
void BoundsSourceRevisionUpdatesEveryRecord()
{
    Scene scene("Reload");
    BuildLadderScene(scene, 9000);
    FakeMeshBounds meshes;
    Hephaestus::RenderSceneSyncOptions options;
    options.meshBounds = &meshes;
    SceneSync renderScene;
    renderScene.Synchronize(scene, options);
    renderScene.Synchronize(scene, options);
    CHECK(renderScene.ChangedObjects().empty());
    meshes.extent = 2.0f;
    ++meshes.revision;
    renderScene.Synchronize(scene, options);
    CHECK(renderScene.ChangedObjects().size() == 9000);
    bool allGrew = true;
    for (const RenderObject* object : renderScene.Objects()) {
        allGrew &= !object->boundsUnknown && object->worldBounds.max.y - object->worldBounds.min.y > 3.0f;
    }
    CHECK(allGrew);
    const std::string difference = renderScene.CompareWithFreshExtraction(scene, options);
    CHECK(difference.empty());
}

// Random edits of every kind on a scene large enough for the threaded comparison, each sync compared against a
// fresh extraction: any missed change fails. Edited records must also be in the change list.
void LargeRandomEditsMatchFreshExtraction()
{
    Scene scene("LargeRandom");
    std::vector<entt::entity> live;
    for (int i = 0; i < 9000; ++i) {
        Entity e = AddMesh(scene, "Entity_" + std::to_string(100000 + i), Vec3(float(i % 97), 0, float(i / 97)));
        if (i % 3 == 0) e.AddComponent<MaterialComponent>().albedoTexturePath = "assets/textures/Shared_Albedo.png";
        if (i % 50 == 0) {
            auto& character = e.AddComponent<CharacterComponent>();
            character.runtimeReady = true;
            character.bonePalette.assign(4, Mat4::Identity());
            character.worldPose.assign(4, Mat4::Identity());
            if (i % 100 == 0) e.GetComponent<MeshRendererComponent>().runtimeGenerated = true;
        }
        if (i % 10 == 9) scene.SetParent(e, Entity(live.back(), &scene));
        live.push_back(e);
    }
    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});
    uint32_t rng = 777;
    auto next = [&]() { return rng = rng * 1664525u + 1013904223u, rng >> 8; };
#ifdef NDEBUG
    constexpr int kSteps = 120;
#else
    constexpr int kSteps = 12; // each step compares 9,000 records against a fresh extraction
#endif
    for (int step = 0; step < kSteps; ++step) {
        std::vector<entt::entity> edited; // entities whose record must change this sync
        const int edits = 1 + static_cast<int>(next() % 24);
        for (int k = 0; k < edits; ++k) {
            if (live.empty()) live.push_back(AddMesh(scene, "Refill", Vec3(0, 0, 0)));
            Entity target(live[next() % live.size()], &scene);
            if (!scene.GetRegistry().all_of<MeshRendererComponent>(target)) { // removed earlier: add it back
                auto& restored = target.AddComponent<MeshRendererComponent>();
                restored.meshHandle = 2;
                restored.meshAssetPath = "builtin://sphere";
                continue;
            }
            auto& mesh = target.GetComponent<MeshRendererComponent>();
            switch (next() % 14) {
            case 0: target.GetComponent<TransformComponent>().position.y += 0.25f; edited.push_back(target); break;
            case 1: target.GetComponent<TransformComponent>().rotation.x += 0.1f; edited.push_back(target); break;
            case 2: scene.SetParent(target, Entity(live[next() % live.size()], &scene)); break;
            case 3: scene.RemoveParent(target); break;
            case 4:
                scene.DestroyEntity(target);
                live.erase(std::find(live.begin(), live.end(), static_cast<entt::entity>(target)));
                break;
            case 5: live.push_back(AddMesh(scene, "Spawned_" + std::to_string(step), Vec3(1, float(k), 0))); break;
            case 6: mesh.castShadows = !mesh.castShadows; edited.push_back(target); break;
            case 7: mesh.visible = !mesh.visible; edited.push_back(target); break;
            case 8: mesh.meshHandle = next() % 6; break;
            case 9:
                if (auto* material = scene.GetRegistry().try_get<MaterialComponent>(target)) {
                    material->metallic += 0.125f;
                    edited.push_back(target);
                } else {
                    target.AddComponent<MaterialComponent>().opacity = 0.5f;
                    edited.push_back(target);
                }
                break;
            case 10:
                if (target.HasComponent<MaterialComponent>()) {
                    target.RemoveComponent<MaterialComponent>();
                    edited.push_back(target);
                }
                break;
            case 11:
                if (auto* character = scene.GetRegistry().try_get<CharacterComponent>(target)) {
                    character->bonePalette[next() % 4].m[12] += 0.5f;
                    character->worldPose[1].m[13] = -0.25f * float(next() % 4);
                    edited.push_back(target);
                }
                break;
            case 12: mesh.appliedMaterialPaths.assign(1, next() % 2 ? "assets/materials/A.hematerial" : ""); break;
            case 13: target.RemoveComponent<MeshRendererComponent>(); break;
            }
        }
        renderScene.Synchronize(scene, {true});
        for (entt::entity handle : edited) {
            const RenderObject* object = renderScene.FindByEntity(handle);
            if (object && !Contains(renderScene.ChangedObjects(), object->id)) {
                std::cerr << "[FAIL] LargeRandomEdits: edited record missing from the change list at step " << step
                          << "\n";
                ++g_failures;
                break;
            }
        }
        for (RenderObjectId id : renderScene.DestroyedObjects()) CHECK(!renderScene.IsValid(id));
        ExpectMatchesFresh(renderScene, scene, "LargeRandomEdits");
    }
}

void LargeSceneScalability()
{
    const bool bench = std::getenv("HEPHAESTUS_RENDER_SCENE_BENCH") != nullptr;
    double firstPerObject = 0.0;
    for (int count : LadderCounts()) {
        Scene scene("Ladder");
        BuildLadderScene(scene, count);
        SceneSync renderScene;
        auto start = std::chrono::steady_clock::now();
        renderScene.Synchronize(scene);
        const double extractMs = MsSince(start);
        CHECK(renderScene.Objects().size() == static_cast<size_t>(count));
        const double perObjectUs = extractMs * 1000.0 / count;

        // Steady state: nothing changed.
        constexpr int kFrames = 20;
        start = std::chrono::steady_clock::now();
        for (int f = 0; f < kFrames; ++f) renderScene.Synchronize(scene);
        const double noOpMs = MsSince(start) / kFrames;
        CHECK(renderScene.Stats().transformChanged == 0 && renderScene.Stats().worldMatricesEvaluated == 0);

        std::cout << "[RenderSceneScale] " << count << " objects: extract " << extractMs << " ms ("
                  << perObjectUs << " us/object), no-op sync " << noOpMs << " ms, memory "
                  << renderScene.Stats().memoryBytes / 1024 << " KiB\n";
        if (bench) {
            // The editor's sync also extracts billboard icons.
            renderScene.Synchronize(scene, {true});
            start = std::chrono::steady_clock::now();
            for (int f = 0; f < kFrames; ++f) renderScene.Synchronize(scene, {true});
            std::cout << "[RenderSceneBench] " << count << " objects: no-op sync with editor data " << MsSince(start) / kFrames
                      << " ms/frame\n";
            std::cout << "[RenderSceneWork] " << count << " objects, no-op: visited " << renderScene.Stats().entitiesVisited
                      << ", updated " << renderScene.Stats().recordsUpdated << ", removal scan "
                      << renderScene.Stats().removalScan << "\n";
            auto& registry = scene.GetRegistry();
            std::vector<entt::entity> handles;
            for (entt::entity h : registry.view<MeshRendererComponent>()) handles.push_back(h);
            // 10% of transforms change every frame.
            start = std::chrono::steady_clock::now();
            for (int f = 0; f < kFrames; ++f) {
                for (size_t i = f % 10; i < handles.size(); i += 10) {
                    registry.get<TransformComponent>(handles[i]).position.y += 0.01f;
                }
                renderScene.Synchronize(scene);
            }
            const double movingMs = MsSince(start) / kFrames;
            const uint32_t moved = renderScene.Stats().transformChanged;
            // All transforms change every frame.
            start = std::chrono::steady_clock::now();
            for (int f = 0; f < kFrames; ++f) {
                for (entt::entity h : handles) registry.get<TransformComponent>(h).rotation.y += 0.01f;
                renderScene.Synchronize(scene);
            }
            const double allMovingMs = MsSince(start) / kFrames;
            // 100 entities created and 100 destroyed every frame.
            start = std::chrono::steady_clock::now();
            uint32_t churnCreated = 0;
            for (int f = 0; f < kFrames; ++f) {
                for (int k = 0; k < 100; ++k) {
                    scene.DestroyEntity(Entity(handles.back(), &scene));
                    handles.pop_back();
                }
                for (int k = 0; k < 100; ++k) handles.insert(handles.begin(), AddMesh(scene, "Churn", Vec3(0, 0, 0)));
                renderScene.Synchronize(scene);
                churnCreated += renderScene.Stats().created;
            }
            const double churnMs = MsSince(start) / kFrames;
            std::cout << "[RenderSceneBench] " << count << " objects: 10% moving " << movingMs << " ms/frame ("
                      << moved << " changed), all moving " << allMovingMs << " ms/frame, churn 100+100 "
                      << churnMs << " ms/frame (" << churnCreated / kFrames << " created per sync, includes ECS edits)\n";
            ExpectMatchesFresh(renderScene, scene, "LargeSceneScalability (after churn)");
        }
        if (firstPerObject == 0.0) {
            firstPerObject = perObjectUs;
        } else if (perObjectUs > firstPerObject * 4.0 && extractMs > 20.0) {
            std::cerr << "[FAIL] extraction per-object cost grew from " << firstPerObject << " to " << perObjectUs
                      << " us at " << count << " objects\n";
            ++g_failures;
        }
    }
}

} // namespace

// A5.1: the records a renderer must prepare (materials, programs, pipelines) before drawing: everything when a scene
// is first seen, then only what was created or changed its content. Moving records and unchanged frames cost nothing.
void PreparationTracking()
{
    using Scope = Hephaestus::RenderPreparationTracker::Scope;
    Scene scene("Prepare");
    Entity a = AddMesh(scene, "A", Vec3(0, 0, 0));
    Entity b = AddMesh(scene, "B", Vec3(2, 0, 0));
    b.GetComponent<MeshRendererComponent>().appliedMaterialPaths = {"assets/materials/Rock.hematerial"};
    SceneSync renderScene;
    renderScene.Synchronize(scene, {true});
    Hephaestus::RenderPreparationTracker tracker;
    std::vector<const RenderObject*> records;
    CHECK(tracker.Collect(renderScene, records) == Scope::Scene);
    CHECK(records.size() == 2);

    records.clear();
    CHECK(tracker.Collect(renderScene, records) == Scope::None);
    renderScene.Synchronize(scene, {true});
    CHECK(tracker.Collect(renderScene, records) == Scope::None);
    CHECK(records.empty());

    // A moved record needs nothing new.
    a.GetComponent<TransformComponent>().position = Vec3(5, 0, 0);
    renderScene.Synchronize(scene, {true});
    CHECK(tracker.Collect(renderScene, records) == Scope::None);

    // A spawned record, then a material assignment on an existing one: only that record each time.
    Entity c = AddMesh(scene, "C", Vec3(4, 0, 0));
    renderScene.Synchronize(scene, {true});
    CHECK(tracker.Collect(renderScene, records) == Scope::Incremental);
    CHECK(records.size() == 1 && records[0]->entityId == static_cast<uint32_t>(c));
    records.clear();
    a.GetComponent<MeshRendererComponent>().appliedMaterialPaths = {"assets/materials/Graph.hematerial"};
    renderScene.Synchronize(scene, {true});
    CHECK(tracker.Collect(renderScene, records) == Scope::Incremental);
    CHECK(records.size() == 1 && records[0]->entityId == static_cast<uint32_t>(a));
    records.clear();

    // A destroyed record leaves nothing to prepare.
    scene.DestroyEntity(c);
    renderScene.Synchronize(scene, {true});
    CHECK(tracker.Collect(renderScene, records) == Scope::None);

    // Another scene loaded into the same RenderScene: every record again, under the new scene.
    Scene other("Other");
    AddMesh(other, "X", Vec3(0, 0, 0));
    AddMesh(other, "Y", Vec3(1, 0, 0));
    AddMesh(other, "Z", Vec3(2, 0, 0));
    renderScene.Synchronize(other, {true});
    CHECK(tracker.Collect(renderScene, records) == Scope::Scene);
    CHECK(records.size() == 3);
    records.clear();

    // Another RenderScene (a second view or host), or a tracker reset: the whole scene.
    SceneSync second;
    second.Synchronize(scene, {true});
    CHECK(tracker.Collect(second, records) == Scope::Scene);
    CHECK(records.size() == 2);
    records.clear();
    tracker.Reset();
    CHECK(tracker.Collect(second, records) == Scope::Scene);
    CHECK(records.size() == 2);
}

// The renderer interface without a device: registration, identity, the scene inputs it hands hosts, comparison
// switches, and that a failed Init leaves nothing behind.
void CheckRendererWithoutDevice(const Hephaestus::RendererProfile& profile);
void RendererInterfaceContract()
{
    using namespace Hephaestus;
    const std::vector<RendererRegistration>& registrations = RegisteredRenderers();
    CHECK(registrations.size() == 2);
    CHECK(!registrations.empty() && registrations.front().profile().id == StandardRendererProfile().id);
    CHECK(!registrations.empty() && registrations.front().profile().implemented);
    CHECK(CreateRenderer("no-such-renderer") == nullptr);
    CHECK(CreateRenderer("spectra.reference") == nullptr); // planned, not available
    CHECK(CreateRenderer("standard") != nullptr);          // the id before Standard Performance existed
    CHECK(&CreateRenderer()->Profile() == &StandardRendererProfile());
    // Every registration can be made by its id and keeps the contract without a device.
    for (const RendererRegistration& registration : registrations) CheckRendererWithoutDevice(registration.profile());
}

void CheckRendererWithoutDevice(const Hephaestus::RendererProfile& profile)
{
    using namespace Hephaestus;
    std::unique_ptr<Renderer> renderer = CreateRenderer(profile.id);
    CHECK(renderer != nullptr);
    if (!renderer) return;
    CHECK(profile.implemented && &renderer->Profile() == &profile);
    CHECK(!renderer->IsInitialized());
    CHECK(!renderer->Init({}));
    CHECK(!renderer->IsInitialized());
    CHECK(renderer->EditorFeatures() == nullptr);

    // Meshes need a device: uploads fail cleanly instead of reaching Vulkan.
    MeshData quad;
    quad.vertices.resize(3);
    quad.indices = {0, 1, 2};
    CHECK(renderer->Meshes().AddStaticMesh("quad", quad, "test://quad", false) == MeshRendererComponent::InvalidMesh);
    CHECK(renderer->Meshes().GetMeshHandle("test://quad") == SIZE_MAX);
    CHECK(renderer->Meshes().GetMeshCount() == 0);

    // Hosts synchronize with what the renderer resolves: its mesh bounds and its material store.
    const RenderSceneSyncOptions options = renderer->SceneSyncOptions(true);
    CHECK(options.editorData);
    CHECK(options.meshBounds == &renderer->Meshes());
    CHECK(options.materials && options.materials == renderer->Materials());
    Scene scene;
    Entity entity = scene.CreateEntity("Mesh");
    entity.AddComponent<MeshRendererComponent>().meshAssetPath = "builtin://cube";
    SceneSync renderScene;
    renderScene.Synchronize(scene, options);
    CHECK(renderScene.Objects().size() == 1);
    CHECK(renderScene.SyncedMeshBoundsRevision() == renderer->Meshes().MeshBoundsRevision());

    RendererOptimizations optimizations = renderer->GetOptimizations();
    optimizations.visibility = VisibilityMode::Off;
    optimizations.shadowCulling = VisibilityMode::Linear;
    optimizations.instancing = false;
    optimizations.materialCache = false;
    renderer->SetOptimizations(optimizations);
    const RendererOptimizations roundTrip = renderer->GetOptimizations();
    CHECK(roundTrip.visibility == VisibilityMode::Off && roundTrip.shadowCulling == VisibilityMode::Linear);
    CHECK(!roundTrip.instancing && !roundTrip.materialCache);

    renderer->Shutdown();
    renderer->Shutdown();
    CHECK(!renderer->IsInitialized());
}

int main()
{
    PreparationTracking();
    InitialExtraction();
    EveryMaterialFieldIsCompared();
    StableIdentityAndNoOp();
    DeletionAndRecreation();
    ComponentAddAndRemove();
    TransformSynchronization();
    MotionHistory();
    HierarchyUpdates();
    MaterialOverridesAndMeshReplacement();
    AnimationAndSkinning();
    VisibilityAndEligibility();
    SceneSwitchingAndUnloading();
    PlayModeTransitions();
    ParticlesAndProbeVolumes();
    RandomEditsMatchFreshExtraction();
    UnchangedSceneWritesNothing();
    InPlaceWritesAreFound();
    BoundsSourceRevisionUpdatesEveryRecord();
    LargeRandomEditsMatchFreshExtraction();
    LargeSceneScalability();
    RendererInterfaceContract();
    if (g_failures) {
        std::cerr << g_failures << " render scene check(s) failed\n";
        return 1;
    }
    std::cout << "Render scene tests passed\n";
    return 0;
}
