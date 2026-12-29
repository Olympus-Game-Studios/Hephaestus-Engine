// The same scene through the ECS filler, a FrameScene and the writer gives the same records, and records change only
// where the description did.
#include "Render/FrameSync.h"
#include "Render/RenderScene.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/SceneSync.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace Hephaestus;

namespace {

int g_failures = 0;
#define CHECK(condition)                                                                        \
    do {                                                                                        \
        if (!(condition)) {                                                                     \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << "\n";   \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

/// What an application without an ECS would keep for one object.
struct Item {
    RenderId id = 0;
    RenderMesh mesh;
    std::unique_ptr<RenderMaterial> material;
    Mat4 world = Mat4::Identity();
    std::vector<Mat4> palette;
};

FrameMesh Describe(const Item& item)
{
    FrameMesh mesh;
    mesh.id = item.id;
    mesh.mesh = &item.mesh;
    mesh.material = item.material.get();
    mesh.world = mesh.model = item.world;
    mesh.bonePalette = item.palette;
    mesh.probeStatic = true;
    return mesh;
}

FrameScene Describe(const std::vector<Item>& items, uint64_t generation = 1)
{
    FrameScene frame;
    frame.key = {77, generation};
    frame.name = "Document";
    for (const Item& item : items) frame.meshes.push_back(Describe(item));
    return frame;
}

std::vector<Item> MakeItems(size_t count)
{
    std::vector<Item> items(count);
    for (size_t i = 0; i < count; ++i) {
        items[i].id = static_cast<RenderId>(i + 1);
        items[i].mesh.SetMesh(i % 5, AABB(Vec3(-1, -1, -1), Vec3(1, 1, 1)), i % 2 ? "models/a.obj" : "");
        items[i].world = Mat4::Translation(Vec3(static_cast<float>(i), 0, 0));
        if (i % 3 == 0) {
            items[i].material = std::make_unique<RenderMaterial>();
            items[i].material->roughness = 0.1f + 0.01f * static_cast<float>(i);
        }
    }
    return items;
}

void TestSameRecordsFromEveryFiller()
{
    Scene scene("Document");
    for (int i = 0; i < 40; ++i) {
        Entity entity = scene.CreateEntity("Object");
        auto& transform = entity.GetComponent<TransformComponent>();
        transform.position = Vec3(static_cast<float>(i), 2.0f, -1.0f);
        transform.rotation = Vec3(0.1f * i, 0.0f, 0.2f);
        auto& mesh = entity.AddComponent<MeshRendererComponent>();
        mesh.SetMesh(i % 5, AABB(Vec3(-1, -1, -1), Vec3(1, 1, 1)), "models/a.obj");
        mesh.castShadows = i % 4 != 0;
        if (i % 2) entity.AddComponent<MaterialComponent>().roughness = 0.3f;
    }
    Entity lamp = scene.CreateEntity("Lamp");
    lamp.GetComponent<TransformComponent>().position = Vec3(1, 5, 0);
    lamp.AddComponent<LightComponent>() = LightComponent::CreatePoint(Vec3(1, 0.5f, 0.2f), 4.0f, 9.0f);

    SceneSync ecs;
    ecs.Synchronize(scene);

    FrameScene frame;
    frame.key = {scene.GetIdentity(), scene.GetRuntimeGeneration()};
    frame.name = scene.GetName().c_str();
    RenderScene written;
    written.Begin(frame.key.first, frame.key.second, frame.name);
    auto& registry = scene.GetRegistry();
    for (const RenderObject* record : ecs.Objects()) {
        const auto entity = static_cast<entt::entity>(record->entityId);
        FrameMesh mesh;
        mesh.id = record->entityId;
        mesh.mesh = &registry.get<MeshRendererComponent>(entity);
        mesh.material = registry.try_get<MaterialComponent>(entity);
        mesh.world = mesh.model = scene.GetWorldTransform(Entity(entity, &scene));
        mesh.probeStatic = true;
        frame.meshes.push_back(mesh);
        RenderObjectInput input;
        input.id = mesh.id;
        input.mesh = mesh.mesh;
        input.material = mesh.material;
        const Mat4 world = mesh.world;
        input.world = &world;
        written.Upsert(input);
    }
    FrameLight light;
    light.id = static_cast<uint32_t>(lamp);
    light.light = &registry.get<LightComponent>(static_cast<entt::entity>(lamp));
    light.position = Vec3(1, 5, 0);
    light.world = scene.GetWorldTransform(lamp);
    frame.lights.push_back(light);
    written.Details().lights = ecs.Lights();
    written.End();

    RenderScene described;
    SyncFrameScene(frame, described);
    for (const RenderScene* other : {&described, &written}) {
        const std::string differences = ecs.DescribeDifferences(*other);
        CHECK(differences.empty());
        if (!differences.empty()) std::cerr << differences << "\n";
    }
}

void TestOnlyWhatChangedIsWritten()
{
    std::vector<Item> items = MakeItems(1000);
    RenderScene scene;
    SyncFrameScene(Describe(items), scene);
    CHECK(scene.Stats().created == 1000 && scene.Objects().size() == 1000);
    const RenderObjectId first = scene.FindByHostId(1)->id;
    const uint64_t content = scene.ContentStamp();
    const RenderMaterial* copy = scene.FindByHostId(1)->material.get();

    // An unchanged scene, described again from scratch and in another order.
    FrameScene again = Describe(items);
    std::reverse(again.meshes.begin(), again.meshes.end());
    SyncFrameScene(again, scene);
    CHECK(scene.ChangedObjects().empty() && scene.DestroyedObjects().empty() && scene.ContentStamp() == content);
    CHECK(scene.FindByHostId(1)->id == first && scene.FindByHostId(1)->historyValid);
    CHECK(scene.Objects().front()->id == first);

    // Moved: a transform, and nothing else.
    items[4].world = Mat4::Translation(Vec3(0, 9, 0));
    SyncFrameScene(Describe(items), scene);
    CHECK(scene.ChangedObjects().size() == 1 && scene.Stats().transformChanged == 1 && scene.Stats().contentChanged == 0);
    CHECK(scene.FindByHostId(5)->previousWorld.m[12] == 4.0f && scene.FindByHostId(5)->world.m[13] == 9.0f);
    SyncFrameScene(Describe(items), scene);
    CHECK(scene.FindByHostId(5)->previousWorld.m[13] == 9.0f && scene.ChangedObjects().empty());

    // Its material: the same record and the same copy.
    items[0].material->roughness = 0.9f;
    SyncFrameScene(Describe(items), scene);
    CHECK(scene.ChangedObjects().size() == 1 && scene.Stats().contentChanged == 1);
    CHECK(scene.FindByHostId(1)->id == first && scene.FindByHostId(1)->material.get() == copy && copy->roughness == 0.9f);
    CHECK(scene.FindByHostId(1)->historyValid);

    // Deleted and created: the others keep their identities, a reused id is a new object.
    const RenderObjectId tenth = scene.FindByHostId(10)->id;
    Item removed = std::move(items[9]);
    items.erase(items.begin() + 9);
    SyncFrameScene(Describe(items), scene);
    CHECK(scene.DestroyedObjects().size() == 1 && !scene.IsValid(tenth) && scene.FindByHostId(10) == nullptr);
    CHECK(scene.FindByHostId(1)->id == first && scene.Objects().size() == 999);
    items.push_back(std::move(removed));
    SyncFrameScene(Describe(items), scene);
    CHECK(scene.Stats().created == 1 && !(scene.FindByHostId(10)->id == tenth) && !scene.FindByHostId(10)->historyValid);

    // Another document with the same ids: nothing survives.
    SyncFrameScene(Describe(items, 2), scene);
    CHECK(!scene.IsValid(first) && scene.Stats().fullRebuild && scene.Objects().size() == 1000);
}

void TestNothingOfTheHostIsKept()
{
    RenderScene scene;
    {
        std::vector<Item> items = MakeItems(20);
        items[2].palette.assign(2, Mat4::Translation(Vec3(0, 3, 0)));
        FrameScene frame = Describe(items);
        frame.meshes[3].outlined = true;
        frame.meshes[4].probeStatic = false;
        const RenderLight sun = RenderLight::CreateDirectional(Vec3(0, -1, 0), Vec3(1, 1, 1), 2.0f, true);
        FrameLight light;
        light.id = 100;
        light.light = &sun;
        frame.lights.push_back(light);
        RenderEnvironment sky, lighting;
        sky.solidColor = Vec3(1, 0, 0);
        lighting.solidColor = Vec3(0, 1, 0);
        frame.environment = &sky;
        frame.lightingEnvironment = &lighting;
        const std::string path = "materials/dust.hematerial";
        const std::vector<Particle> particles(3);
        FrameParticleEmitter emitter;
        emitter.id = 101;
        emitter.materialPath = &path;
        emitter.particles = particles;
        frame.particleEmitters.push_back(emitter);
        frame.meshes.push_back({}); // no mesh: skipped
        SyncFrameScene(frame, scene);
    }
    CHECK(scene.Objects().size() == 20 && scene.FindByHostId(3)->pose && scene.FindByHostId(3)->pose->bonePalette.size() == 2);
    CHECK(scene.FindByHostId(4)->Has(kRenderOutlined) && !scene.FindByHostId(3)->Has(kRenderOutlined));
    CHECK(!scene.FindByHostId(5)->ProbeStatic() && scene.FindByHostId(4)->ProbeStatic());
    CHECK(scene.FindByHostId(1)->material && scene.Path(scene.FindByHostId(2)->meshAsset) == "models/a.obj");
    CHECK(scene.Lights().size() == 1 && scene.Lights()[0].light.intensity == 2.0f);
    CHECK(scene.Environment()->solidColor.x == 1.0f && scene.FirstEnvironment()->solidColor.y == 1.0f);
    CHECK(scene.ParticleEmitters().size() == 1 && scene.ParticleEmitters()[0].particles.size() == 3 &&
          scene.Path(scene.ParticleEmitters()[0].materialPath) == "materials/dust.hematerial");
}

/// Four times the objects may take at most 12 times as long: linear work takes 4 times, quadratic 16.
void TestCostGrowsLinearly()
{
    const auto unchanged = [](size_t count) {
        const std::vector<Item> items = MakeItems(count);
        const FrameScene frame = Describe(items);
        RenderScene scene;
        SyncFrameScene(frame, scene);
        double best = 1e9;
        for (int i = 0; i < 20; ++i) {
            const auto start = std::chrono::steady_clock::now();
            SyncFrameScene(frame, scene);
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        return best;
    };
    const double small = unchanged(5000), large = unchanged(20000);
    std::cout << "unchanged: 5000 objects " << small << " ms, 20000 objects " << large << " ms\n";
    CHECK(large < small * 12.0);
}

} // namespace

int main()
{
    TestSameRecordsFromEveryFiller();
    TestOnlyWhatChangedIsWritten();
    TestNothingOfTheHostIsKept();
    TestCostGrowsLinearly();
    if (g_failures) return 1;
    std::cout << "FrameSync tests passed\n";
    return 0;
}
