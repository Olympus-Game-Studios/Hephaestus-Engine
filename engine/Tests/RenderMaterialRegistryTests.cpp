// Persistent material registry and per-record material caches: stable identities, deduplication by value, reference
// counting with id reuse, the change log GPU copies synchronize from, and record caches over a real render scene
// through material edits, path overrides, asset reloads, shader changes, incomplete textures, deletes, slot reuse,
// scene switches and unloads. A randomized sequence checks that no cached reference ever names stale data. The
// Standard material compiler path (A4.4) checks when materials are lowered and compiled, deduplication of compiled
// data, revisions, hot reload, programs, textures that load late and scene switches.
// No GPU needed.
//
// HEPHAESTUS_MATERIAL_BENCH=1 prints cold and warm cache times for 1k-50k records.
#include "Assets/CompiledMaterialShader.h"
#include "Gfx/StandardMaterialCompiler.h"
#include "Material/UniversalMaterial.h"
#include "Render/RenderMaterialRegistry.h"
#include "Render/RenderScene.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <unordered_set>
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

/// Registry data in these tests: albedo, whether a texture loaded, whether the material has a program.
struct Data {
    float albedo[3] = {1.0f, 1.0f, 1.0f};
    uint32_t texture = 0;
    uint32_t program = 0;
    uint32_t pad[3] = {};
};

Data Make(float r)
{
    Data d;
    d.albedo[0] = r;
    return d;
}

/// The renderer's side: asset paths (each with an identity in the store), each record's own copy, programs,
/// textures that load.
struct FakeSource : RenderMaterialSource {
    MaterialStore& store;
    std::map<std::string, MaterialComponent> assets;
    std::map<std::string, MaterialId> ids;
    std::unordered_set<MaterialId, MaterialIdHash> programs;
    std::set<std::string> loadedTextures;
    int builds = 0;

    explicit FakeSource(MaterialStore& materials) : store(materials) {}
    FakeSource(const FakeSource&) = default;
    /// The asset's identity, created on first use (assets keep theirs when their values change).
    MaterialId Asset(const std::string& path)
    {
        MaterialId& id = ids[path];
        if (!store.IsValid(id)) id = store.Create(MaterialKind::Asset, &assets[path]);
        return id;
    }
    MaterialRef ResolveSlot(const RenderScene& scene, const RenderObject& object, int slot) override
    {
        if (static_cast<size_t>(slot) < object.materialPaths.size()) {
            const std::string& path = scene.Path(object.materialPaths[slot]);
            if (assets.count(path)) return {Asset(path), &assets[path]};
        }
        return {object.materialId, object.material.get()};
    }
    size_t SlotCount(const RenderObject& object) override { return std::max<size_t>(1, object.materialPaths.size()); }
    bool BuildData(const MaterialRef& ref, void* out) override
    {
        const MaterialComponent* material = ref.values;
        ++builds;
        Data d;
        bool complete = true;
        if (material) {
            d.albedo[0] = material->albedo.x;
            d.albedo[1] = material->albedo.y;
            d.albedo[2] = material->albedo.z;
            if (material->useAlbedoTexture) {
                d.texture = loadedTextures.count(material->albedoTexturePath) ? 1u : 0u;
                complete = d.texture != 0;
            }
            d.program = programs.count(ref.id) ? 1u : 0u;
        }
        std::memcpy(out, &d, sizeof(d));
        return complete;
    }
    bool HasProgram(const MaterialRef& ref) override { return programs.count(ref.id) != 0; }
};

Entity AddMesh(Scene& scene, const Vec3& position, const std::string& materialPath = {})
{
    Entity entity = scene.CreateEntity("M");
    entity.GetComponent<TransformComponent>().position = position;
    auto& mesh = entity.AddComponent<MeshRendererComponent>();
    mesh.meshHandle = 0;
    mesh.meshAssetPath = "test://mesh";
    if (!materialPath.empty()) mesh.appliedMaterialPaths = {materialPath};
    return entity;
}

/// One frame: every record's slots, as the main pass reads them.
void Frame(RenderMaterialCache& cache, const RenderScene* render, FakeSource& source)
{
    cache.BeginFrame(render);
    if (!render) return;
    for (const RenderObject* object : render->Objects()) cache.Record(*render, *object, source);
}

const RenderMaterialCache::Slot& SlotOf(RenderMaterialCache& cache, const RenderScene& render, FakeSource& source,
                                        Entity entity)
{
    const RenderObject* object = render.FindByEntity(static_cast<entt::entity>(entity));
    return cache.Record(render, *object, source)[0];
}

/// Every record slot's entry holds the data its material builds to now, and is referenced at least once per slot.
void CheckCurrent(RenderMaterialRegistry& registry, RenderMaterialCache& cache, const RenderScene& render,
                  FakeSource& source)
{
    std::map<uint32_t, uint32_t> uses;
    FakeSource probe = source; // builds without counting
    for (const RenderObject* object : render.Objects()) {
        const auto& slots = cache.Record(render, *object, source);
        for (size_t i = 0; i < slots.size(); ++i) {
            const MaterialRef resolved = source.ResolveSlot(render, *object, static_cast<int>(i));
            CHECK(slots[i].material == resolved.values);
            CHECK(slots[i].id == resolved.id);
            Data expected;
            probe.BuildData(resolved, &expected);
            CHECK(registry.IsLive(slots[i].entry));
            CHECK(std::memcmp(registry.Data(slots[i].entry), &expected, sizeof(Data)) == 0);
            CHECK(slots[i].program == source.HasProgram(resolved));
            ++uses[slots[i].entry];
        }
    }
    for (const auto& [entry, count] : uses) {
        if (entry != RenderMaterialRegistry::kDefault) CHECK(registry.RefCount(entry) >= count);
    }
}

void TestRegistryIdentity()
{
    RenderMaterialRegistry registry;
    const Data defaults;
    registry.Reset(sizeof(Data), &defaults);
    CHECK(registry.LiveCount() == 1 && registry.Capacity() == 1 && registry.IsLive(0));

    // Equal data, one entry: identity follows value, references are counted.
    const Data red = Make(0.5f), blue = Make(0.25f);
    const uint32_t a = registry.Acquire(&red);
    CHECK(a != 0 && registry.Acquire(&red) == a && registry.RefCount(a) == 2);
    const uint32_t b = registry.Acquire(&blue);
    CHECK(b != a && registry.LiveCount() == 3);
    CHECK(registry.Acquire(&defaults) == 0); // the default's data is the default entry
    registry.Release(0);                     // and is never freed
    CHECK(registry.IsLive(0));

    // An entry lives while referenced, then its id is free for other data.
    registry.Release(a);
    CHECK(registry.IsLive(a) && registry.RefCount(a) == 1);
    registry.Release(a);
    CHECK(!registry.IsLive(a) && registry.LiveCount() == 2);
    const Data green = Make(0.75f);
    CHECK(registry.Acquire(&green) == a); // reused id, new data
    CHECK(std::memcmp(registry.Data(a), &green, sizeof(Data)) == 0);
    CHECK(registry.Acquire(&red) != a);   // the old data is not found under the reused id

    // No fixed limit, and ids stay dense: capacity follows the most entries alive at once.
    std::vector<uint32_t> many;
    for (int i = 0; i < 5000; ++i) {
        const Data d = Make(1000.0f + float(i));
        many.push_back(registry.Acquire(&d));
    }
    const uint32_t peak = registry.Capacity();
    CHECK(registry.LiveCount() == 5004 && peak == 5004);
    for (uint32_t id : many) registry.Release(id);
    for (int i = 0; i < 20000; ++i) { // churn never grows the id space
        const Data d = Make(-float(i));
        registry.Release(registry.Acquire(&d));
    }
    CHECK(registry.Capacity() == peak && registry.LiveCount() == 4);
    const RenderMaterialRegistry::Stats stats = registry.GetStats();
    CHECK(stats.freed == stats.created - 3);
}

void TestChangeLog()
{
    RenderMaterialRegistry registry;
    const Data defaults;
    registry.Reset(sizeof(Data), &defaults);

    // Three GPU copies (frames in flight), each synchronized in turn from its own cursor.
    struct Copy {
        std::vector<Data> data;
        uint64_t cursor = 0;
        bool written = false;
        size_t writes = 0;
    } copies[3];
    auto sync = [&](Copy& copy) {
        copy.data.resize(registry.Capacity());
        copy.writes = 0;
        auto write = [&](uint32_t id) {
            if (!registry.IsLive(id)) return;
            std::memcpy(&copy.data[id], registry.Data(id), sizeof(Data));
            ++copy.writes;
        };
        const uint32_t* changed = nullptr;
        size_t count = 0;
        if (copy.written && registry.ChangedSince(copy.cursor, changed, count)) {
            for (size_t i = 0; i < count; ++i) write(changed[i]);
        } else {
            for (uint32_t id = 0; id < registry.Capacity(); ++id) write(id);
        }
        copy.cursor = registry.ChangeCursor();
        copy.written = true;
        uint64_t keep = copy.cursor;
        for (const Copy& other : copies) {
            if (other.written) keep = std::min(keep, other.cursor);
        }
        registry.TrimChanges(keep);
    };
    auto matches = [&](const Copy& copy) {
        for (uint32_t id = 0; id < registry.Capacity(); ++id) {
            if (registry.IsLive(id) && std::memcmp(&copy.data[id], registry.Data(id), sizeof(Data)) != 0) return false;
        }
        return true;
    };

    std::mt19937 rng(7);
    std::vector<uint32_t> held;
    int quiet = 0;
    for (int frame = 0; frame < 600; ++frame) {
        const int ops = frame % 50 < 6 ? 0 : static_cast<int>(rng() % 6); // quiet stretches: copies catch up, then idle
        for (int i = 0; i < ops; ++i) {
            if (!held.empty() && rng() % 3 == 0) {
                const size_t k = rng() % held.size();
                registry.Release(held[k]);
                held.erase(held.begin() + static_cast<long>(k));
            } else {
                const Data d = Make(float(rng() % 40));
                held.push_back(registry.Acquire(&d));
            }
        }
        Copy& copy = copies[frame % 3];
        const bool unchanged = copy.written && registry.ChangeCursor() == copy.cursor;
        sync(copy);
        CHECK(matches(copy));
        if (unchanged) CHECK(copy.writes == 0); // nothing changed since this copy last synchronized: nothing written
        quiet += unchanged ? 1 : 0;
    }
    CHECK(quiet > 20);
    // A cursor from before the trimmed log cannot synchronize incrementally.
    const uint32_t* changed = nullptr;
    size_t count = 0;
    CHECK(!registry.ChangedSince(0, changed, count) || registry.ChangeCursor() == count);
    // A reset (device or project teardown) restarts every copy.
    registry.Reset(sizeof(Data), &defaults);
    CHECK(registry.LiveCount() == 1 && registry.Capacity() == 1);
}

void TestRecordCaches()
{
    RenderMaterialRegistry registry;
    const Data defaults;
    registry.Reset(sizeof(Data), &defaults);
    auto store = std::make_shared<MaterialStore>();
    const RenderSceneSyncOptions sync{false, nullptr, store};
    RenderMaterialCache cache(registry, *store);
    FakeSource source(*store);
    source.assets["a.hematerial"].albedo = Vec3(0.2f, 0.3f, 0.4f);
    source.assets["b.hematerial"].albedo = Vec3(0.9f, 0.1f, 0.1f);

    Scene scene("Materials");
    RenderScene render;
    std::vector<Entity> shared, own;
    for (int i = 0; i < 1000; ++i) shared.push_back(AddMesh(scene, Vec3(float(i), 0, 0), "a.hematerial"));
    for (int i = 0; i < 1000; ++i) {
        own.push_back(AddMesh(scene, Vec3(float(i), 5, 0)));
        own.back().AddComponent<MaterialComponent>().albedo = Vec3(float(i % 4), 0, 0); // per-entity copies
    }
    render.Synchronize(scene, sync);

    // First frame: the asset is built once for 1,000 records; 1,000 copies collapse to 4 entries.
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 2000 && cache.Frame().sharedMisses == 1);
    CHECK(source.builds == 1001);
    CHECK(registry.LiveCount() == 1 + 1 + 4);
    const uint32_t assetEntry = SlotOf(cache, render, source, shared[0]).entry;
    CHECK(SlotOf(cache, render, source, shared[999]).entry == assetEntry);
    CHECK(SlotOf(cache, render, source, own[0]).entry == SlotOf(cache, render, source, own[4]).entry);
    CheckCurrent(registry, cache, render, source);

    // Unchanged frames: nothing resolved or built, identities stable.
    source.builds = 0;
    const uint64_t cursor = registry.ChangeCursor();
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 0 && cache.Frame().recordHits == 2000 && source.builds == 0);
    CHECK(registry.ChangeCursor() == cursor && SlotOf(cache, render, source, shared[0]).entry == assetEntry);

    // Moving objects keep their materials: only content changes invalidate a record.
    for (int i = 0; i < 100; ++i) shared[i].GetComponent<TransformComponent>().position.y += 1.0f;
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 0);

    // A runtime property change: that record alone, a new entry; the entry it left stays for the others.
    const uint32_t before = SlotOf(cache, render, source, own[0]).entry;
    own[0].GetComponent<MaterialComponent>().albedo = Vec3(7, 7, 7);
    render.Synchronize(scene, sync);
    source.builds = 0;
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 1 && source.builds == 1);
    CHECK(SlotOf(cache, render, source, own[0]).entry != before && registry.IsLive(before));
    CheckCurrent(registry, cache, render, source);

    // Material override (slot path) and replacement: the record follows its new material.
    shared[1].GetComponent<MeshRendererComponent>().appliedMaterialPaths = {"b.hematerial"};
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 1);
    CHECK(SlotOf(cache, render, source, shared[1]).material == &source.assets["b.hematerial"]);
    CheckCurrent(registry, cache, render, source);

    // Asset hot reload (in place, same address): after Invalidate every record sees the new values; the asset's old
    // entry is freed once nothing holds it.
    source.assets["a.hematerial"].albedo = Vec3(0.6f, 0.6f, 0.6f);
    cache.Invalidate();
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 2000 && cache.Frame().sharedMisses == 2);
    const uint32_t reloaded = SlotOf(cache, render, source, shared[0]).entry;
    CHECK(reinterpret_cast<const Data*>(registry.Data(reloaded))->albedo[0] == 0.6f);
    CHECK(reloaded != assetEntry && !registry.IsLive(assetEntry)); // the old values are gone, not shadowing the new
    CheckCurrent(registry, cache, render, source);

    // Shader change: a compiled graph on the asset reaches its records' program flag and data.
    source.programs.insert(source.Asset("a.hematerial"));
    cache.Invalidate();
    Frame(cache, &render, source);
    CHECK(SlotOf(cache, render, source, shared[0]).program && !SlotOf(cache, render, source, shared[1]).program);
    CheckCurrent(registry, cache, render, source);
    source.programs.clear();
    cache.Invalidate();

    // A texture that has not loaded: the record is used with what it has, and retried until it loads.
    own[5].GetComponent<MaterialComponent>().useAlbedoTexture = true;
    own[5].GetComponent<MaterialComponent>().albedoTexturePath = "late.png";
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    CHECK(reinterpret_cast<const Data*>(registry.Data(SlotOf(cache, render, source, own[5]).entry))->texture == 0);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 0); // no retry before Retry
    source.loadedTextures.insert("late.png");
    cache.Retry();
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 1);
    CHECK(reinterpret_cast<const Data*>(registry.Data(SlotOf(cache, render, source, own[5]).entry))->texture == 1);
    cache.Retry();
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 0); // complete now: Retry no longer rebuilds it

    // Deletion: the record's references go at the next frame; a unique entry is freed.
    own[0].GetComponent<MaterialComponent>().albedo = Vec3(42, 0, 0);
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    const uint32_t unique = SlotOf(cache, render, source, own[0]).entry;
    const RenderObject* doomed = render.FindByEntity(static_cast<entt::entity>(own[0]));
    const uint32_t doomedSlot = doomed->id.index;
    scene.DestroyEntity(own[0]);
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    CHECK(!registry.IsLive(unique));

    // Slot reuse: the new record in the old slot is resolved from scratch, never served the old one's slots.
    Entity replacement = AddMesh(scene, Vec3(0, 9, 0), "b.hematerial");
    render.Synchronize(scene, sync);
    const RenderObject* fresh = render.FindByEntity(static_cast<entt::entity>(replacement));
    CHECK(fresh && fresh->id.index == doomedSlot);
    Frame(cache, &render, source);
    CHECK(SlotOf(cache, render, source, replacement).material == &source.assets["b.hematerial"]);
    CheckCurrent(registry, cache, render, source);

    // Scene switch and back, repeatedly (editor scene changes, Play copies): entries and ids stay bounded.
    Scene other("Other");
    for (int i = 0; i < 300; ++i) AddMesh(other, Vec3(float(i), 0, 3), i % 2 ? "a.hematerial" : "b.hematerial");
    uint32_t capacity = 0, live = 0;
    for (int cycle = 0; cycle < 20; ++cycle) {
        render.Synchronize(other, sync);
        Frame(cache, &render, source);
        CheckCurrent(registry, cache, render, source);
        render.Synchronize(scene, sync);
        Frame(cache, &render, source);
        if (cycle == 1) {
            capacity = registry.Capacity();
            live = registry.LiveCount();
        }
        if (cycle > 1) CHECK(registry.Capacity() == capacity && registry.LiveCount() == live);
    }
    CheckCurrent(registry, cache, render, source);

    // Unload: every record's references go; what stays is the default and one entry per asset material the
    // renderer still holds (the asset cache keeps those materials too).
    render.Reset();
    Frame(cache, &render, source);
    CHECK(registry.LiveCount() == 1 + 2);
    Frame(cache, nullptr, source);
    CHECK(registry.LiveCount() == 1 + 2);
    // A registry reset (device teardown) forgets everything.
    cache.Clear();
    registry.Reset(sizeof(Data), &defaults);
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    CheckCurrent(registry, cache, render, source);
}

/// Random edits, reloads and deletes: every frame, every cached slot names live, current data.
void TestRandomized()
{
    RenderMaterialRegistry registry;
    const Data defaults;
    registry.Reset(sizeof(Data), &defaults);
    auto store = std::make_shared<MaterialStore>();
    const RenderSceneSyncOptions sync{false, nullptr, store};
    RenderMaterialCache cache(registry, *store);
    FakeSource source(*store);
    const char* paths[] = {"a", "b", "c", "d"};
    for (const char* path : paths) source.assets[path].albedo = Vec3(float(path[0]), 0, 0);
    Scene scene("Random");
    RenderScene render;
    std::vector<Entity> entities;
    std::mt19937 rng(11);
    for (int frame = 0; frame < 300; ++frame) {
        const int ops = static_cast<int>(rng() % 8);
        for (int i = 0; i < ops; ++i) {
            const uint32_t op = rng() % 7;
            if (op == 0 || entities.empty()) {
                entities.push_back(AddMesh(scene, Vec3(float(rng() % 50), 0, 0), rng() % 2 ? paths[rng() % 4] : ""));
                if (rng() % 2) entities.back().AddComponent<MaterialComponent>().albedo = Vec3(float(rng() % 5), 0, 0);
                continue;
            }
            Entity entity = entities[rng() % entities.size()];
            if (op == 1) {
                scene.DestroyEntity(entity);
                entities.erase(std::find(entities.begin(), entities.end(), entity));
            } else if (op == 2 && entity.HasComponent<MaterialComponent>()) {
                entity.GetComponent<MaterialComponent>().albedo.y = float(rng() % 5);
            } else if (op == 3) {
                entity.GetComponent<MeshRendererComponent>().appliedMaterialPaths = {paths[rng() % 4]};
            } else if (op == 4) {
                source.assets[paths[rng() % 4]].albedo.z = float(rng() % 9); // reload in place
                cache.Invalidate();
            } else if (op == 5) {
                entity.GetComponent<TransformComponent>().position.x += 1.0f;
            } else {
                if (entity.HasComponent<MaterialComponent>()) entity.RemoveComponent<MaterialComponent>();
            }
        }
        render.Synchronize(scene, sync);
        Frame(cache, &render, source);
        CheckCurrent(registry, cache, render, source);
        if (g_failures > 20) return;
    }
}

/// Graph parameter blocks (A4.7): value deduplication, reference counts, reuse of freed space by size, the change log
/// a GPU copy follows, and a randomized sequence checked against a model of what every live block must hold.
/// Entries own the parameter block they name (a material's texture layers), and shared materials no record uses any
/// more give theirs back on request.
void TestEntryBlocks()
{
    struct Entry {
        uint32_t value = 0, base = 0;
    };
    RenderParameterBlocks blocks;
    RenderMaterialRegistry registry;
    registry.SetBlocks(&blocks, {offsetof(Entry, base)});
    const Entry none;
    registry.Reset(sizeof(Entry), &none);
    const RenderParameterBlocks::Value layer{1, 2, 3, 4};
    const uint32_t base = blocks.Acquire(&layer, 1);
    const Entry x{1, base}, y{2, base};
    const uint32_t first = registry.Acquire(&x), second = registry.Acquire(&y);
    CHECK(registry.Acquire(&x) == first && blocks.RefCount(base) == 3); // one per live entry, not per use
    blocks.Release(base);                                                 // what compiled the data lets go
    registry.Release(first);
    CHECK(blocks.RefCount(base) == 2);
    registry.Release(first);
    CHECK(blocks.RefCount(base) == 1 && blocks.BlockSize(base) == 1);
    registry.Release(second);
    CHECK(blocks.LiveBlocks() == 0);
}

void TestParameterBlocks()
{
    using Value = RenderParameterBlocks::Value;
    RenderParameterBlocks blocks;
    CHECK(blocks.Capacity() == 1 && blocks.LiveBlocks() == 0);
    CHECK(blocks.Acquire(nullptr, 0) == 0); // no parameters: no storage
    const Value a[2] = {{1, 2, 3, 0}, {0.5f, 0, 0, 0}};
    const Value b[2] = {{1, 2, 3, 0}, {0.25f, 0, 0, 0}};
    const uint64_t cursor = blocks.ChangeCursor();
    const uint32_t baseA = blocks.Acquire(a, 2);
    CHECK(baseA == 1 && blocks.Capacity() == 3);
    CHECK(blocks.Acquire(a, 2) == baseA && blocks.RefCount(baseA) == 2); // equal values share a block
    const uint32_t baseB = blocks.Acquire(b, 2);
    CHECK(baseB != baseA && blocks.BlockSize(baseB) == 2 && blocks.LiveValues() == 4);
    CHECK(std::memcmp(blocks.Data() + baseB, b, sizeof(b)) == 0);
    CHECK(blocks.Acquire(a, 1) != baseA); // a prefix is another block
    const uint32_t* changed = nullptr;
    size_t count = 0;
    CHECK(blocks.ChangedSince(cursor, changed, count) && count == 3);
    blocks.Release(baseA);
    CHECK(blocks.RefCount(baseA) == 1);
    blocks.Release(baseA);
    CHECK(blocks.BlockSize(baseA) == 0);
    const uint32_t capacity = blocks.Capacity();
    const Value c[2] = {{9, 9, 9, 9}, {8, 8, 8, 8}};
    const uint32_t baseC = blocks.Acquire(c, 2);
    CHECK(baseC == baseA && blocks.Capacity() == capacity); // freed space of the same size, no growth
    CHECK(blocks.ChangedSince(blocks.ChangeCursor() - 1, changed, count) && count == 1 && changed[0] == baseC);
    blocks.TrimChanges(blocks.ChangeCursor());
    CHECK(!blocks.ChangedSince(cursor, changed, count)); // trimmed past: a copy rewrites everything
    blocks.Clear();
    CHECK(blocks.Capacity() == 1 && blocks.LiveBlocks() == 0);

    // Randomized: acquire and release blocks of 1-6 vec4s; every live block keeps its values, no two overlap, and
    // storage stays within the per-size peaks.
    std::mt19937 rng(47);
    std::vector<std::pair<uint32_t, std::vector<Value>>> held;
    std::map<uint32_t, uint32_t> liveBySize, peakBySize;
    for (int step = 0; step < 20000; ++step) {
        if (held.empty() || rng() % 2) {
            std::vector<Value> values(1 + rng() % 6);
            for (Value& v : values) v = {float(rng() % 4), 0, 0, 0}; // few distinct values: sharing happens
            const uint32_t base = blocks.Acquire(values.data(), uint32_t(values.size()));
            held.push_back({base, values});
        } else {
            const size_t i = rng() % held.size();
            blocks.Release(held[i].first);
            held.erase(held.begin() + long(i));
        }
        if (step % 500 == 0 || step == 19999) {
            std::map<uint32_t, uint32_t> distinct; // base -> size
            for (const auto& [base, values] : held) {
                CHECK(blocks.BlockSize(base) == values.size());
                CHECK(std::memcmp(blocks.Data() + base, values.data(), values.size() * sizeof(Value)) == 0);
                distinct[base] = uint32_t(values.size());
            }
            uint32_t end = 1;
            liveBySize.clear();
            for (const auto& [base, size] : distinct) {
                CHECK(base >= end); // no overlap, and never the zero block
                end = base + size;
                ++liveBySize[size];
            }
            for (const auto& [size, live] : liveBySize) peakBySize[size] = std::max(peakBySize[size], live);
            CHECK(blocks.LiveBlocks() == distinct.size());
        }
    }
    uint64_t bound = 1;
    for (const auto& [size, peak] : peakBySize) bound += uint64_t(size) * (peak + 64); // sampled peaks: slack
    CHECK(blocks.Capacity() <= bound);
}

/// A4.7 selective invalidation: a material change rebuilds its shared entry and only the records using it; records
/// that stopped using it are not touched; dependents stay bounded under churn; deletion, slot reuse and scene
/// switches leave no stale reference; and a randomized sequence of per-material invalidations matches a cache rebuilt
/// from scratch every frame.
void TestSelectiveInvalidation()
{
    RenderMaterialRegistry registry;
    const Data defaults;
    registry.Reset(sizeof(Data), &defaults);
    auto store = std::make_shared<MaterialStore>();
    const RenderSceneSyncOptions sync{false, nullptr, store};
    RenderMaterialCache cache(registry, *store);
    FakeSource source(*store);
    source.assets["a"].albedo = Vec3(0.1f, 0, 0);
    source.assets["b"].albedo = Vec3(0.2f, 0, 0);
    source.assets["c"].albedo = Vec3(0.3f, 0, 0);
    Scene scene("Selective");
    RenderScene render;
    std::vector<Entity> onA, onB, own;
    for (int i = 0; i < 1000; ++i) onA.push_back(AddMesh(scene, Vec3(float(i), 0, 0), "a"));
    for (int i = 0; i < 1000; ++i) onB.push_back(AddMesh(scene, Vec3(float(i), 1, 0), "b"));
    for (int i = 0; i < 500; ++i) {
        own.push_back(AddMesh(scene, Vec3(float(i), 2, 0)));
        own.back().AddComponent<MaterialComponent>().albedo = Vec3(float(i % 3), 0, 0);
    }
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    const MaterialId a = source.Asset("a"), b = source.Asset("b"), c = source.Asset("c");
    CHECK(cache.DependentCount(a) == 1000 && cache.DependentCount(b) == 1000);

    // A reload of a: one shared rebuild and its 1,000 records; b's records and the own copies are untouched.
    source.assets["a"].albedo = Vec3(0.6f, 0, 0);
    source.builds = 0;
    const uint32_t entryB = SlotOf(cache, render, source, onB[0]).entry;
    cache.InvalidateMaterial(a);
    CHECK(cache.GetTotals().recordsInvalidated == 1000 && cache.GetTotals().invalidations == 0);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 1000 && cache.Frame().sharedMisses == 1 && source.builds == 1);
    CHECK(SlotOf(cache, render, source, onB[0]).entry == entryB);
    CheckCurrent(registry, cache, render, source);

    // A material no record uses, or no material at all: nothing is rebuilt.
    cache.InvalidateMaterial(c);
    cache.InvalidateMaterial(MaterialId{});
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 0);

    // Records that move from a to b are b's dependents now; invalidating a reaches only those still on a.
    for (int i = 0; i < 100; ++i) onA[i].GetComponent<MeshRendererComponent>().appliedMaterialPaths = {"b"};
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    const uint64_t before = cache.GetTotals().recordsInvalidated;
    cache.InvalidateMaterial(a);
    CHECK(cache.GetTotals().recordsInvalidated - before == 900);
    CHECK(cache.DependentCount(a) == 900); // compacted while invalidating
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 900);
    cache.InvalidateMaterial(b);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 1100);
    CheckCurrent(registry, cache, render, source);

    // Churn: one record switching between a and c thousands of times keeps the lists proportional to their users.
    for (int i = 0; i < 5000; ++i) {
        onA[500].GetComponent<MeshRendererComponent>().appliedMaterialPaths = {i % 2 ? "a" : "c"};
        render.Synchronize(scene, sync);
        cache.Record(render, *render.FindByEntity(static_cast<entt::entity>(onA[500])), source);
    }
    CHECK(cache.DependentCount(a) <= 2 * 900 + 64 && cache.DependentCount(c) <= 2 * 1 + 64);

    // A record's own copy (an editor shader override): that record alone.
    cache.InvalidateRecord(render.FindByEntity(static_cast<entt::entity>(own[7]))->id.index);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 1);

    // Deletion and slot reuse: invalidating after records using a were destroyed, and their slots reused by records
    // on b, reaches only the remaining users of a.
    for (int i = 600; i < 700; ++i) scene.DestroyEntity(onA[i]);
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    std::vector<Entity> replacements;
    for (int i = 0; i < 100; ++i) replacements.push_back(AddMesh(scene, Vec3(float(i), 9, 0), "b"));
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    const uint64_t beforeDelete = cache.GetTotals().recordsInvalidated;
    cache.InvalidateMaterial(a);
    const uint64_t users = cache.GetTotals().recordsInvalidated - beforeDelete;
    CHECK(users == 800 || users == 801); // record 500 ended on a or c
    Frame(cache, &render, source);
    CheckCurrent(registry, cache, render, source);

    // Scene switch: the other scene's records are not a's dependents; invalidating a there rebuilds only its users.
    Scene other("Other");
    for (int i = 0; i < 50; ++i) AddMesh(other, Vec3(float(i), 0, 3), i % 2 ? "a" : "b");
    render.Synchronize(other, sync);
    Frame(cache, &render, source);
    cache.InvalidateMaterial(a);
    Frame(cache, &render, source);
    CHECK(cache.Frame().recordMisses == 25);
    CheckCurrent(registry, cache, render, source);
    render.Synchronize(scene, sync);
    Frame(cache, &render, source);
    CheckCurrent(registry, cache, render, source);

    // Randomized against a reference cache rebuilt from scratch every frame (the comparison switch).
    RenderMaterialRegistry referenceRegistry;
    referenceRegistry.Reset(sizeof(Data), &defaults);
    RenderMaterialCache reference(referenceRegistry, *store);
    const char* paths[] = {"a", "b", "c"};
    std::vector<Entity> entities = onB;
    std::mt19937 rng(5);
    for (int frame = 0; frame < 200; ++frame) {
        for (int op = int(rng() % 6); op > 0; --op) {
            const uint32_t kind = rng() % 5;
            if (kind == 0 || entities.empty()) {
                entities.push_back(AddMesh(scene, Vec3(float(rng() % 40), 4, 0), paths[rng() % 3]));
            } else if (kind == 1) {
                const size_t i = rng() % entities.size();
                scene.DestroyEntity(entities[i]);
                entities.erase(entities.begin() + long(i));
            } else if (kind == 2) {
                entities[rng() % entities.size()].GetComponent<MeshRendererComponent>().appliedMaterialPaths = {
                    paths[rng() % 3]};
            } else {
                const char* path = paths[rng() % 3];
                source.assets[path].albedo.y = float(rng() % 7); // reload in place
                cache.InvalidateMaterial(source.Asset(path));
            }
        }
        render.Synchronize(scene, sync);
        Frame(cache, &render, source);
        reference.Invalidate();
        Frame(reference, &render, source);
        for (const RenderObject* object : render.Objects()) {
            const auto& got = cache.Record(render, *object, source);
            const auto& want = reference.Record(render, *object, source);
            CHECK(got.size() == want.size());
            for (size_t i = 0; i < got.size() && i < want.size(); ++i) {
                CHECK(got[i].id == want[i].id && got[i].program == want[i].program);
                CHECK(std::memcmp(registry.Data(got[i].entry), referenceRegistry.Data(want[i].entry), sizeof(Data)) == 0);
            }
        }
        if (g_failures > 20) return;
    }
}

/// Material identity (A4.2): ids that do not depend on addresses, kinds, generations and revisions; records' own
/// materials through the render scene; identity kept apart from content equality; shared entries keyed by id.
void TestMaterialIdentities()
{
    // The store: a reused index is a new identity; revisions are unique and advance on every change.
    MaterialStore store;
    MaterialComponent a, b;
    const MaterialId first = store.Create(MaterialKind::Asset, &a);
    CHECK(first && store.IsValid(first) && store.Kind(first) == MaterialKind::Asset && store.Values(first) == &a);
    const uint64_t r0 = store.Revision(first);
    store.Changed(first, &a);
    CHECK(store.Revision(first) > r0);
    const MaterialId instance = store.Create(MaterialKind::Instance, &b, first);
    CHECK(store.Parent(instance) == first && store.Kind(instance) == MaterialKind::Instance);
    CHECK(store.Revision(instance) > store.Revision(first));
    store.Destroy(first);
    CHECK(!store.IsValid(first) && store.Values(first) == nullptr && store.Revision(first) == 0);
    CHECK(!store.IsValid(store.Parent(instance))); // an instance sees that its parent is gone
    const MaterialId reused = store.Create(MaterialKind::Runtime, &b);
    CHECK(reused.index == first.index && !(reused == first) && !store.IsValid(first));
    store.Destroy(first); // a stale id is ignored, never destroys the material now at its index
    CHECK(store.IsValid(reused) && store.LiveCount() == 2);
    CHECK(!MaterialId{} && !store.IsValid(MaterialId{}));

    // Render scene records: an entity's own material gets an ObjectOverride identity only when a consumer requests
    // it (lazy). Once created, edits keep it (with a new revision); a recreated entity or component does not
    // inherit it, and it goes with the record.
    auto shared = std::make_shared<MaterialStore>();
    const RenderSceneSyncOptions sync{false, nullptr, shared};
    Scene scene("Identity");
    RenderScene render;
    Entity e = AddMesh(scene, {});
    e.AddComponent<MaterialComponent>().albedo = Vec3(0.5f, 0.5f, 0.5f);
    Entity twin = AddMesh(scene, Vec3(1, 0, 0));
    twin.AddComponent<MaterialComponent>().albedo = Vec3(0.5f, 0.5f, 0.5f);
    Entity bare = AddMesh(scene, Vec3(2, 0, 0)); // no MaterialComponent
    render.Synchronize(scene, sync);
    auto record = [](const RenderScene& in, Entity entity) { return in.FindByEntity(static_cast<entt::entity>(entity)); };
    auto idOf = [&](const RenderScene& in, Entity entity) { return record(in, entity)->materialId; };
    auto request = [&](const RenderScene& in, Entity entity) { return in.RequestMaterialId(record(in, entity)->id); };
    CHECK(!idOf(render, e) && !idOf(render, twin) && shared->LiveCount() == 0); // nothing asked yet
    CHECK(!request(render, bare) && shared->LiveCount() == 0);                   // no copy, no identity
    const uint64_t stampBefore = record(render, e)->contentSync;
    const MaterialId own = request(render, e);
    CHECK(own && shared->Kind(own) == MaterialKind::ObjectOverride && idOf(render, e) == own);
    CHECK(record(render, e)->contentSync != stampBefore); // creating the identity is a content change
    const uint64_t stampAfter = record(render, e)->contentSync;
    CHECK(request(render, e) == own && record(render, e)->contentSync == stampAfter); // stable, no further change
    CHECK(shared->Values(own) == record(render, e)->material.get() && shared->LiveCount() == 1);
    CHECK(request(render, twin) && !(request(render, twin) == own)); // equal values, two materials
    CHECK(!render.RequestMaterialId(RenderObjectId{}));             // a stale or empty record id has none
    const uint64_t revision = shared->Revision(own);
    render.Synchronize(scene, sync);
    CHECK(shared->Revision(own) == revision && idOf(render, e) == own); // unchanged frames make no revision
    e.GetComponent<MaterialComponent>().roughness = 0.9f; // an edit, or an undo restoring earlier values
    render.Synchronize(scene, sync);
    CHECK(idOf(render, e) == own && shared->Revision(own) > revision);
    e.RemoveComponent<MaterialComponent>();
    render.Synchronize(scene, sync);
    CHECK(!idOf(render, e) && !shared->IsValid(own) && !request(render, e));
    e.AddComponent<MaterialComponent>();
    render.Synchronize(scene, sync);
    CHECK(!idOf(render, e)); // a new copy starts without an identity
    const MaterialId again = request(render, e);
    CHECK(again && !(again == own));
    const MaterialId twinId = idOf(render, twin);
    scene.DestroyEntity(twin);
    render.Synchronize(scene, sync);
    CHECK(!shared->IsValid(twinId) && shared->LiveCount() == 1);
    // Another store (another renderer): the old store gets its ids back; identities in the new one are requested
    // there, and the record's content stamp changes so nothing resolved with the old id survives.
    auto next = std::make_shared<MaterialStore>();
    const uint64_t stampSwitch = record(render, e)->contentSync;
    render.Synchronize(scene, {false, nullptr, next});
    CHECK(!shared->IsValid(again) && !idOf(render, e) && record(render, e)->contentSync != stampSwitch);
    CHECK(shared->LiveCount() == 0 && next->LiveCount() == 0);
    CHECK(next->IsValid(request(render, e)) && next->LiveCount() == 1);
    // A reset (scene unload) gives the ids back; a render scene keeps its store alive while it holds ids there.
    render.Reset();
    CHECK(next->LiveCount() == 0);
    {
        const std::weak_ptr<MaterialStore> watch = next;
        RenderScene temporary;
        temporary.Synchronize(scene, {false, nullptr, next});
        CHECK(next->LiveCount() == 0 && request(temporary, e) && next->LiveCount() == 1);
        next.reset(); // the renderer is destroyed first
        CHECK(!watch.expired());
    }
    // Without a store, records keep their values without an identity (probe bake extraction, verify mode).
    RenderScene anonymous;
    anonymous.Synchronize(scene);
    CHECK(record(anonymous, e)->material && !idOf(anonymous, e) && !request(anonymous, e));

    // Identity is not content: equal values under different identities, an entity's and an asset's, share one
    // registry entry, so their draws still batch into one instanced draw.
    RenderMaterialRegistry registry;
    const Data defaults;
    registry.Reset(sizeof(Data), &defaults);
    RenderMaterialCache cache(registry, *shared);
    FakeSource source(*shared);
    source.assets["a"].albedo = Vec3(0.3f, 0, 0);
    Scene pair("Pair");
    RenderScene pairRender;
    Entity left = AddMesh(pair, {});
    left.AddComponent<MaterialComponent>().albedo = Vec3(0.3f, 0, 0);
    Entity right = AddMesh(pair, Vec3(2, 0, 0));
    right.AddComponent<MaterialComponent>().albedo = Vec3(0.3f, 0, 0);
    Entity assetUser = AddMesh(pair, Vec3(4, 0, 0), "a");
    Entity assetUser2 = AddMesh(pair, Vec3(6, 0, 0), "a");
    pairRender.Synchronize(pair, sync);
    Frame(cache, &pairRender, source);
    const auto l = SlotOf(cache, pairRender, source, left);
    const auto r = SlotOf(cache, pairRender, source, right);
    const auto u = SlotOf(cache, pairRender, source, assetUser);
    const auto u2 = SlotOf(cache, pairRender, source, assetUser2);
    const auto idOfSlot = [&](Entity entity) {
        return source.ResolveSlot(pairRender, *pairRender.FindByEntity(static_cast<entt::entity>(entity)), 0).id;
    };
    // Own copies nobody asked about have no identity yet; they are drawn by value all the same.
    CHECK(!l.id && !r.id && !idOfSlot(left) && idOfSlot(assetUser) == idOfSlot(assetUser2) &&
          idOfSlot(assetUser) == source.Asset("a"));
    CHECK(l.entry == r.entry && l.entry == u.entry && u.entry == u2.entry && l.entry != RenderMaterialRegistry::kDefault);
    CHECK(registry.LiveCount() == 2);
    CheckCurrent(registry, cache, pairRender, source);
    // Identities created after the slots were resolved: the records rebuild (no stale slot keeps "no id"), the new
    // ids are distinct, and the entry, so the instanced batch, stays the shared one.
    const MaterialId leftId = request(pairRender, left);
    const MaterialId rightId = request(pairRender, right);
    CHECK(leftId && rightId && !(leftId == rightId));
    cache.BeginFrame(&pairRender);
    const auto l2 = SlotOf(cache, pairRender, source, left);
    CHECK(cache.Frame().recordMisses == 1 && l2.id == leftId && l2.entry == l.entry && !l2.program);
    const auto r2 = SlotOf(cache, pairRender, source, right);
    CHECK(r2.id == rightId && r2.entry == l.entry && SlotOf(cache, pairRender, source, assetUser).entry == l.entry);
    // A consumer that attaches a program to the new identity (a shader override) sees it after Invalidate, as the
    // renderer does when an override is set; the record leaves the shared batch only then.
    source.programs.insert(leftId);
    cache.Invalidate();
    const auto l3 = SlotOf(cache, pairRender, source, left);
    CHECK(l3.program && l3.id == leftId && l3.entry != l.entry && SlotOf(cache, pairRender, source, right).entry == l.entry);
    source.programs.erase(leftId);
    cache.Invalidate();
    CHECK(SlotOf(cache, pairRender, source, left).entry == l.entry);
    CheckCurrent(registry, cache, pairRender, source);
    // A shared entry follows its material's revision: an asset reloaded in place (same id) builds anew.
    source.assets["a"].albedo = Vec3(0.8f, 0, 0);
    shared->Changed(source.Asset("a"), &source.assets["a"]);
    bool incomplete = false;
    const uint32_t reloaded = cache.AcquireShared({source.Asset("a"), &source.assets["a"]}, source, incomplete);
    CHECK(reinterpret_cast<const Data*>(registry.Data(reloaded))->albedo[0] == 0.8f && reloaded != l.entry);
    registry.Release(reloaded);
    // Values without an identity (per-draw particle materials) are built, never shared.
    MaterialComponent transient;
    transient.albedo = Vec3(0.3f, 0, 0);
    const uint32_t direct = cache.AcquireShared({MaterialId{}, &transient}, source, incomplete);
    CHECK(direct == l.entry); // deduplicated by value all the same
    registry.Release(direct);
}

/// The renderer's source as A4.4 builds it: assets keep their universal form, a record's own copy is lowered when its
/// slot is rebuilt, and everything compiles through the Standard material compiler.
struct StandardSource : RenderMaterialSource, StandardTextureSlots {
    struct Asset {
        MaterialComponent values;
        UniversalMaterial universal;
        MaterialId id;
    };
    MaterialStore& store;
    std::map<std::string, Asset> assets;
    std::map<MaterialId, CompiledMaterialShader, bool (*)(const MaterialId&, const MaterialId&)> programs{
        [](const MaterialId& a, const MaterialId& b) { return a.index != b.index ? a.index < b.index : a.generation < b.generation; }};
    std::set<std::string> loaded;
    int lowerings = 0, compiles = 0;

    explicit StandardSource(MaterialStore& materials) : store(materials) {}
    Asset& Load(const std::string& path, const MaterialComponent& values)
    {
        Asset& asset = assets[path];
        asset.values = values;
        asset.universal = LowerMaterial(values); // once per file version, as MaterialAssetLibrary does
        if (!store.IsValid(asset.id)) asset.id = store.Create(MaterialKind::Asset, &asset.values);
        else store.Changed(asset.id, &asset.values);
        return asset;
    }
    MaterialRef ResolveSlot(const RenderScene& scene, const RenderObject& object, int slot) override
    {
        if (static_cast<size_t>(slot) < object.materialPaths.size()) {
            const auto found = assets.find(scene.Path(object.materialPaths[slot]));
            if (found != assets.end()) return {found->second.id, &found->second.values, &found->second.universal};
        }
        return {object.materialId, object.material.get()};
    }
    size_t SlotCount(const RenderObject& object) override { return std::max<size_t>(1, object.materialPaths.size()); }
    bool BuildData(const MaterialRef& ref, void* out) override
    {
        ++compiles;
        UniversalMaterial lowered;
        const UniversalMaterial* universal = ref.universal;
        if (!universal && ref.values) {
            ++lowerings;
            lowered = LowerMaterial(*ref.values);
            universal = &lowered;
        }
        const auto program = ref.values ? programs.find(ref.id) : programs.end();
        return CompileStandardMaterial(universal, program != programs.end() ? &program->second : nullptr, *this,
                                       *static_cast<MaterialUBO*>(out));
    }
    bool HasProgram(const MaterialRef& ref) override { return programs.count(ref.id) != 0; }
    uint32_t DefaultSlot() const override { return 0; }
    uint32_t Slot(const std::string& path, TextureUsage) override { return loaded.count(path) ? 1 + static_cast<uint32_t>(std::distance(loaded.begin(), loaded.find(path))) : 0; }
};

const MaterialUBO& Compiled(const RenderMaterialRegistry& registry, uint32_t entry)
{
    return *reinterpret_cast<const MaterialUBO*>(registry.Data(entry));
}

void TestStandardCompilation()
{
    auto store = std::make_shared<MaterialStore>();
    const RenderSceneSyncOptions sync{false, nullptr, store};
    RenderMaterialRegistry registry;
    StandardSource source(*store);
    MaterialUBO defaults;
    CompileStandardMaterial(nullptr, nullptr, source, defaults);
    registry.Reset(sizeof(MaterialUBO), &defaults);
    RenderMaterialCache cache(registry, *store);

    MaterialComponent red;
    red.albedo = Vec3(0.3f, 0, 0);
    source.Load("a", red);
    Scene scene("Standard");
    RenderScene render;
    std::vector<Entity> own;
    for (int i = 0; i < 50; ++i) {
        Entity e = AddMesh(scene, Vec3(float(i), 0, 0));
        e.AddComponent<MaterialComponent>() = red;
        own.push_back(e);
    }
    std::vector<Entity> users;
    for (int i = 0; i < 10; ++i) users.push_back(AddMesh(scene, Vec3(float(i), 5, 0), "a"));
    render.Synchronize(scene, sync);

    auto frame = [&] {
        cache.BeginFrame(&render);
        for (const RenderObject* object : render.Objects()) cache.Record(render, *object, source);
    };
    auto slotOf = [&](Entity e) {
        return cache.Record(render, *render.FindByEntity(static_cast<entt::entity>(e)), source)[0];
    };

    // First frame: each record's own copy is lowered and compiled once; the asset compiles once and is shared by id;
    // equal values from either source share one registry entry.
    frame();
    CHECK(source.lowerings == 50 && source.compiles == 51);
    CHECK(registry.LiveCount() == 2); // the default and one shared entry
    CHECK(slotOf(own[0]).entry == slotOf(users[0]).entry && Compiled(registry, slotOf(own[0]).entry).albedo.x == 0.3f);
    CHECK(store->LiveCount() == 1); // no record identity was created to compile them

    // Unchanged frames: nothing is lowered or compiled again, and the registry logs no change.
    uint64_t cursor = registry.ChangeCursor();
    for (int i = 0; i < 3; ++i) frame();
    CHECK(source.lowerings == 50 && source.compiles == 51 && cache.Frame().recordMisses == 0);
    const uint32_t* changed = nullptr;
    size_t changes = 0;
    CHECK(registry.ChangedSince(cursor, changed, changes) && changes == 0);

    // A property change on one entity: that record is lowered and compiled again, alone.
    own[3].GetComponent<MaterialComponent>().roughness = 0.9f;
    render.Synchronize(scene, sync);
    frame();
    CHECK(source.lowerings == 51 && source.compiles == 52);
    CHECK(slotOf(own[3]).entry != slotOf(own[4]).entry && Compiled(registry, slotOf(own[3]).entry).roughness == 0.9f);

    // Asset hot reload (same identity, new revision): compiled once from its new universal form, never lowered here.
    MaterialComponent blue = red;
    blue.albedo = Vec3(0, 0, 0.7f);
    source.Load("a", blue);
    cache.Invalidate(); // as the renderer does when the library reports a reload
    frame();
    // Invalidate rebuilds every record: own copies are lowered and compiled again (as they were packed again before
    // A4.4); the asset compiles once and its users share it by id.
    CHECK(source.lowerings == 51 + 50 && source.compiles == 52 + 50 + 1 && cache.Frame().sharedMisses == 1);
    CHECK(Compiled(registry, slotOf(users[0]).entry).albedo.z == 0.7f && slotOf(users[0]).entry != slotOf(own[0]).entry);

    // A compiled graph program on the asset (a shader change invalidates the cache, as the renderer does): its
    // texture slots are compiled in and the slot reports the program.
    source.loaded.insert("textures/g.png");
    source.programs[source.assets["a"].id].textures = {{"textures/g.png", true}};
    cache.Invalidate();
    frame();
    CHECK(slotOf(users[0]).program && Compiled(registry, slotOf(users[0]).entry).graphTextureSlots[0] == 1);
    CHECK(!slotOf(own[0]).program);

    // A texture that has not loaded: compiled without it, marked incomplete, compiled again after Retry once loaded.
    MaterialComponent textured = blue;
    textured.useAlbedoTexture = true;
    textured.albedoTexturePath = "textures/late.png";
    source.Load("a", textured);
    cache.Invalidate();
    frame();
    CHECK(Compiled(registry, slotOf(users[0]).entry).useAlbedoTexture == 0);
    const int before = source.compiles;
    frame();
    CHECK(source.compiles == before); // not retried every frame
    source.loaded.insert("textures/late.png");
    cache.Retry();
    frame();
    CHECK(source.compiles == before + 1 && Compiled(registry, slotOf(users[0]).entry).useAlbedoTexture == 1);

    // Every slot holds what its material compiles to now.
    for (const RenderObject* object : render.Objects()) {
        const auto& slot = cache.Record(render, *object, source)[0];
        const MaterialRef ref = source.ResolveSlot(render, *object, 0);
        MaterialUBO expected;
        StandardSource probe(*store);
        probe.loaded = source.loaded;
        probe.assets = source.assets;
        probe.programs = source.programs;
        probe.BuildData(ref, &expected);
        CHECK(std::memcmp(&Compiled(registry, slot.entry), &expected, sizeof(MaterialUBO)) == 0);
    }

    // Entries of shared materials nothing uses can be given back; used ones stay, and an unused one is built again.
    const uint32_t used = slotOf(users[0]).entry;
    cache.ReleaseUnused();
    CHECK(slotOf(users[0]).entry == used && registry.IsLive(used));

    // Scene switch: every record's entry is released. The asset's shared entry stays for reuse (the bounded
    // retention of shared entries, I1), so the default and that one remain.
    Scene other("Other");
    RenderScene otherRender;
    otherRender.Synchronize(other, sync);
    cache.BeginFrame(&otherRender);
    CHECK(registry.LiveCount() == 2);
    cache.ReleaseUnused();
    CHECK(registry.LiveCount() == 1);
    cache.ReleaseUnused(); // nothing left to give back
    CHECK(registry.LiveCount() == 1);
    cache.BeginFrame(&render);
    CHECK(slotOf(users[0]).entry != RenderMaterialRegistry::kDefault &&
          Compiled(registry, slotOf(users[0]).entry).albedo.z == 0.7f);
}

void Bench()
{
    std::cout << "records, cold ms (build every record), warm ms (cached), entries, churn ms (the same 1% of records get a new "
                 "unique material each frame), created/frame, freed/frame, capacity after 50 churn frames\n";
    for (int count : {1000, 10000, 25000, 50000}) {
        RenderMaterialRegistry registry;
        const Data defaults;
        registry.Reset(sizeof(Data), &defaults);
        auto store = std::make_shared<MaterialStore>();
        const RenderSceneSyncOptions sync{false, nullptr, store};
        RenderMaterialCache cache(registry, *store);
        FakeSource source(*store);
        Scene scene("Bench");
        RenderScene render;
        std::vector<Entity> entities;
        for (int i = 0; i < count; ++i) {
            entities.push_back(AddMesh(scene, Vec3(float(i), 0, 0)));
            entities.back().AddComponent<MaterialComponent>().albedo = Vec3(float(i % 100), 0, 0);
        }
        render.Synchronize(scene, sync);
        auto time = [&] {
            const auto start = std::chrono::steady_clock::now();
            Frame(cache, &render, source);
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        };
        const double cold = time();
        double warm = 0.0;
        for (int rep = 0; rep < 20; ++rep) warm += time();
        // Frequent property changes: each frame 1% of the records get a value no other record has.
        const int changes = std::max(1, count / 100);
        const auto before = registry.GetStats();
        double churn = 0.0;
        for (int frame = 0; frame < 50; ++frame) {
            for (int k = 0; k < changes; ++k) {
                Entity& e = entities[k]; // the same 1% every frame, as an animated property would
                e.GetComponent<MaterialComponent>().albedo = Vec3(1000.0f + float(frame), float(k), 0);
            }
            render.Synchronize(scene, sync);
            churn += time();
        }
        const auto after = registry.GetStats();
        std::cout << count << ", " << cold << ", " << warm / 20.0 << ", " << registry.LiveCount() << ", "
                  << churn / 50.0 << ", " << double(after.created - before.created) / 50.0 << ", "
                  << double(after.freed - before.freed) / 50.0 << ", " << registry.Capacity() << "\n";
    }
}

} // namespace

int main()
{
    TestRegistryIdentity();
    TestChangeLog();
    TestRecordCaches();
    TestRandomized();
    TestParameterBlocks();
    TestEntryBlocks();
    TestSelectiveInvalidation();
    TestMaterialIdentities();
    TestStandardCompilation();
    if (const char* bench = std::getenv("HEPHAESTUS_MATERIAL_BENCH"); bench && std::string(bench) == "1") Bench();
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "RenderMaterialRegistry tests passed\n";
    return 0;
}
