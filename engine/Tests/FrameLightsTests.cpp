// What a frame keeps about local lights from the one before: which lights hold shadow tiles, which tiles still show what
// drawing them again would, and the lights of glowing meshes. No GPU needed.
#include "Gfx/EmissiveLights.h"
#include "Gfx/LocalShadowTiles.h"
#include "Gfx/NearestLights.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"
#include "Scene/SceneSync.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace Hephaestus;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << ": " #cond "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

struct UnitCubes : RenderMeshBoundsSource {
    bool MeshBounds(size_t, RenderMeshBounds& out) const override
    {
        out = {};
        out.bounds = AABB(Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f));
        return true;
    }
    uint64_t MeshBoundsRevision() const override { return 1; }
};

Entity AddMesh(Scene& scene, const Vec3& position)
{
    Entity entity = scene.CreateEntity("Mesh");
    entity.GetComponent<TransformComponent>().position = position;
    auto& mesh = entity.AddComponent<MeshRendererComponent>();
    mesh.meshHandle = 3;
    mesh.meshAssetPath = "builtin://cube";
    return entity;
}

RenderLightRecord Light(uint32_t id, LightType type, const Vec3& at, float intensity = 1.0f, float range = 5.0f)
{
    RenderLightRecord light;
    light.entityId = id;
    light.light.type = type;
    light.light.color = Vec3(1, 1, 1);
    light.light.intensity = intensity;
    light.light.range = range;
    light.position = at;
    return light;
}

void Importance()
{
    const LightView view{Vec3(0, 0, 0), Vec3(0, 0, 1), 0.6f};
    const auto of = [&](const RenderLightRecord& light) { return LightImportance(light, view); };
    const float near = of(Light(1, LightType::Point, Vec3(0, 0, 10)));
    CHECK(near > 0.0f);
    CHECK(of(Light(1, LightType::Point, Vec3(0, 0, 20))) < near);
    CHECK(of(Light(1, LightType::Point, Vec3(0, 0, 10), 3.0f)) > near);
    CHECK(of(Light(1, LightType::Point, Vec3(0, 0, -20))) == 0.0f); // behind: lights nothing in view
    CHECK(of(Light(1, LightType::Point, Vec3(0, 0, -3))) > near);   // behind, but the camera is in its reach
    RenderLightRecord low = Light(1, LightType::Area, Vec3(0, 0, 10)), always = Light(2, LightType::Spot, Vec3(0, 0, -20));
    low.light.shadowPriority = LightComponent::ShadowPriority::Low;
    always.light.shadowPriority = LightComponent::ShadowPriority::Always;
    CHECK(of(low) < near && of(always) > 1e10f);
}

/// More lights than a setting allows: never more lit, none appears or goes whole, similar ones do not trade places.
void NearestLightsFade()
{
    std::vector<NearestLights::Candidate> lights;
    const auto from = [&](float camera, int count) {
        lights.clear();
        for (int i = 0; i < count; ++i) lights.push_back({uint32_t(i), (i - camera) * (i - camera)});
    };
    NearestLights nearest;
    from(0.0f, 4);
    nearest.Select(lights, 4, 0.1f);
    for (uint32_t i = 0; i < 4; ++i) CHECK(nearest.Strength(i) == 1.0f); // a scene's first lights are simply on

    from(0.0f, 40); // the others come into the scene farther away
    nearest.Select(lights, 4, 0.1f);
    CHECK(nearest.Strength(3) == 1.0f && nearest.Strength(4) == 0.0f);

    std::vector<float> before(40), now(40);
    for (int i = 0; i < 40; ++i) before[i] = nearest.Strength(i);
    int lit = 0;
    for (int frame = 0; frame <= 400; ++frame) { // walk along them
        from(std::min(frame * 0.1f, 30.0f), 40);
        nearest.Select(lights, 4, 0.1f);
        lit = 0;
        for (int i = 0; i < 40; ++i) {
            now[i] = nearest.Strength(i);
            lit += now[i] > 0.0f;
            CHECK(std::fabs(now[i] - before[i]) < 0.1001f);
        }
        CHECK(lit <= 4);
        before = now;
    }
    CHECK(lit == 4 && before[29] == 1.0f && before[30] == 1.0f && before[31] == 1.0f);

    // Two lights at nearly the same distance: the camera swaying between them changes nothing.
    NearestLights pair;
    for (int frame = 0; frame < 100; ++frame) {
        const float sway = frame % 2 ? 0.2f : -0.2f;
        const NearestLights::Candidate two[] = {{7, 9.0f + sway}, {8, 9.0f - sway}};
        pair.Select(two, 1, 0.1f);
        CHECK(pair.Strength(7) == 1.0f && pair.Strength(8) == 0.0f);
    }

    from(0.0f, 4);
    NearestLights flash;
    flash.Select(lights, 4, 0.1f);
    lights.push_back({99, 0.0f}); // new and near: lit in the frame it appears, in the place of the farthest
    flash.Select(lights, 4, 0.1f);
    CHECK(flash.Strength(99) == 1.0f && flash.Strength(3) == 0.0f && flash.Strength(0) == 1.0f);
    lights.pop_back();
    flash.Select(lights, 4, 0.1f);
    CHECK(flash.Strength(99) == 0.0f && flash.Strength(3) > 0.0f && flash.Strength(3) < 0.2f);
    flash.Select(lights, 4, 1.0f); // a cut
    CHECK(flash.Strength(3) == 1.0f);
    flash.Select(lights, 2, 0.1f);
    CHECK(flash.Strength(0) == 1.0f && flash.Strength(1) == 1.0f && flash.Strength(2) == 0.0f);
    flash.Select({}, 2, 0.1f);
    flash.Select(lights, 0, 0.1f);
    CHECK(flash.Strength(0) == 0.0f);
}

void SlotsAreKept()
{
    std::vector<RenderLightRecord> lights;
    for (uint32_t i = 0; i < 7; ++i) lights.push_back(Light(10 + i, LightType::Point, Vec3(float(i) * 4.0f, 0, 10)));
    std::vector<const RenderLightRecord*> all;
    for (const RenderLightRecord& light : lights) all.push_back(&light);
    LocalShadowSlots slots;
    const auto view = [](float x) { return LightView{Vec3(x, 0, 0), Vec3(0, 0, 1), 1.5f}; };
    const auto tiles = [&] {
        std::vector<int> out;
        for (const RenderLightRecord& light : lights) out.push_back(slots.Tile(light));
        return out;
    };
    slots.Assign(true, all, 4, view(0));
    const std::vector<int> before = tiles();
    CHECK(std::count(before.begin(), before.end(), -1) == 3);
    for (int tile : before) CHECK(tile == -1 || (tile % 6 == 0 && tile < 24));
    // A small move between similar lights changes nothing; a large one gives the new light the tiles that came free.
    slots.Assign(true, all, 4, view(2.5f));
    CHECK(tiles() == before);
    slots.Assign(true, all, 4, view(24));
    const std::vector<int> after = tiles();
    CHECK(after[6] >= 0 && after[0] == -1);
    for (size_t i = 0; i < before.size(); ++i) CHECK(before[i] < 0 || after[i] < 0 || before[i] == after[i]);
    // A lower setting, no candidates, and spot lights apart from point lights.
    slots.Assign(true, all, 2, view(24));
    const std::vector<int> fewer = tiles();
    CHECK(std::count(fewer.begin(), fewer.end(), -1) == 5);
    const RenderLightRecord spot = Light(99, LightType::Spot, Vec3(0, 0, 5)), area = Light(98, LightType::Area, Vec3(0, 0, 5));
    slots.Assign(false, {&spot, &area}, 8, view(0));
    CHECK(slots.Tile(spot) >= 24 && slots.Tile(area) >= 24 && slots.Tile(spot) != slots.Tile(area));
    CHECK(tiles() == fewer);
    slots.Assign(true, {}, 4, view(0));
    CHECK(std::count_if(lights.begin(), lights.end(), [&](const RenderLightRecord& l) { return slots.Tile(l) >= 0; }) == 0);
}

/// More lights than tiles while the camera and the lights move: a shadow in view only ever fades, never blinks.
void ShadowsFade()
{
    constexpr float kFade = 1.0f / 15.0f; // a quarter of a second at 60 frames a second
    for (const bool points : {true, false}) {
        const LightType type = points ? LightType::Point : LightType::Spot;
        const uint32_t limit = points ? 4 : 8;
        std::vector<RenderLightRecord> lights;
        for (uint32_t i = 0; i < 20; ++i) lights.push_back(Light(10 + i, type, Vec3(float(i % 10) * 4.0f, 0, i < 10 ? 10.0f : 16.0f)));
        lights[13].light.shadowPriority = LightComponent::ShadowPriority::Always;
        std::vector<const RenderLightRecord*> all;
        for (const RenderLightRecord& light : lights) all.push_back(&light);
        LocalShadowSlots slots;
        std::vector<float> before(lights.size(), 0.0f), lit(lights.size(), 0.0f);
        float largest = 0.0f;
        int most = 0, handed = 0, fullyShadowed = 0;
        constexpr int kFrames = 1200;
        for (int frame = 0; frame < kFrames; ++frame) {
            const float time = float(frame) / 60.0f;
            for (size_t i = 0; i < lights.size(); ++i) lights[i].position.y = std::sin(time * 1.3f + float(i));
            const LightView view{Vec3(18.0f - 18.0f * std::cos(time * 0.8f), 0, 0), Vec3(0, 0, 1), 1.0f};
            slots.Assign(points, all, limit, view, frame ? kFade : 1.0f);
            int held = 0;
            for (size_t i = 0; i < lights.size(); ++i) {
                const float strength = slots.Strength(lights[i]), seen = LightImportance(lights[i], view);
                CHECK((strength > 0.0f) == (slots.Tile(lights[i]) >= 0));
                held += strength > 0.0f;
                fullyShadowed += strength == 1.0f;
                handed += strength > 0.0f && before[i] == 0.0f;
                if (frame && seen > 0.0f && lit[i] > 0.0f) largest = std::max(largest, std::abs(strength - before[i]));
                before[i] = strength;
                lit[i] = seen;
            }
            most = std::max(most, held);
        }
        CHECK(largest <= kFade * 1.001f);
        CHECK(most == int(limit));
        CHECK(slots.Strength(lights[13]) == 1.0f);
        CHECK(handed > int(limit) && fullyShadowed > kFrames * int(limit) * 7 / 10); // it moved on, and is mostly there
        std::cout << (points ? "point" : "spot") << " shadows over " << kFrames << " moving frames: " << handed
                  << " times handed on, largest step " << largest << "\n";
    }
}

/// What a tile's picture depends on: its casters and how each one looks, in any order.
using Picture = std::vector<std::string>;

Picture PictureOf(const RenderScene& scene, const RenderVisibilitySet& set)
{
    Picture picture;
    for (const RenderObject* object : scene.Objects()) {
        if (!object->ShadowEligible() || !set.IsVisible(object->id.index)) continue;
        std::string& caster = picture.emplace_back(std::to_string(object->id.Key()) + " " + std::to_string(object->contentSync));
        caster.append(reinterpret_cast<const char*>(object->model.m), sizeof(object->model.m));
    }
    std::sort(picture.begin(), picture.end());
    return picture;
}

/// Random edits: a kept tile must always show what drawing it again would, and tiles nothing touches must be kept.
void KeptTilesAreRight()
{
    std::mt19937 random(7);
    std::uniform_real_distribution<float> place(-20.0f, 20.0f);
    const UnitCubes meshes;
    Scene scene("Tiles");
    std::vector<Entity> entities;
    for (int i = 0; i < 120; ++i) entities.push_back(AddMesh(scene, Vec3(place(random), place(random) * 0.2f, place(random))));
    SceneSync render;
    LocalShadowTileCache cache;
    struct View {
        Vec3 at;
        Mat4 viewProj;
        Picture drawn;
    };
    std::array<View, LocalShadowSlots::kTiles> views;
    constexpr float kRange = 9.0f;
    const auto aim = [&](View& view, const Vec3& at, size_t face) {
        const Vec3 faces[6] = {Vec3(1, 0, 0), Vec3(-1, 0, 0), Vec3(0, 1, 0), Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(0, 0, -1)};
        const Vec3 up = face == 2 || face == 3 ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
        view.at = at;
        view.viewProj = Mat4::Multiply(Mat4::Perspective(1.5707963f, 1.0f, 0.05f, kRange),
                                       Mat4::LookAt(at, vadd(at, faces[face]), up));
    };
    for (size_t t = 0; t < views.size(); ++t) aim(views[t], Vec3(float(t / 6) * 12.0f - 20.0f, 0.0f, 5.0f), t % 6);

    size_t kept = 0, wrong = 0, drawn = 0;
    LocalShadowTileCache::Sources sources{1, 1, 1, 1};
    const auto frame = [&] {
        render.Synchronize(scene, {false, &meshes});
        cache.Update(render, sources, {});
        size_t keptNow = 0;
        for (uint32_t t = 0; t < views.size(); ++t) {
            const Frustum frustum = Frustum::FromViewProjection(Mat4::Identity(), views[t].viewProj);
            const ShadowLightRange range{views[t].at, kRange};
            RenderVisibilitySet set;
            QueryShadowCasters(render, frustum, &range, VisibilityMode::Spatial, set);
            const Picture picture = PictureOf(render, set);
            if (cache.Keeps(t, views[t].viewProj)) {
                ++keptNow;
                wrong += picture != views[t].drawn;
            } else {
                views[t].drawn = picture;
                cache.Drawn(t, views[t].viewProj, range, set);
                ++drawn;
            }
        }
        kept += keptNow;
        return keptNow;
    };
    CHECK(frame() == 0);
    CHECK(frame() == views.size()); // nothing changed
    for (int step = 0; step < 400; ++step) {
        const size_t pick = random() % entities.size();
        Entity& entity = entities[pick];
        switch (random() % 7) {
            case 0: entity.GetComponent<TransformComponent>().position = Vec3(place(random), 0.0f, place(random)); break;
            case 1: entity.GetComponent<TransformComponent>().rotation.y += 0.3f; break;
            case 2: entity.GetComponent<MeshRendererComponent>().castShadows ^= true; break;
            case 3: entity.GetComponent<MeshRendererComponent>().visible ^= true; break;
            case 4:
                scene.DestroyEntity(entity);
                entities[pick] = AddMesh(scene, Vec3(place(random), 0.0f, place(random)));
                break;
            case 5: aim(views[random() % views.size()], Vec3(place(random), 0.0f, place(random)), random() % 6); break;
            default: break;
        }
        frame();
    }
    CHECK(wrong == 0);
    std::cout << "shadow tiles over 400 random edits: " << kept << " kept, " << drawn << " drawn\n";
    CHECK(kept > drawn * 4);

    // Changes the scene does not list: another source, a synchronization the cache did not see, another level drawn.
    frame();
    sources.materials = 2;
    CHECK(frame() == 0);
    CHECK(frame() == views.size());
    render.Synchronize(scene, {false, &meshes});
    CHECK(frame() == 0);
    frame();
    Entity close = AddMesh(scene, vadd(views[0].at, Vec3(0.5f, 0, 0)));
    frame();
    const uint32_t caster = render.FindByEntity(static_cast<entt::entity>(close))->id.index;
    cache.Update(render, sources, {caster});
    CHECK(!cache.Keeps(0, views[0].viewProj) || !cache.Keeps(1, views[1].viewProj));
    cache.Clear();
    CHECK(!cache.Any());
}

/// Random edits: the kept lights must equal lights made from nothing, and only changed records may be read.
void GlowFollowsTheChangeLists()
{
    std::mt19937 random(3);
    std::uniform_real_distribution<float> place(-20.0f, 20.0f);
    const UnitCubes meshes;
    Scene scene("Glow");
    std::vector<Entity> entities;
    for (int i = 0; i < 500; ++i) entities.push_back(AddMesh(scene, Vec3(place(random), 0.0f, place(random))));
    const auto resolve = [&](const RenderObject& object) {
        EmissiveLights::Glow glow;
        if (object.material) {
            glow.color = object.material->emissive;
            glow.intensity = object.material->emissiveStrength * object.material->emissiveLight;
        }
        glow.bounds = AABB(Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f));
        return glow;
    };
    SceneSync render;
    EmissiveLights lights;
    EmissiveLights::Sources sources{1, 1, 1, false};
    const auto sorted = [](std::vector<GridLight> list) {
        std::sort(list.begin(), list.end(),
                  [](const GridLight& a, const GridLight& b) { return std::memcmp(&a, &b, sizeof(a)) < 0; });
        return list;
    };
    const auto frame = [&] {
        render.Synchronize(scene, {false, &meshes});
        lights.Update(render, sources, 1, resolve);
        EmissiveLights fresh;
        fresh.Update(render, sources, 1, resolve);
        const auto a = sorted(lights.Lights()), b = sorted(fresh.Lights());
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
    };
    CHECK(frame() && lights.Lights().empty() && lights.LastRead() == 500);
    CHECK(frame() && lights.LastRead() == 0); // a scene at rest is not read again
    bool same = true;
    uint32_t mostRead = 0;
    size_t mostLights = 0;
    for (int step = 0; step < 500; ++step) {
        const size_t pick = random() % entities.size();
        Entity& entity = entities[pick];
        switch (random() % 6) {
            case 0:
            case 1: {
                auto& material = entity.HasComponent<MaterialComponent>() ? entity.GetComponent<MaterialComponent>()
                                                                          : entity.AddComponent<MaterialComponent>();
                material.emissive = Vec3(1.0f, 0.5f, 0.1f);
                material.emissiveStrength = 2.0f;
                material.emissiveLight = random() % 4 ? 1.0f + float(random() % 3) : 0.0f;
                break;
            }
            case 2: entity.GetComponent<TransformComponent>().position = Vec3(place(random), 0.0f, place(random)); break;
            case 3: entity.GetComponent<MeshRendererComponent>().visible ^= true; break;
            case 4:
                scene.DestroyEntity(entity);
                entities[pick] = AddMesh(scene, Vec3(place(random), 0.0f, place(random)));
                break;
            default: break;
        }
        same &= frame();
        mostRead = std::max(mostRead, lights.LastRead());
        mostLights = std::max(mostLights, lights.Lights().size());
    }
    CHECK(same);
    CHECK(mostLights > 20 && mostRead <= 2);
    std::cout << "glowing meshes over 500 random edits: at most " << mostLights << " lights, " << mostRead
              << " records read a frame\n";
    // Moving a glowing mesh moves its light without reading its material; a material change that names no record does read.
    for (Entity& entity : entities) entity.GetComponent<TransformComponent>().position.y += 1.0f;
    CHECK(frame() && lights.LastRead() == 0);
    sources.materials = 2;
    CHECK(frame() && lights.LastRead() == 500);
    // The light: at the middle, four radii of reach, the glow's colour, no shadow.
    Scene one("One");
    Entity lamp = AddMesh(one, Vec3(3, 4, 5));
    lamp.GetComponent<TransformComponent>().scale = Vec3(2, 2, 2);
    auto& material = lamp.AddComponent<MaterialComponent>();
    material.emissive = Vec3(0, 1, 0);
    material.emissiveStrength = 3.0f;
    material.emissiveLight = 0.5f;
    SceneSync single;
    single.Synchronize(one, {false, &meshes});
    EmissiveLights lit;
    lit.Update(single, sources, 1, resolve);
    CHECK(lit.Lights().size() == 1);
    if (lit.Lights().size() == 1) {
        const GridLight& light = lit.Lights()[0];
        CHECK(light.positionRange.x == 3.0f && light.positionRange.y == 4.0f && light.positionRange.z == 5.0f);
        CHECK(std::abs(light.positionRange.w - 4.0f * std::sqrt(3.0f)) < 1e-3f);
        CHECK(light.colorIntensity.y == 1.0f && light.colorIntensity.w == 1.5f);
        CHECK(light.shadow.x == -1.0f && light.shadow.z == kGridGlow);
    }
}

} // namespace

int main()
{
    Importance();
    NearestLightsFade();
    SlotsAreKept();
    ShadowsFade();
    KeptTilesAreRight();
    GlowFollowsTheChangeLists();
    std::cout << (g_failures ? "FrameLightsTests FAILED\n" : "FrameLightsTests passed\n");
    return g_failures ? 1 : 0;
}
