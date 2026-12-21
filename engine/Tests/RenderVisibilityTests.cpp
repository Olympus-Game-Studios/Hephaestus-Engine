// Visibility: frustum construction and classification, conservative bounds (transformed, skinned, invalid), the
// render scene's spatial index (identity, updates, rebuilds, scene switches), randomized equivalence of spatial
// and linear queries, and per-view shadow caster culling (cascades, spot lights, point light faces) with the
// per-view batching it feeds. No GPU needed.
//
// HEPHAESTUS_VISIBILITY_BENCH=1 prints query, rebuild and memory measurements for 1k-50k objects.
#include "Render/RenderBatching.h"
#include "Render/RenderScene.h"
#include "Render/RenderVisibility.h"
#include "Scene/CharacterComponent.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <optional>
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

constexpr float kPi = 3.14159265358979f;

/// Mesh library stand-in: bounds per handle.
struct FakeMeshes : RenderMeshBoundsSource {
    std::vector<RenderMeshBounds> meshes;
    std::vector<SkinBounds> skins;
    uint64_t revision = 1;
    bool MeshBounds(size_t handle, RenderMeshBounds& out) const override
    {
        if (handle >= meshes.size()) return false;
        out = meshes[handle];
        return true;
    }
    uint64_t MeshBoundsRevision() const override { return revision; }
};

Mat4 ViewFor(const Vec3& eye, float yaw, float pitch)
{
    const Vec3 front(std::cos(yaw) * std::cos(pitch), std::sin(pitch), std::sin(yaw) * std::cos(pitch));
    return Mat4::LookAt(eye, vadd(eye, front), Vec3(0, 1, 0));
}

Mat4 Perspective(float fovDeg = 60.0f, float aspect = 16.0f / 9.0f, float nearZ = 0.1f, float farZ = 1000.0f)
{
    return Mat4::Perspective(fovDeg * kPi / 180.0f, aspect, nearZ, farZ);
}

Mat4 Ortho(float half = 10.0f, float aspect = 16.0f / 9.0f, float nearZ = 0.1f, float farZ = 1000.0f)
{
    return Mat4::Orthographic(-half * aspect, half * aspect, -half, half, nearZ, farZ);
}

AABB Box(const Vec3& center, float half) { return AABB(vsub(center, Vec3(half, half, half)), vadd(center, Vec3(half, half, half))); }

/// True if p is inside the clip volume of viewProj (Vulkan: -w<=x,y<=w, 0<=z<=w).
bool PointVisible(const Mat4& viewProj, const Vec3& p)
{
    const Vec4 c = Mat4::TransformVec4(viewProj, Vec4(p.x, p.y, p.z, 1.0f));
    return c.w > 0.0f && std::abs(c.x) <= c.w && std::abs(c.y) <= c.w && c.z >= 0.0f && c.z <= c.w;
}

void TestFrustumConstruction()
{
    const Mat4 view = ViewFor(Vec3(0, 0, 0), -kPi / 2, 0.0f); // looks along -Z
    for (const Mat4& proj : {Perspective(), Ortho()}) {
        const Frustum f = Frustum::FromViewProjection(view, proj);
        CHECK(f.valid);
        CHECK(f.planeCount == 6);
        for (int i = 0; i < f.planeCount; ++i) {
            const Vec4& p = f.planes[i];
            CHECK(std::abs(std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z) - 1.0f) < 1e-5f);
        }
        CHECK(f.Classify(Box(Vec3(0, 0, -10), 0.5f)) == Frustum::Result::Inside);
        CHECK(f.Classify(Box(Vec3(0, 0, 10), 0.5f)) == Frustum::Result::Outside);   // behind
        CHECK(f.Classify(Box(Vec3(500, 0, -10), 0.5f)) == Frustum::Result::Outside); // right
        CHECK(f.Classify(Box(Vec3(0, -500, -10), 0.5f)) == Frustum::Result::Outside); // below
        CHECK(f.Classify(Box(Vec3(0, 0, -2000), 0.5f)) == Frustum::Result::Outside); // beyond far
    }
    // A degenerate projection (Mat4::Orthographic returns identity for zero depth) culls nothing.
    const Frustum degenerate = Frustum::FromViewProjection(view, Mat4());
    CHECK(!degenerate.valid);
    CHECK(degenerate.Intersects(Box(Vec3(0, 0, 1e6f), 1.0f)));
}

void TestFrustumBoundaries()
{
    const Mat4 view = ViewFor(Vec3(0, 0, 0), -kPi / 2, 0.0f);
    const Mat4 proj = Perspective(90.0f, 1.0f, 0.1f, 10000.0f);
    const Frustum f = Frustum::FromViewProjection(view, proj);
    // 90 degrees, aspect 1: the right plane is x = -z. A box whose min.x touches it exactly is not outside.
    CHECK(f.Classify(AABB(Vec3(10, -1, -11), Vec3(12, 1, -9))) != Frustum::Result::Outside);
    CHECK(f.Classify(AABB(Vec3(10.1f, -1, -10.05f), Vec3(11, 1, -10))) == Frustum::Result::Outside);
    // Straddling the near plane, containing the camera, spanning everything.
    CHECK(f.Classify(AABB(Vec3(-0.05f, -0.05f, -0.2f), Vec3(0.05f, 0.05f, 0.0f))) != Frustum::Result::Outside);
    CHECK(f.Classify(Box(Vec3(0, 0, 0), 1.0f)) == Frustum::Result::Intersects);
    CHECK(f.Classify(Box(Vec3(0, 0, 0), 1e5f)) == Frustum::Result::Intersects);
    // Far plane at 10000 with near 0.1: the float projection only fixes it to ~1%, so the margin widens with the
    // cancellation. Just inside stays; well beyond goes.
    CHECK(f.Classify(Box(Vec3(0, 0, -9999.0f), 0.5f)) != Frustum::Result::Outside);
    CHECK(f.Classify(Box(Vec3(0, 0, -12000.0f), 0.5f)) == Frustum::Result::Outside);
    CHECK(f.relTolerance[0] < 1.0e-4f && f.relTolerance[5] > f.relTolerance[0]);
    // Far from the origin: precision of plane offsets scales with the tolerance, not against visibility.
    const Vec3 far(50000.0f, 10.0f, -30000.0f);
    const Frustum g = Frustum::FromViewProjection(ViewFor(far, 0.0f, 0.0f), Perspective());
    CHECK(g.Classify(Box(vadd(far, Vec3(20, 0, 0)), 0.5f)) == Frustum::Result::Inside);
    CHECK(g.Classify(Box(vadd(far, Vec3(-20, 0, 0)), 0.5f)) == Frustum::Result::Outside);
    // Orthographic: an object at any depth inside the box volume is visible, outside the sides is not.
    const Frustum o = Frustum::FromViewProjection(view, Ortho(5.0f, 1.0f));
    CHECK(o.Classify(Box(Vec3(4.9f, 0, -500), 0.05f)) != Frustum::Result::Outside);
    CHECK(o.Classify(Box(Vec3(5.2f, 0, -500), 0.1f)) == Frustum::Result::Outside);
}

void TestTransformedBounds()
{
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (int trial = 0; trial < 200; ++trial) {
        const AABB local(Vec3(u(rng) - 1, u(rng) - 1, u(rng) - 1), Vec3(u(rng) + 1, u(rng) + 1, u(rng) + 1));
        Mat4 m = Mat4::Multiply(Mat4::Translation(Vec3(u(rng) * 50, u(rng) * 50, u(rng) * 50)),
                                Mat4::Multiply(Mat4::RotationAxis(Vec3(u(rng), u(rng), u(rng) + 2), u(rng) * kPi),
                                               Mat4::Scale(Vec3(0.1f + std::abs(u(rng)) * 5, 0.1f + std::abs(u(rng)),
                                                                0.1f + std::abs(u(rng)) * 3))));
        const AABB world = TransformAabb(local, m);
        for (int s = 0; s < 32; ++s) {
            const Vec3 p(local.min.x + (local.max.x - local.min.x) * (u(rng) * 0.5f + 0.5f),
                         local.min.y + (local.max.y - local.min.y) * (u(rng) * 0.5f + 0.5f),
                         local.min.z + (local.max.z - local.min.z) * (u(rng) * 0.5f + 0.5f));
            const Vec3 q = Mat4::TransformPoint(m, p);
            const float eps = 1e-4f * (1.0f + std::abs(q.x) + std::abs(q.y) + std::abs(q.z));
            CHECK(q.x >= world.min.x - eps && q.y >= world.min.y - eps && q.z >= world.min.z - eps &&
                  q.x <= world.max.x + eps && q.y <= world.max.y + eps && q.z <= world.max.z + eps);
        }
    }
    CHECK(!IsUsableAabb(EmptyAabb()));
    CHECK(!IsUsableAabb(AABB(Vec3(0, 0, 0), Vec3(NAN, 1, 1))));
    CHECK(!IsUsableAabb(AABB(Vec3(0, 0, 0), Vec3(INFINITY, 1, 1))));
    CHECK(IsUsableAabb(AABB(Vec3(0, 0, 0), Vec3(0, 0, 0)))); // a point (or flat plane) is a valid box
}

struct SkinVertex {
    float pos[3];
    uint16_t joints[4];
    float weights[4];
};

Vec3 SkinPoint(const SkinVertex& v, const std::vector<Mat4>& palette)
{
    Vec3 out(0, 0, 0);
    for (int k = 0; k < 4; ++k) {
        if (v.weights[k] == 0.0f) continue;
        const Mat4& m = v.joints[k] < palette.size() ? palette[v.joints[k]] : Mat4::Identity();
        out = vadd(out, vscale(Mat4::TransformPoint(m, Vec3(v.pos[0], v.pos[1], v.pos[2])), v.weights[k]));
    }
    return out;
}

bool Contains(const AABB& box, const Vec3& p, float eps = 1e-3f)
{
    return p.x >= box.min.x - eps && p.y >= box.min.y - eps && p.z >= box.min.z - eps && p.x <= box.max.x + eps &&
           p.y <= box.max.y + eps && p.z <= box.max.z + eps;
}

std::vector<SkinVertex> MakeArm(std::mt19937& rng)
{
    // A "body" on bone 0 and an "arm" reaching along +X on bones 1 and 2 with blended weights.
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    std::vector<SkinVertex> vertices;
    for (int i = 0; i < 400; ++i) {
        SkinVertex v{};
        const float x = u(rng) * 2.0f;
        v.pos[0] = x;
        v.pos[1] = 1.4f + u(rng) * 0.2f;
        v.pos[2] = u(rng) * 0.2f - 0.1f;
        const float w = std::min(1.0f, x / 2.0f);
        v.joints[0] = 1;
        v.joints[1] = 2;
        v.weights[0] = 1.0f - w;
        v.weights[1] = w;
        vertices.push_back(v);
    }
    for (int i = 0; i < 200; ++i) {
        SkinVertex v{};
        v.pos[0] = u(rng) * 0.6f - 0.3f;
        v.pos[1] = u(rng) * 1.6f;
        v.pos[2] = u(rng) * 0.4f - 0.2f;
        v.joints[0] = 0;
        v.weights[0] = 1.0f;
        vertices.push_back(v);
    }
    return vertices;
}

void TestSkinBounds()
{
    std::mt19937 rng(11);
    const std::vector<SkinVertex> vertices = MakeArm(rng);
    const SkinBounds skin = BuildSkinBounds(vertices, 128);
    CHECK(skin.valid && skin.bones.size() == 3 && !skin.includeOrigin);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (int pose = 0; pose < 100; ++pose) {
        // Raise the arm about the shoulder and swing the forearm: limbs leave the bind-pose box.
        const Mat4 shoulder = Mat4::Multiply(Mat4::Translation(Vec3(0, 1.5f, 0)),
                                             Mat4::Multiply(Mat4::RotationZ(u(rng) * kPi),
                                                            Mat4::Translation(Vec3(0, -1.5f, 0))));
        const Mat4 elbow = Mat4::Multiply(shoulder, Mat4::Multiply(Mat4::Translation(Vec3(1, 1.5f, 0)),
                                                                   Mat4::Multiply(Mat4::RotationY(u(rng) * kPi),
                                                                                  Mat4::Translation(Vec3(-1, -1.5f, 0)))));
        const std::vector<Mat4> palette = {Mat4::Translation(Vec3(u(rng), 0, u(rng))), shoulder, elbow};
        const AABB box = PosedSkinBounds(skin, palette.data(), palette.size());
        for (const SkinVertex& v : vertices) CHECK(Contains(box, SkinPoint(v, palette)));
    }
    // A palette shorter than the joints: missing bones are identity, as the renderer pads them.
    const AABB partial = PosedSkinBounds(skin, nullptr, 0);
    for (const SkinVertex& v : vertices) CHECK(Contains(partial, Vec3(v.pos[0], v.pos[1], v.pos[2])));

    std::vector<SkinVertex> light = vertices;
    light[0].weights[0] = 0.3f;
    light[0].weights[1] = 0.3f; // sums to 0.6: blends toward the origin
    const SkinBounds lightSkin = BuildSkinBounds(light, 128);
    CHECK(lightSkin.valid && lightSkin.includeOrigin);
    const std::vector<Mat4> far = {Mat4::Translation(Vec3(100, 0, 0)), Mat4::Translation(Vec3(100, 0, 0)),
                                   Mat4::Translation(Vec3(100, 0, 0))};
    CHECK(Contains(PosedSkinBounds(lightSkin, far.data(), far.size()), SkinPoint(light[0], far)));

    std::vector<SkinVertex> heavy = vertices;
    heavy[0].weights[0] = 0.9f;
    heavy[0].weights[1] = 0.9f;
    CHECK(!BuildSkinBounds(heavy, 128).valid);
    std::vector<SkinVertex> negative = vertices;
    negative[0].weights[1] = -0.1f;
    CHECK(!BuildSkinBounds(negative, 128).valid);
    std::vector<SkinVertex> outOfRange = vertices;
    outOfRange[0].joints[0] = 200;
    CHECK(!BuildSkinBounds(outOfRange, 128).valid);
}

Entity AddMesh(Scene& scene, const Vec3& position, size_t handle, const Vec3& rotation = {},
               const Vec3& scale = Vec3(1, 1, 1))
{
    Entity entity = scene.CreateEntity("M");
    auto& transform = entity.GetComponent<TransformComponent>();
    transform.position = position;
    transform.rotation = rotation;
    transform.scale = scale;
    auto& mesh = entity.AddComponent<MeshRendererComponent>();
    mesh.meshHandle = handle;
    mesh.meshAssetPath = "test://mesh";
    // Authored bounds deliberately wrong: render scene bounds must come from the mesh source.
    mesh.localBounds = AABB(Vec3(-0.01f, -0.01f, -0.01f), Vec3(0.01f, 0.01f, 0.01f));
    return entity;
}

std::vector<uint32_t> Visible(const RenderScene& scene, const Frustum& f, VisibilityMode mode)
{
    RenderVisibilitySet set;
    QueryVisibility(scene, f, mode, set);
    std::vector<uint32_t> out;
    for (const RenderObject* object : scene.Objects()) {
        if (set.IsVisible(object->id.index)) out.push_back(object->id.index);
    }
    return out;
}

void TestBoundsFromSourceAndFallback()
{
    Scene scene("Bounds");
    FakeMeshes meshes;
    meshes.meshes.push_back({AABB(Vec3(-1, 0, -1), Vec3(1, 4, 1))});         // 0: tall box
    meshes.meshes.push_back({AABB(Vec3(0, 0, 0), Vec3(NAN, 1, 1))});         // 1: invalid
    Entity a = AddMesh(scene, Vec3(10, 0, 0), 0, Vec3(0, 0, kPi / 2), Vec3(2, 1, 1)); // rotated, nonuniform
    Entity b = AddMesh(scene, Vec3(0, 0, 0), 1);
    Entity c = AddMesh(scene, Vec3(0, 0, 0), 7); // handle with no geometry: nothing drawn
    RenderScene render;
    render.Synchronize(scene, {false, &meshes});
    const RenderObject* oa = render.FindByEntity(static_cast<entt::entity>(a));
    const RenderObject* ob = render.FindByEntity(static_cast<entt::entity>(b));
    const RenderObject* oc = render.FindByEntity(static_cast<entt::entity>(c));
    CHECK(oa && !oa->boundsUnknown);
    // Model = T*R*S: local X scaled to [-2, 2], then 90 degrees about Z maps local Y (0..4) to world -X: x in [6, 10].
    CHECK(oa && std::abs(oa->worldBounds.min.x - 6.0f) < 1e-3f && std::abs(oa->worldBounds.max.x - 10.0f) < 1e-3f);
    CHECK(oa && std::abs(oa->worldBounds.min.y + 2.0f) < 1e-3f && std::abs(oa->worldBounds.max.y - 2.0f) < 1e-3f);
    CHECK(ob && ob->boundsUnknown);
    CHECK(oc && !oc->boundsUnknown);
    // Fallback records are always visible, even when nothing else is.
    const Frustum away = Frustum::FromViewProjection(ViewFor(Vec3(0, 0, 0), 0, kPi / 2.5f), Perspective());
    for (VisibilityMode mode : {VisibilityMode::Linear, VisibilityMode::Spatial}) {
        const std::vector<uint32_t> visible = Visible(render, away, mode);
        CHECK(visible.size() == 1 && ob && visible[0] == ob->id.index);
    }
    // Without a source, authored bounds are not trusted.
    RenderScene noSource;
    noSource.Synchronize(scene);
    CHECK(noSource.FindByEntity(static_cast<entt::entity>(a))->boundsUnknown);
    // New geometry behind a handle (hot reload) updates bounds without any ECS change.
    meshes.meshes[0].bounds = AABB(Vec3(-1, 0, -1), Vec3(1, 40, 1));
    ++meshes.revision;
    render.Synchronize(scene, {false, &meshes});
    oa = render.FindByEntity(static_cast<entt::entity>(a));
    CHECK(oa && std::abs(oa->worldBounds.min.x + 30.0f) < 1e-2f);
    CHECK(render.SyncedMeshBoundsRevision() == meshes.revision);
    CHECK(render.Spatial().Validate().empty());
}

void TestSkinnedRecordBounds()
{
    std::mt19937 rng(5);
    const std::vector<SkinVertex> vertices = MakeArm(rng);
    Scene scene("Skinned");
    FakeMeshes meshes;
    meshes.skins.push_back(BuildSkinBounds(vertices, 128));
    RenderMeshBounds skinned;
    skinned.bounds = AABB(Vec3(-0.3f, 0, -0.2f), Vec3(2, 1.6f, 0.2f));
    skinned.skinned = true;
    skinned.skin = &meshes.skins[0];
    const std::vector<Mat4> rest(3, Mat4::Identity());
    skinned.restPoseBounds = PosedSkinBounds(meshes.skins[0], rest.data(), rest.size());
    meshes.meshes.push_back(skinned);
    Entity e = AddMesh(scene, Vec3(5, 0, 0), 0);
    auto& character = e.AddComponent<CharacterComponent>();
    character.runtimeReady = true;
    const Mat4 raised = Mat4::Multiply(Mat4::Translation(Vec3(0, 1.5f, 0)),
                                       Mat4::Multiply(Mat4::RotationZ(kPi * 0.5f), Mat4::Translation(Vec3(0, -1.5f, 0))));
    character.bonePalette = {Mat4::Identity(), raised, raised};
    RenderScene render;
    render.Synchronize(scene, {false, &meshes});
    const RenderObject* object = render.FindByEntity(static_cast<entt::entity>(e));
    CHECK(object && object->pose && !object->boundsUnknown);
    // The raised arm reaches y = 3.5 above the shoulder, far outside the bind-pose box (max y 1.6).
    for (const SkinVertex& v : vertices) {
        CHECK(object && Contains(object->worldBounds, Mat4::TransformPoint(object->model, SkinPoint(v, character.bonePalette))));
    }
    CHECK(object && object->worldBounds.max.y > 3.0f);
    // A pose change updates the bounds; invalid skin data falls back to always visible.
    character.bonePalette[1] = Mat4::Identity();
    character.bonePalette[2] = Mat4::Translation(Vec3(0, 0, 6));
    render.Synchronize(scene, {false, &meshes});
    object = render.FindByEntity(static_cast<entt::entity>(e));
    for (const SkinVertex& v : vertices) {
        CHECK(object && Contains(object->worldBounds, Mat4::TransformPoint(object->model, SkinPoint(v, character.bonePalette))));
    }
    meshes.skins[0].valid = false;
    ++meshes.revision;
    render.Synchronize(scene, {false, &meshes});
    CHECK(render.FindByEntity(static_cast<entt::entity>(e))->boundsUnknown);
    CHECK(render.CompareWithFreshExtraction(scene, {false, &meshes}).empty());
}

void TestIdentityAndLifecycle()
{
    Scene scene("Life");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});
    RenderScene render;
    std::vector<Entity> entities;
    for (int i = 0; i < 100; ++i) entities.push_back(AddMesh(scene, Vec3(static_cast<float>(i) * 2.0f, 0, -10), 0));
    for (uint64_t i = 0; i <= RenderSpatialIndex::kSettleSyncs; ++i) render.Synchronize(scene, {false, &meshes});
    CHECK(render.Spatial().GetStats().treeObjects == 100);
    CHECK(render.Spatial().GetStats().listObjects == 0);
    CHECK(render.Spatial().Validate().empty());

    const RenderObjectId oldId = render.FindByEntity(static_cast<entt::entity>(entities[3]))->id;
    scene.DestroyEntity(entities[3]);
    Entity replacement = AddMesh(scene, Vec3(1000, 0, 0), 0); // likely reuses the ECS index
    render.Synchronize(scene, {false, &meshes});
    CHECK(!render.IsValid(oldId));
    CHECK(render.Spatial().Validate().empty());
    // The destroyed record is never reported; its replacement is, where it is.
    const Frustum f = Frustum::FromViewProjection(ViewFor(Vec3(0, 5, 20), -kPi / 2, -0.2f), Perspective(90.0f));
    for (VisibilityMode mode : {VisibilityMode::Linear, VisibilityMode::Spatial}) {
        RenderVisibilitySet set;
        QueryVisibility(render, f, mode, set);
        const RenderObject* r = render.FindByEntity(static_cast<entt::entity>(replacement));
        CHECK(r && !set.IsVisible(r->id.index)); // at x = 1000, outside
        if (r && r->id.index != oldId.index) CHECK(!set.IsVisible(oldId.index));
    }

    // Movement: into and out of the view; the mover leaves the hierarchy for the list.
    auto& moved = entities[10].GetComponent<TransformComponent>();
    moved.position = Vec3(0, 0, -5000);
    render.Synchronize(scene, {false, &meshes});
    const RenderObject* m = render.FindByEntity(static_cast<entt::entity>(entities[10]));
    CHECK(render.Spatial().GetStats().listObjects >= 1);
    CHECK(m && Visible(render, f, VisibilityMode::Spatial) == Visible(render, f, VisibilityMode::Linear));
    {
        RenderVisibilitySet set;
        QueryVisibility(render, f, VisibilityMode::Spatial, set);
        CHECK(m && !set.IsVisible(m->id.index));
    }
    moved.position = Vec3(0, 0, -10);
    render.Synchronize(scene, {false, &meshes});
    {
        RenderVisibilitySet set;
        QueryVisibility(render, f, VisibilityMode::Spatial, set);
        CHECK(m && set.IsVisible(m->id.index));
    }

    // Scene switch and reset: the index is emptied and rebuilt for the new scene.
    Scene other("Other");
    AddMesh(other, Vec3(0, 0, -10), 0);
    render.Synchronize(other, {false, &meshes});
    CHECK(render.Objects().size() == 1);
    CHECK(render.Spatial().GetStats().treeObjects + render.Spatial().GetStats().listObjects == 1);
    CHECK(render.Spatial().Validate().empty());
    render.Reset();
    CHECK(render.Spatial().GetStats().treeObjects == 0 && render.Spatial().GetStats().listObjects == 0);
}

/// Randomized: objects created, destroyed, moved, scaled and rotated over many syncs, random perspective and
/// orthographic cameras. Spatial results must equal the linear reference, and the reference must include every
/// object with a corner or center inside the clip volume.
void TestRandomizedEquivalence()
{
    std::mt19937 rng(2026);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    Scene scene("Random");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});
    meshes.meshes.push_back({AABB(Vec3(-0.2f, 0, -0.2f), Vec3(0.2f, 3.0f, 0.2f))});
    meshes.meshes.push_back({AABB(Vec3(-20, -0.1f, -20), Vec3(20, 0.1f, 20))});
    RenderScene render;
    std::vector<Entity> live;
    auto randomEntity = [&]() {
        return AddMesh(scene, Vec3(u(rng) * 300, u(rng) * 20, u(rng) * 300), static_cast<size_t>(rng() % 3),
                       Vec3(u(rng), u(rng) * kPi, u(rng)), Vec3(0.2f + std::abs(u(rng)) * 3, 0.2f + std::abs(u(rng)), 0.2f + std::abs(u(rng)) * 2));
    };
    for (int i = 0; i < 3000; ++i) live.push_back(randomEntity());
    int mismatches = 0, missed = 0, queries = 0;
    for (int step = 0; step < 60; ++step) {
        for (int k = 0; k < 40; ++k) { // motion
            auto& t = live[rng() % live.size()].GetComponent<TransformComponent>();
            t.position = vadd(t.position, Vec3(u(rng) * 30, u(rng) * 3, u(rng) * 30));
            t.rotation.y += u(rng);
        }
        for (int k = 0; k < 5; ++k) { // churn
            const size_t victim = rng() % live.size();
            scene.DestroyEntity(live[victim]);
            live[victim] = randomEntity();
        }
        if (step == 30) { // a burst that triggers a rebuild while objects move
            for (int k = 0; k < 600; ++k) live[rng() % live.size()].GetComponent<TransformComponent>().position.x += 1.0f;
        }
        render.Synchronize(scene, {false, &meshes});
        const std::string consistency = render.Spatial().Validate();
        if (!consistency.empty()) {
            std::cerr << "[FAIL] spatial index inconsistent at step " << step << ": " << consistency << "\n";
            ++g_failures;
        }
        for (int c = 0; c < 4; ++c) {
            const Vec3 eye(u(rng) * 250, 2 + std::abs(u(rng)) * 80, u(rng) * 250);
            const Mat4 view = ViewFor(eye, u(rng) * kPi, u(rng) * 1.4f);
            const Mat4 proj = (c % 2) ? Ortho(5 + std::abs(u(rng)) * 60) : Perspective(20 + std::abs(u(rng)) * 100, 0.5f + std::abs(u(rng)) * 2, 0.05f, 400 + std::abs(u(rng)) * 800);
            const Frustum f = Frustum::FromViewProjection(view, proj);
            const std::vector<uint32_t> linear = Visible(render, f, VisibilityMode::Linear);
            const std::vector<uint32_t> spatial = Visible(render, f, VisibilityMode::Spatial);
            ++queries;
            if (linear != spatial) ++mismatches;
            RenderVisibilitySet set;
            QueryVisibility(render, f, VisibilityMode::Spatial, set);
            const Mat4 viewProj = Mat4::Multiply(proj, view);
            for (const RenderObject* object : render.Objects()) {
                const AABB& local = meshes.meshes[object->meshHandle].bounds;
                bool anyInside = PointVisible(viewProj, Mat4::TransformPoint(object->model, vscale(vadd(local.min, local.max), 0.5f)));
                for (int i = 0; i < 8 && !anyInside; ++i) {
                    const Vec3 corner((i & 1) ? local.max.x : local.min.x, (i & 2) ? local.max.y : local.min.y,
                                      (i & 4) ? local.max.z : local.min.z);
                    anyInside = PointVisible(viewProj, Mat4::TransformPoint(object->model, corner));
                }
                if (anyInside && !set.IsVisible(object->id.index)) {
                    ++missed;
                    std::cerr << "missed obj " << object->id.index << " c=" << c << " wb=(" << object->worldBounds.min.x << ","
                              << object->worldBounds.min.y << "," << object->worldBounds.min.z << ")-(" << object->worldBounds.max.x
                              << "," << object->worldBounds.max.y << "," << object->worldBounds.max.z << ") unknown="
                              << object->boundsUnknown << " mesh=" << object->meshHandle << "\n";
                    for (int p = 0; p < 6; ++p) {
                        const Vec4& pl = f.planes[p];
                        const AABB& wb = object->worldBounds;
                        const float px = pl.x >= 0 ? wb.max.x : wb.min.x, py = pl.y >= 0 ? wb.max.y : wb.min.y,
                                    pz = pl.z >= 0 ? wb.max.z : wb.min.z;
                        std::cerr << "  plane " << p << " best-corner dist " << (pl.x * px + pl.y * py + pl.z * pz + pl.w) << "\n";
                    }
                }
            }
        }
    }
    CHECK(mismatches == 0);
    CHECK(missed == 0);
    CHECK(render.Spatial().GetStats().rebuilds >= 1);
    std::cout << "[RenderVisibility] randomized: " << queries << " queries, " << mismatches << " spatial/linear mismatches, "
              << missed << " visible objects missed, " << render.Spatial().GetStats().rebuilds << " rebuilds\n";
}

// ── Shadow caster culling ───────────────────────────────────────────────────

const Vec3 kSunDirection = vnorm(Vec3(-0.4f, -0.8f, -0.45f)); // the benchmark scenes' sun

/// The renderer's cascades (EngineFrameRenderer::computeShadowCascades) for a camera at eye.
std::vector<Mat4> Cascades(const Vec3& eye, float yawDeg, float pitchDeg, float farPlane = 100.0f,
                           const Vec3& light = kSunDirection)
{
    float splits[CSM_CASCADE_COUNT + 1];
    ComputeCascadeSplits(0.1f, farPlane, splits);
    std::vector<Mat4> out;
    for (int c = 0; c < CSM_CASCADE_COUNT; ++c) {
        out.push_back(ComputeCascadeShadowVP(eye.x, eye.y, eye.z, yawDeg, pitchDeg, splits[c], splits[c + 1],
                                             60.0f * kPi / 180.0f, 16.0f / 9.0f, light));
    }
    return out;
}

/// The renderer's point light face (+X, -X, +Y, -Y, +Z, -Z) and spot light matrices (updateLightingUBO).
Mat4 LocalShadowViewProj(const Vec3& pos, const Vec3& forward, const Vec3& up, float fovY, float range)
{
    return Mat4::Multiply(Mat4::Perspective(fovY, 1.0f, 0.05f, std::max(range, 0.1f)),
                          Mat4::LookAt(pos, vadd(pos, forward), up));
}
Mat4 PointFace(const Vec3& pos, int face, float range)
{
    const Vec3 faces[6] = {Vec3(1, 0, 0), Vec3(-1, 0, 0), Vec3(0, 1, 0), Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(0, 0, -1)};
    return LocalShadowViewProj(pos, faces[face], (face == 2 || face == 3) ? Vec3(0, 0, 1) : Vec3(0, 1, 0),
                               1.5707963f, range);
}

bool ShadowKeeps(const RenderScene& scene, const Mat4& viewProj, const ShadowLightRange* range, VisibilityMode mode,
                 const RenderObject* object)
{
    RenderVisibilitySet set;
    QueryShadowCasters(scene, Frustum::FromViewProjection(Mat4::Identity(), viewProj), range, mode, set);
    return object && set.IsVisible(object->id.index);
}

std::vector<uint32_t> ShadowVisible(const RenderScene& scene, const Mat4& viewProj, const ShadowLightRange* range,
                                    VisibilityMode mode)
{
    RenderVisibilitySet set;
    QueryShadowCasters(scene, Frustum::FromViewProjection(Mat4::Identity(), viewProj), range, mode, set);
    std::vector<uint32_t> out;
    for (const RenderObject* object : scene.Objects()) {
        if (set.IsVisible(object->id.index)) out.push_back(object->id.index);
    }
    return out;
}

void TestCascadeCasters()
{
    Scene scene("Cascades");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});                       // 0: unit cube
    meshes.meshes.push_back({AABB(Vec3(-500, -0.5f, -500), Vec3(500, 0.5f, 500))}); // 1: huge ground slab
    meshes.meshes.push_back({AABB(Vec3(0, 0, 0), Vec3(1, NAN, 1))});            // 2: unusable bounds
    const Vec3 eye(0, 1.8f, 0);
    // In view: a ground point 5 m ahead. Off screen: a caster 6 m toward the sun from it, above the camera's view,
    // whose shadow lands on that point.
    const Vec3 shadowed(0, 0, -5);
    Entity offscreen = AddMesh(scene, vsub(shadowed, vscale(kSunDirection, 6.0f)), 0);
    Entity behind = AddMesh(scene, Vec3(0, 0.5f, 3000), 0);    // far behind the camera and outside every cascade
    Entity ground = AddMesh(scene, Vec3(0, -0.5f, 0), 1);
    Entity invalid = AddMesh(scene, Vec3(0, 0, 9000), 2);
    // Straddles the boundary between cascades 0 and 1 along the view axis.
    float splits[CSM_CASCADE_COUNT + 1];
    ComputeCascadeSplits(0.1f, 100.0f, splits);
    Entity straddler = AddMesh(scene, Vec3(0, 0.5f, -splits[1]), 0, {}, Vec3(1, 1, 3));
    RenderScene render;
    for (uint64_t i = 0; i <= RenderSpatialIndex::kSettleSyncs; ++i) render.Synchronize(scene, {false, &meshes});
    auto object = [&](Entity e) { return render.FindByEntity(static_cast<entt::entity>(e)); };

    const Mat4 cameraView = ViewFor(eye, -kPi / 2, -0.035f);
    RenderVisibilitySet main;
    QueryVisibility(render, Frustum::FromViewProjection(cameraView, Perspective(60.0f, 16.0f / 9.0f, 0.1f, 100.0f)),
                    VisibilityMode::Spatial, main);
    CHECK(object(offscreen) && !main.IsVisible(object(offscreen)->id.index)); // the camera cannot see it...
    const std::vector<Mat4> cascades = Cascades(eye, -90.0f, -2.0f);
    CHECK(PointVisible(cascades[0], shadowed));
    for (VisibilityMode mode : {VisibilityMode::Linear, VisibilityMode::Spatial}) {
        CHECK(ShadowKeeps(render, cascades[0], nullptr, mode, object(offscreen))); // ...its cascade keeps it
        CHECK(ShadowKeeps(render, cascades[0], nullptr, mode, object(straddler)));
        CHECK(ShadowKeeps(render, cascades[1], nullptr, mode, object(straddler)));
        for (const Mat4& cascade : cascades) {
            CHECK(!ShadowKeeps(render, cascade, nullptr, mode, object(behind)));
            CHECK(ShadowKeeps(render, cascade, nullptr, mode, object(ground)));  // large: every cascade
            CHECK(ShadowKeeps(render, cascade, nullptr, mode, object(invalid))); // unknown bounds: always kept
        }
        CHECK(ShadowVisible(render, cascades[2], nullptr, mode) == ShadowVisible(render, cascades[2], nullptr, VisibilityMode::Linear));
    }
    // Off culls nothing: every record in every cascade, as before per-view culling.
    for (const Mat4& cascade : cascades) {
        CHECK(ShadowVisible(render, cascade, nullptr, VisibilityMode::Off).size() == render.Objects().size());
    }
    // A degenerate matrix gives an invalid frustum, which culls nothing.
    Mat4 zero = Mat4::Identity();
    for (float& v : zero.m) v = 0.0f;
    CHECK(ShadowVisible(render, zero, nullptr, VisibilityMode::Spatial).size() == render.Objects().size());

    // Moving caster and moving light: results follow each sync and each new light matrix.
    auto& t = behind.GetComponent<TransformComponent>();
    t.position = vsub(shadowed, vscale(kSunDirection, 3.0f));
    render.Synchronize(scene, {false, &meshes});
    CHECK(ShadowKeeps(render, cascades[0], nullptr, VisibilityMode::Spatial, object(behind)));
    // Sun straight down: the off-screen caster 6 m up the old sun direction now shadows (2.4, 0, -7.7), still in
    // cascade 0's square around the camera; the slanted one keeps its place in some cascade.
    const std::vector<Mat4> noon = Cascades(eye, -90.0f, -2.0f, 100.0f, Vec3(0.0f, -1.0f, 0.0001f));
    bool kept = false;
    for (const Mat4& cascade : noon) kept |= ShadowKeeps(render, cascade, nullptr, VisibilityMode::Spatial, object(offscreen));
    CHECK(kept);
    for (const Mat4& cascade : noon) {
        CHECK(ShadowVisible(render, cascade, nullptr, VisibilityMode::Spatial) ==
              ShadowVisible(render, cascade, nullptr, VisibilityMode::Linear));
    }
}

void TestLocalLightCasters()
{
    Scene scene("Local");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});
    meshes.meshes.push_back({AABB(Vec3(-50, -0.1f, -50), Vec3(50, 0.1f, 50))});
    meshes.meshes.push_back({AABB(Vec3(0, 0, 0), Vec3(NAN, 1, 1))});
    const Vec3 light(0, 3, 0);
    const float range = 10.0f;
    Entity plusX = AddMesh(scene, Vec3(5, 3, 0), 0);
    Entity farX = AddMesh(scene, Vec3(14, 3, 0), 0);          // inside the +X frustum, beyond the light's range
    Entity corner = AddMesh(scene, Vec3(4, 3, 4), 0);         // on the +X/+Z face boundary
    Entity floor = AddMesh(scene, Vec3(0, 0, 0), 1);          // below the light: every side face and -Y
    Entity invalid = AddMesh(scene, Vec3(500, 0, 0), 2);
    // Nonuniformly scaled and rotated: a long plank whose far end reaches into range.
    Entity plank = AddMesh(scene, Vec3(-16, 3, 0), 0, Vec3(0, 0.2f, 0), Vec3(14, 0.2f, 0.5f));
    RenderScene render;
    render.Synchronize(scene, {false, &meshes});
    auto object = [&](Entity e) { return render.FindByEntity(static_cast<entt::entity>(e)); };
    const ShadowLightRange reach{light, range};

    for (VisibilityMode mode : {VisibilityMode::Linear, VisibilityMode::Spatial}) {
        CHECK(ShadowKeeps(render, PointFace(light, 0, range), &reach, mode, object(plusX)));
        CHECK(!ShadowKeeps(render, PointFace(light, 1, range), &reach, mode, object(plusX)));
        CHECK(ShadowKeeps(render, PointFace(light, 0, range), &reach, mode, object(corner)));
        CHECK(ShadowKeeps(render, PointFace(light, 4, range), &reach, mode, object(corner)));
        CHECK(!ShadowKeeps(render, PointFace(light, 2, range), &reach, mode, object(floor))); // nothing above
        CHECK(ShadowKeeps(render, PointFace(light, 1, range), &reach, mode, object(plank)));
        for (int face = 0; face < 6; ++face) {
            CHECK(!ShadowKeeps(render, PointFace(light, face, range), &reach, mode, object(farX)));
            CHECK(ShadowKeeps(render, PointFace(light, face, range), &reach, mode, object(invalid)));
            if (face != 2) CHECK(ShadowKeeps(render, PointFace(light, face, range), &reach, mode, object(floor)));
        }
        // Spot light pointing down: the floor, not the objects level with the light.
        const Mat4 spot = LocalShadowViewProj(light, Vec3(0, -1, 0), Vec3(1, 0, 0), 0.7f, range);
        CHECK(ShadowKeeps(render, spot, &reach, mode, object(floor)));
        CHECK(!ShadowKeeps(render, spot, &reach, mode, object(plusX)));
    }
    // Off keeps the range test that predates culling, and nothing else.
    CHECK(ShadowKeeps(render, PointFace(light, 1, range), &reach, VisibilityMode::Off, object(plusX)));
    CHECK(!ShadowKeeps(render, PointFace(light, 0, range), &reach, VisibilityMode::Off, object(farX)));
    // The light moves: the far object comes into range.
    const ShadowLightRange moved{Vec3(8, 3, 0), range};
    CHECK(ShadowKeeps(render, PointFace(moved.center, 0, range), &moved, VisibilityMode::Spatial, object(farX)));
    CHECK(AabbIntersectsSphere(Box(Vec3(3, 0, 0), 0.5f), Vec3(0, 0, 0), 2.5f));
    CHECK(!AabbIntersectsSphere(Box(Vec3(3, 0, 0), 0.5f), Vec3(0, 0, 0), 2.49f));
    CHECK(AabbIntersectsSphere(AABB(Vec3(0, 0, 0), Vec3(NAN, 1, 1)), Vec3(100, 0, 0), 1.0f)); // unusable: kept
}

/// Shadow views over a churning scene: spatial equals the linear reference, and every object with a sampled point
/// inside the view's clip volume (and the light's range) is kept. Hot reload of a mesh's bounds is followed.
void TestRandomizedShadowViews()
{
    std::mt19937 rng(4242);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    Scene scene("RandomShadow");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});
    meshes.meshes.push_back({AABB(Vec3(-0.2f, 0, -0.2f), Vec3(0.2f, 8.0f, 0.2f))});
    meshes.meshes.push_back({AABB(Vec3(-30, -0.1f, -30), Vec3(30, 0.1f, 30))});
    RenderScene render;
    std::vector<Entity> live;
    auto randomEntity = [&]() {
        return AddMesh(scene, Vec3(u(rng) * 200, u(rng) * 15, u(rng) * 200), static_cast<size_t>(rng() % 3),
                       Vec3(u(rng), u(rng) * kPi, u(rng)),
                       Vec3(0.2f + std::abs(u(rng)) * 3, 0.2f + std::abs(u(rng)), 0.2f + std::abs(u(rng)) * 2));
    };
    for (int i = 0; i < 2500; ++i) live.push_back(randomEntity());
    int mismatches = 0, missed = 0, views = 0;
    uint64_t kept = 0, total = 0;
    for (int step = 0; step < 40; ++step) {
        for (int k = 0; k < 40; ++k) {
            auto& t = live[rng() % live.size()].GetComponent<TransformComponent>();
            t.position = vadd(t.position, Vec3(u(rng) * 20, u(rng) * 2, u(rng) * 20));
        }
        for (int k = 0; k < 5; ++k) {
            const size_t victim = rng() % live.size();
            scene.DestroyEntity(live[victim]);
            live[victim] = randomEntity();
        }
        if (step == 20) { // hot reload: new geometry behind a handle
            meshes.meshes[1].bounds = AABB(Vec3(-0.2f, 0, -0.2f), Vec3(0.2f, 25.0f, 0.2f));
            ++meshes.revision;
        }
        render.Synchronize(scene, {false, &meshes});
        CHECK(render.SyncedMeshBoundsRevision() == meshes.revision);
        const Vec3 eye(u(rng) * 150, 1.5f + std::abs(u(rng)) * 40, u(rng) * 150);
        const Vec3 sun = vnorm(Vec3(u(rng), -0.2f - std::abs(u(rng)), u(rng)));
        std::vector<std::pair<Mat4, std::optional<ShadowLightRange>>> shadowViews;
        for (const Mat4& cascade : Cascades(eye, u(rng) * 180.0f, u(rng) * 60.0f, 40.0f + std::abs(u(rng)) * 300.0f, sun))
            shadowViews.push_back({cascade, std::nullopt});
        const Vec3 lamp(u(rng) * 150, 1 + std::abs(u(rng)) * 10, u(rng) * 150);
        const float reach = 5.0f + std::abs(u(rng)) * 40.0f;
        for (int face = 0; face < 6; ++face) shadowViews.push_back({PointFace(lamp, face, reach), ShadowLightRange{lamp, reach}});
        const Vec3 aim = vnorm(Vec3(u(rng), -0.3f - std::abs(u(rng)), u(rng)));
        shadowViews.push_back({LocalShadowViewProj(lamp, aim, std::fabs(aim.y) > 0.99f ? Vec3(1, 0, 0) : Vec3(0, 1, 0),
                                                   0.3f + std::abs(u(rng)) * 2.0f, reach),
                               ShadowLightRange{lamp, reach}});
        for (const auto& [viewProj, range] : shadowViews) {
            const ShadowLightRange* r = range ? &*range : nullptr;
            const std::vector<uint32_t> linear = ShadowVisible(render, viewProj, r, VisibilityMode::Linear);
            const std::vector<uint32_t> spatial = ShadowVisible(render, viewProj, r, VisibilityMode::Spatial);
            ++views;
            if (linear != spatial) ++mismatches;
            kept += spatial.size();
            total += render.Objects().size();
            RenderVisibilitySet set;
            QueryShadowCasters(render, Frustum::FromViewProjection(Mat4::Identity(), viewProj), r,
                               VisibilityMode::Spatial, set);
            for (const RenderObject* object : render.Objects()) {
                const AABB& local = meshes.meshes[object->meshHandle].bounds;
                bool anyInside = false;
                for (int i = 0; i < 9 && !anyInside; ++i) {
                    const Vec3 p = i == 8 ? vscale(vadd(local.min, local.max), 0.5f)
                                          : Vec3((i & 1) ? local.max.x : local.min.x, (i & 2) ? local.max.y : local.min.y,
                                                 (i & 4) ? local.max.z : local.min.z);
                    const Vec3 world = Mat4::TransformPoint(object->model, p);
                    anyInside = PointVisible(viewProj, world) && (!r || vlen(vsub(world, r->center)) <= r->radius);
                }
                if (anyInside && !set.IsVisible(object->id.index)) ++missed;
            }
        }
    }
    CHECK(mismatches == 0);
    CHECK(missed == 0);
    std::cout << "[RenderVisibility] randomized shadow views: " << views << " views, " << mismatches
              << " spatial/linear mismatches, " << missed << " casters missed, "
              << (100.0 * static_cast<double>(kept) / static_cast<double>(total)) << "% of records kept per view\n";
}

/// Receiver-based cascade culling: a caster point inside a cascade whose ray along the light reaches a receiver (a
/// point in the camera frustum within the depths that sample the cascade) must keep its object, with no margin.
/// Also checks that the extra planes cull a meaningful share of what the cascade box alone keeps.
void TestCascadeReceiverPlanes()
{
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    Scene scene("Receivers");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});
    std::vector<Entity> casters;
    for (int i = 0; i < 300; ++i) {
        casters.push_back(AddMesh(scene, Vec3(u(rng) * 120, std::abs(u(rng)) * 30, u(rng) * 120), 0,
                                  Vec3(u(rng), u(rng) * kPi, u(rng)),
                                  Vec3(0.5f + std::abs(u(rng)) * 4, 0.5f + std::abs(u(rng)) * 12, 0.5f + std::abs(u(rng)) * 4)));
    }
    RenderScene render;
    render.Synchronize(scene, {false, &meshes});
    int missed = 0, required = 0, boxKept = 0, receiverKept = 0, planesAdded = 0, cases = 0;
    for (int trial = 0; trial < 6; ++trial) {
        const Vec3 eye(u(rng) * 40, 1.5f + std::abs(u(rng)) * 25, u(rng) * 40);
        const float yawDeg = u(rng) * 180.0f, pitchDeg = u(rng) * 50.0f;
        const Vec3 sun = vnorm(Vec3(u(rng), -0.15f - std::abs(u(rng)), u(rng)));
        const float farPlane = 60.0f + std::abs(u(rng)) * 100.0f;
        const Mat4 view = ViewFor(eye, yawDeg * kPi / 180.0f, pitchDeg * kPi / 180.0f);
        const Mat4 proj = Perspective(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
        float splits[CSM_CASCADE_COUNT + 1];
        ComputeCascadeSplits(0.1f, farPlane, splits);
        const std::vector<Mat4> cascades = Cascades(eye, yawDeg, pitchDeg, farPlane, sun);
        for (int c = 0; c < CSM_CASCADE_COUNT; ++c) {
            const float previousStart = c <= 1 ? 0.0f : splits[c - 1];
            const float d0 = c == 0 ? 0.0f : splits[c] - 0.1f * (splits[c] - previousStart), d1 = splits[c + 1];
            const Frustum box = Frustum::FromViewProjection(Mat4::Identity(), cascades[c]);
            Frustum tight = box;
            planesAdded += AddCascadeReceiverPlanes(tight, view, proj, d0, d1, sun, 0.0f);
            ++cases;
            RenderVisibilitySet boxSet, tightSet, linearSet;
            QueryVisibility(render, box, VisibilityMode::Spatial, boxSet);
            QueryShadowCasters(render, tight, nullptr, VisibilityMode::Spatial, tightSet);
            QueryShadowCasters(render, tight, nullptr, VisibilityMode::Linear, linearSet);
            boxKept += boxSet.VisibleCount();
            receiverKept += tightSet.VisibleCount();
            for (const RenderObject* object : render.Objects()) {
                CHECK(tightSet.IsVisible(object->id.index) == linearSet.IsVisible(object->id.index));
                if (tightSet.IsVisible(object->id.index)) continue;
                // Sample the caster and march each sample along the light looking for a receiver.
                bool needed = false;
                for (int k = 0; k < 27 && !needed; ++k) {
                    const Vec3 local((k % 3) * 0.5f - 0.5f, (k / 3 % 3) * 0.5f - 0.5f, (k / 9) * 0.5f - 0.5f);
                    const Vec3 q = Mat4::TransformPoint(object->model, local);
                    if (!PointVisible(cascades[c], q)) continue; // the GPU clips it from this cascade
                    for (float t = 0.0f; t < 200.0f && !needed; t += 0.25f) {
                        const Vec3 p = vadd(q, vscale(sun, t));
                        const float depth = Mat4::TransformPoint(view, p).z;
                        needed = depth >= d0 && depth <= d1 && PointVisible(Mat4::Multiply(proj, view), p);
                    }
                }
                if (needed) ++missed;
            }
            for (const RenderObject* object : render.Objects()) required += tightSet.IsVisible(object->id.index);
        }
    }
    CHECK(missed == 0);
    CHECK(planesAdded >= cases * 4);
    CHECK(receiverKept < boxKept); // the receiver planes must cull something across these views
    std::cout << "[RenderVisibility] cascade receiver planes: " << cases << " cascades, " << planesAdded
              << " planes, kept " << receiverKept << " of " << boxKept << " the cascade boxes keep, " << missed
              << " needed casters missed\n";
    // Degenerate input adds nothing (stays conservative).
    Frustum f = Frustum::FromViewProjection(Mat4::Identity(), Cascades(Vec3(0, 2, 0), 0, 0)[0]);
    Mat4 singular = Mat4::Identity();
    singular.m[0] = 0.0f;
    CHECK(AddCascadeReceiverPlanes(f, singular, Perspective(), 0, 10, kSunDirection, 1.0f) == 0);
    CHECK(AddCascadeReceiverPlanes(f, ViewFor(Vec3(0, 2, 0), 0, 0), Perspective(), 10, 5, kSunDirection, 1.0f) == 0);
    CHECK(f.planeCount == 6);
}

/// Per-view instance lists: each view batches only the instances it keeps, so one kept instance never brings its
/// whole batch along; the shared visibility set is reused across views and scenes without stale slots.
void TestShadowBatchMembership()
{
    Scene scene("Batches");
    FakeMeshes meshes;
    meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.5f)});
    std::vector<Entity> row;
    for (int i = 0; i < 100; ++i) row.push_back(AddMesh(scene, Vec3(static_cast<float>(i) * 3.0f, 0.5f, 0), 0));
    RenderScene render;
    render.Synchronize(scene, {false, &meshes});
    std::vector<DrawItem> casters;
    for (const RenderObject* object : render.Objects()) {
        DrawItem item;
        item.key.pipeline = 7;
        item.key.vertexBuffer = 1;
        item.key.indexBuffer = 2;
        item.key.indexCount = 36;
        item.row = object->id.index;
        casters.push_back(item);
    }
    // A point light at x = 30 reaching 4 m: only the cubes at x = 27, 30 and 33 are in range.
    const ShadowLightRange reach{Vec3(30, 0.5f, 0), 4.0f};
    RenderVisibilitySet shared;
    DrawBatcher batcher;
    uint32_t keptTotal = 0;
    for (int face = 0; face < 6; ++face) {
        QueryShadowCasters(render, Frustum::FromViewProjection(Mat4::Identity(), PointFace(reach.center, face, reach.radius)),
                           &reach, VisibilityMode::Spatial, shared);
        std::vector<DrawItem> items;
        AppendVisibleItems(casters, shared, items);
        std::vector<uint32_t> stream;
        std::vector<DrawBatch> batches;
        const DrawBatchStats stats = batcher.Build(items, true, stream, batches);
        CHECK(stats.items == items.size());
        CHECK(items.empty() || (batches.size() == 1 && batches[0].instanceCount == items.size()));
        for (uint32_t slot : stream) {
            bool known = false;
            for (const RenderObject* object : render.Objects()) {
                if (object->id.index != slot) continue;
                known = true;
                CHECK(std::abs(object->model.m[12] - 30.0f) <= 3.5f); // only cubes within reach
            }
            CHECK(known);
        }
        keptTotal += static_cast<uint32_t>(items.size());
    }
    // The light's own cube is in all six faces, its neighbours in the face toward them; 97 cubes are never drawn.
    CHECK(keptTotal == 8);
    // Instancing off: the same instances, one batch each, same order.
    {
        QueryShadowCasters(render, Frustum::FromViewProjection(Mat4::Identity(), PointFace(reach.center, 0, reach.radius)),
                           &reach, VisibilityMode::Spatial, shared);
        std::vector<DrawItem> items;
        AppendVisibleItems(casters, shared, items);
        std::vector<uint32_t> stream;
        std::vector<DrawBatch> batches;
        batcher.Build(items, false, stream, batches);
        CHECK(batches.size() == items.size());
    }
    // One grouping shared by many views gives exactly what batching each view's filtered list would.
    {
        std::vector<DrawItem> mixed = casters;
        for (size_t i = 0; i < mixed.size(); ++i) {
            mixed[i].key.material = static_cast<uint32_t>((i * 7) % 5);
            mixed[i].key.indexCount = 36 + static_cast<uint32_t>((i * 13) % 3) * 6;
        }
        DrawBatcher shared_;
        shared_.Group(mixed);
        uint32_t mismatches = 0;
        for (int view = 0; view < 12; ++view) {
            const ShadowLightRange r{Vec3(static_cast<float>(view) * 25.0f, 0.5f, 0), 4.0f + static_cast<float>(view) * 6.0f};
            QueryShadowCasters(render, Frustum::FromViewProjection(Mat4::Identity(), PointFace(r.center, view % 6, r.radius)),
                               &r, view % 3 == 0 ? VisibilityMode::Linear : VisibilityMode::Spatial, shared);
            for (bool instancing : {true, false}) {
                std::vector<DrawItem> items;
                AppendVisibleItems(mixed, shared, items);
                std::vector<uint32_t> refStream{99}, gotStream{99};
                std::vector<DrawBatch> refBatches, gotBatches;
                const DrawBatchStats a = batcher.Build(items, instancing, refStream, refBatches);
                const DrawBatchStats b = shared_.BuildVisible(mixed, shared, instancing, gotStream, gotBatches);
                // Batches with different materials may come in another order (materials sort by first use in the
                // grouped list); each batch's key and rows must match.
                auto contents = [](const std::vector<DrawBatch>& batches, const std::vector<uint32_t>& stream) {
                    std::vector<std::pair<DrawBatchKey, std::vector<uint32_t>>> out;
                    for (const DrawBatch& batch : batches) {
                        out.emplace_back(batch.key, std::vector<uint32_t>(stream.begin() + batch.firstInstance,
                                                                          stream.begin() + batch.firstInstance +
                                                                              batch.instanceCount));
                    }
                    std::stable_sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
                    return out;
                };
                const bool same = refStream.size() == gotStream.size() && refStream[0] == gotStream[0] &&
                                  contents(refBatches, refStream) == contents(gotBatches, gotStream) &&
                                  a.items == b.items && a.batches == b.batches &&
                                  a.instancedBatches == b.instancedBatches && a.largestBatch == b.largestBatch &&
                                  a.rows == b.rows && b.rows == shared.VisibleCount();
                mismatches += same ? 0u : 1u;
            }
        }
        CHECK(mismatches == 0);
    }
    // Scene switch: the set shrinks to the new scene's slots and reports nothing from the old one.
    Scene other("Other");
    AddMesh(other, Vec3(30, 0.5f, 0), 0);
    render.Synchronize(other, {false, &meshes});
    QueryShadowCasters(render, Frustum::FromViewProjection(Mat4::Identity(), PointFace(reach.center, 0, reach.radius)),
                       &reach, VisibilityMode::Spatial, shared);
    std::vector<DrawItem> stale;
    AppendVisibleItems(casters, shared, stale); // casters from the previous scene
    CHECK(shared.VisibleCount() <= 1);
    CHECK(stale.size() <= 1);
    render.Reset();
    QueryShadowCasters(render, Frustum::FromViewProjection(Mat4::Identity(), PointFace(reach.center, 0, reach.radius)),
                       &reach, VisibilityMode::Spatial, shared);
    stale.clear();
    AppendVisibleItems(casters, shared, stale);
    CHECK(stale.empty());
}

void Bench()
{
    std::cout << "objects,visible%,linearMs,spatialMs,boxesLinear,boxesSpatial,rebuildMs,indexKiB\n";
    for (int count : {1000, 5000, 10000, 25000, 50000}) {
        Scene scene("Bench");
        FakeMeshes meshes;
        meshes.meshes.push_back({Box(Vec3(0, 0, 0), 0.45f)});
        const int side = static_cast<int>(std::ceil(std::sqrt(count)));
        for (int i = 0; i < count; ++i) AddMesh(scene, Vec3((i % side) * 2.0f - side, 0.5f, (i / side) * 2.0f - side), 0);
        RenderScene render;
        for (uint64_t i = 0; i <= RenderSpatialIndex::kSettleSyncs; ++i) render.Synchronize(scene, {false, &meshes});
        const auto& stats = render.Spatial().GetStats();
        const float L = side * 2.0f;
        struct View { const char* name; Vec3 eye; float pitch; };
        for (const View& v : {View{"all", Vec3(0, L * 0.95f, 0.01f), -1.553f}, View{"half", Vec3(0, L * 0.95f, L / 2), -1.553f},
                              View{"tenth", Vec3(0, L * 0.21f, 0.01f), -1.553f}, View{"none", Vec3(0, 30, 0), 1.0f}}) {
            const Frustum f = Frustum::FromViewProjection(ViewFor(v.eye, -kPi / 2, v.pitch), Perspective());
            RenderVisibilitySet set;
            VisibilityQueryStats linear{}, spatial{};
            float linearMs = 1e9f, spatialMs = 1e9f;
            for (int r = 0; r < 20; ++r) {
                linear = QueryVisibility(render, f, VisibilityMode::Linear, set);
                spatial = QueryVisibility(render, f, VisibilityMode::Spatial, set);
                linearMs = std::min(linearMs, linear.ms);
                spatialMs = std::min(spatialMs, spatial.ms);
            }
            std::cout << count << "," << v.name << " " << (100.0 * spatial.visible / count) << "," << linearMs << ","
                      << spatialMs << "," << linear.boxesTested << "," << spatial.boxesTested << "," << stats.lastBuildMs
                      << "," << stats.memoryBytes / 1024 << "\n";
        }
    }
}

} // namespace

int main()
{
    TestFrustumConstruction();
    TestFrustumBoundaries();
    TestTransformedBounds();
    TestSkinBounds();
    TestBoundsFromSourceAndFallback();
    TestSkinnedRecordBounds();
    TestIdentityAndLifecycle();
    TestRandomizedEquivalence();
    TestCascadeCasters();
    TestLocalLightCasters();
    TestRandomizedShadowViews();
    TestShadowBatchMembership();
    TestCascadeReceiverPlanes();
    if (const char* bench = std::getenv("HEPHAESTUS_VISIBILITY_BENCH"); bench && bench[0] == '1') Bench();
    if (g_failures) {
        std::cerr << g_failures << " visibility check(s) failed\n";
        return 1;
    }
    std::cout << "RenderVisibility tests passed\n";
    return 0;
}
