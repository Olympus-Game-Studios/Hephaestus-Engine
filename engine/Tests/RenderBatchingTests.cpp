// Automatic instancing: batch compatibility, grouping order and stream layout, instancing off as the reference,
// and instance rows tracking render scene records through edits, deletes, slot reuse and
// scene switches. Randomized scene edit sequences compare batched output with the one-draw-per-instance reference.
// No GPU needed.
//
// HEPHAESTUS_BATCHING_BENCH=1 prints batch build times for 1k-50k items.
#include "Render/RenderBatching.h"
#include "Scene/SceneSync.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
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

DrawBatchKey Key(uint64_t mesh, uint32_t material, uint64_t pipeline = 1)
{
    DrawBatchKey key;
    key.pipeline = pipeline;
    key.material = material;
    key.vertexBuffer = 100 + mesh;
    key.indexBuffer = 200 + mesh;
    key.indexCount = 36;
    return key;
}

/// Every draw's instances in issue order: (key, row) per instance.
std::vector<std::pair<DrawBatchKey, uint32_t>> Expand(const std::vector<DrawBatch>& batches,
                                                     const std::vector<uint32_t>& stream)
{
    std::vector<std::pair<DrawBatchKey, uint32_t>> out;
    for (const DrawBatch& batch : batches) {
        for (uint32_t i = 0; i < batch.instanceCount; ++i) out.emplace_back(batch.key, stream[batch.firstInstance + i]);
    }
    return out;
}

/// The keys DrawBatcher orders by: materials and buffers replaced by their first use among items.
struct SortKeys {
    std::map<uint32_t, uint32_t> materials;
    std::map<uint64_t, uint32_t> buffers; // one rank space for vertex and index buffers, as in DrawBatcher
    explicit SortKeys(const std::vector<DrawItem>& items)
    {
        for (const DrawItem& item : items) {
            materials.emplace(item.key.material, static_cast<uint32_t>(materials.size()));
            buffers.emplace(item.key.vertexBuffer, static_cast<uint32_t>(buffers.size()));
            buffers.emplace(item.key.indexBuffer, static_cast<uint32_t>(buffers.size()));
        }
    }
    DrawBatchKey operator()(DrawBatchKey key) const
    {
        key.material = materials.at(key.material);
        key.vertexBuffer = buffers.at(key.vertexBuffer);
        key.indexBuffer = buffers.at(key.indexBuffer);
        return key;
    }
};

/// The reference: items drawn one by one, stably ordered by their sort keys.
std::vector<std::pair<DrawBatchKey, uint32_t>> Reference(std::vector<DrawItem> items)
{
    const SortKeys sortKey(items);
    std::stable_sort(items.begin(), items.end(),
                     [&](const DrawItem& a, const DrawItem& b) { return sortKey(a.key) < sortKey(b.key); });
    std::vector<std::pair<DrawBatchKey, uint32_t>> out;
    for (const DrawItem& item : items) out.emplace_back(item.key, item.row);
    return out;
}

// Keys that differ only in material (or only in layer) must spread over the low bits hash tables index with;
// an earlier hash left them in one bucket and made batch building quadratic in the material count.
void TestKeyHashSpread()
{
    std::set<size_t> materialBuckets, layerBuckets;
    for (uint32_t i = 0; i < 1024; ++i) {
        materialBuckets.insert(DrawBatchKeyHash{}(Key(0, i)) & 1023);
        DrawBatchKey key = Key(0, 1);
        key.layer = i;
        layerBuckets.insert(DrawBatchKeyHash{}(key) & 1023);
    }
    CHECK(materialBuckets.size() > 500);
    CHECK(layerBuckets.size() > 500);
}

void TestCompatibility()
{
    DrawBatcher batcher;
    std::vector<uint32_t> stream;
    std::vector<DrawBatch> batches;

    // Identical keys merge, whatever the row order.
    std::vector<DrawItem> items;
    for (uint32_t row = 0; row < 100; ++row) items.push_back({Key(1, 1), 99 - row});
    DrawBatchStats stats = batcher.Build(items, true, stream, batches);
    CHECK(batches.size() == 1 && batches[0].instanceCount == 100 && stats.largestBatch == 100);
    CHECK(stats.instancedBatches == 1 && stream.size() == 100 && stream.front() == 99 && stream.back() == 0);

    // Any differing field splits: never grouped on mesh alone.
    const DrawBatchKey base = Key(1, 1);
    std::vector<DrawBatchKey> variants(9, base);
    variants[1].material = 2;            // material
    variants[2].pipeline = 2;            // shader, blend, culling, vertex layout or render pass
    variants[3].vertexBuffer = 999;      // another mesh sharing the index buffer
    variants[4].indexBuffer = 999;
    variants[5].indexOffset = 36;        // another submesh of the same mesh
    variants[6].indexCount = 12;
    variants[7].layer = 2;               // view-model depth slice
    variants[8].resourceSet = 7;         // a bone palette
    items.clear();
    for (const DrawBatchKey& key : variants) {
        items.push_back({key, 0});
        items.push_back({key, 1});
    }
    stream.clear();
    batches.clear();
    stats = batcher.Build(items, true, stream, batches);
    CHECK(batches.size() == variants.size());
    for (const DrawBatch& batch : batches) CHECK(batch.instanceCount == 2);

    // Different bone palettes never share a draw; the same palette may.
    items = {{Key(5, 1), 0}, {Key(5, 1), 1}};
    items[0].key.resourceSet = 11;
    items[1].key.resourceSet = 12;
    stream.clear();
    batches.clear();
    batcher.Build(items, true, stream, batches);
    CHECK(batches.size() == 2);
    items[1].key.resourceSet = 11;
    stream.clear();
    batches.clear();
    batcher.Build(items, true, stream, batches);
    CHECK(batches.size() == 1);

    // Appends to existing stream and batches (later passes share them).
    stream.assign(5, 77);
    batches.assign(1, DrawBatch{});
    batcher.Build({{Key(1, 1), 3}, {Key(1, 1), 4}}, true, stream, batches);
    CHECK(stream.size() == 7 && stream[5] == 3 && stream[6] == 4);
    CHECK(batches.size() == 2 && batches[1].firstInstance == 5 && batches[1].instanceCount == 2);

    // Empty input adds nothing.
    stream.clear();
    batches.clear();
    stats = batcher.Build({}, true, stream, batches);
    CHECK(stream.empty() && batches.empty() && stats.batches == 0);
}

void TestOffMatchesOnAndReference()
{
    std::mt19937 rng(1234);
    DrawBatcher batcher;
    for (int round = 0; round < 200; ++round) {
        std::vector<DrawItem> items;
        const int count = std::uniform_int_distribution<int>(0, 400)(rng);
        const int meshes = std::uniform_int_distribution<int>(1, 8)(rng);
        const int materials = std::uniform_int_distribution<int>(1, 6)(rng);
        for (int i = 0; i < count; ++i) {
            DrawBatchKey key = Key(rng() % meshes, rng() % materials, 1 + rng() % 3);
            key.layer = rng() % 7 == 0 ? 2 : 0;
            key.indexOffset = (rng() % 2) * 36;
            items.push_back({key, static_cast<uint32_t>(rng() % 1000)});
        }
        std::vector<uint32_t> onStream, offStream;
        std::vector<DrawBatch> on, off;
        const DrawBatchStats onStats = batcher.Build(items, true, onStream, on);
        const DrawBatchStats offStats = batcher.Build(items, false, offStream, off);
        CHECK(onStream == offStream);
        CHECK(off.size() == items.size() && offStats.batches == items.size());
        for (const DrawBatch& batch : off) CHECK(batch.instanceCount == 1);
        const auto expanded = Expand(on, onStream);
        CHECK(expanded == Expand(off, offStream));
        CHECK(expanded == Reference(items));
        // Batches cover the stream contiguously, with distinct keys.
        uint32_t next = 0;
        for (size_t b = 0; b < on.size(); ++b) {
            CHECK(on[b].firstInstance == next);
            next += on[b].instanceCount;
            if (b > 0) CHECK(SortKeys(items)(on[b - 1].key) < SortKeys(items)(on[b].key));
        }
        CHECK(next == onStream.size() && onStats.items == items.size());
    }
}

Entity AddMesh(Scene& scene, const Vec3& position, size_t handle)
{
    Entity entity = scene.CreateEntity("M");
    entity.GetComponent<TransformComponent>().position = position;
    auto& mesh = entity.AddComponent<MeshRendererComponent>();
    mesh.meshHandle = handle;
    mesh.meshAssetPath = "test://mesh";
    return entity;
}

/// Rows the renderer would write this frame, applying them to a CPU copy of the buffer.
size_t SyncRows(const RenderScene& render, InstanceRowTracker& tracker, std::vector<RenderInstanceRow>& rows)
{
    size_t written = 0;
    rows.resize(std::max(rows.size(), render.SlotCount()));
    for (const RenderObject* object : render.Objects()) {
        if (!tracker.NeedsWrite(*object)) continue;
        rows[object->id.index] = MakeInstanceRow(object->model, object->entityId);
        tracker.MarkWritten(*object);
        ++written;
    }
    return written;
}

bool RowMatches(const RenderInstanceRow& row, const RenderObject& object)
{
    return std::equal(std::begin(row.model), std::end(row.model), object.model.m) && row.entityId == object.entityId;
}

// Registry entry numbers and buffer handles follow allocation history; renumbering them must not reorder draws.
void TestOrderIndependentOfNumbering()
{
    std::vector<DrawItem> items;
    for (uint32_t row = 0; row < 300; ++row) items.push_back({Key(row % 7, 10 + (row * 13) % 11), row});
    std::vector<DrawItem> renumbered = items;
    for (DrawItem& item : renumbered) {
        item.key.material = 1000 - item.key.material;
        item.key.vertexBuffer = 5000 - item.key.vertexBuffer;
        item.key.indexBuffer = 9000 - item.key.indexBuffer;
    }
    DrawBatcher batcher;
    std::vector<uint32_t> a, b;
    std::vector<DrawBatch> batchesA, batchesB;
    batcher.Build(items, true, a, batchesA);
    batcher.Build(renumbered, true, b, batchesB);
    CHECK(a == b && batchesA.size() == batchesB.size());
    for (size_t i = 0; i < batchesA.size() && i < batchesB.size(); ++i) {
        CHECK(batchesA[i].firstInstance == batchesB[i].firstInstance &&
              batchesA[i].instanceCount == batchesB[i].instanceCount &&
              batchesA[i].key.material == 1000 - batchesB[i].key.material);
    }
    // A frame's shared order: materials first used by an earlier list keep their rank in later lists.
    DrawMaterialOrder order;
    order.Reset();
    std::vector<uint32_t> stream;
    std::vector<DrawBatch> first, second;
    batcher.Build({{Key(1, 9), 0}, {Key(1, 4), 1}}, true, stream, first, &order);
    batcher.Build({{Key(1, 2), 2}, {Key(1, 4), 3}, {Key(1, 9), 4}}, true, stream, second, &order);
    CHECK(second.size() == 3 && second[0].key.material == 9 && second[1].key.material == 4 &&
          second[2].key.material == 2);
    order.Reset();
    CHECK(order.Rank(2) == 0 && order.Rank(9) == 1);
}

void TestRowTracking()
{
    Scene scene("Rows");
    SceneSync render;
    std::vector<Entity> entities;
    for (int i = 0; i < 50; ++i) entities.push_back(AddMesh(scene, Vec3(float(i), 0, 0), 0));
    render.Synchronize(scene);

    // One tracker per frame in flight: each copy catches up on its own.
    InstanceRowTracker copies[2];
    std::vector<RenderInstanceRow> rows[2];
    CHECK(SyncRows(render, copies[0], rows[0]) == 50);
    CHECK(SyncRows(render, copies[0], rows[0]) == 0); // unchanged data is never uploaded again

    // A move: only that record, in both copies (the second also catches up on everything it never wrote).
    entities[7].GetComponent<TransformComponent>().position = Vec3(0, 10, 0);
    render.Synchronize(scene);
    CHECK(SyncRows(render, copies[0], rows[0]) == 1);
    CHECK(SyncRows(render, copies[1], rows[1]) == 50);
    render.Synchronize(scene); // nothing changed
    CHECK(SyncRows(render, copies[0], rows[0]) == 0 && SyncRows(render, copies[1], rows[1]) == 0);

    // A material change rewrites the row too (content changed), harmless and rare.
    entities[3].AddComponent<MaterialComponent>().albedo = Vec3(1, 0, 0);
    render.Synchronize(scene);
    CHECK(SyncRows(render, copies[0], rows[0]) == 1);

    // Delete then create: the slot is reused by a new record, whose row must be written before any draw reads it.
    const RenderObject* doomed = render.FindByEntity(static_cast<entt::entity>(entities[10]));
    const uint32_t doomedSlot = doomed->id.index;
    scene.DestroyEntity(entities[10]);
    render.Synchronize(scene);
    Entity replacement = AddMesh(scene, Vec3(500, 0, 0), 0);
    render.Synchronize(scene);
    const RenderObject* fresh = render.FindByEntity(static_cast<entt::entity>(replacement));
    CHECK(fresh && fresh->id.index == doomedSlot);
    CHECK(fresh && copies[0].NeedsWrite(*fresh));
    SyncRows(render, copies[0], rows[0]);
    for (const RenderObject* object : render.Objects()) CHECK(RowMatches(rows[0][object->id.index], *object));

    // Rows reused for transient data are rewritten when a record needs them again.
    copies[0].Invalidate(0, 5);
    CHECK(SyncRows(render, copies[0], rows[0]) == 5);

    // Scene switch: every record is new, even in reused slots.
    Scene other("Other");
    for (int i = 0; i < 5; ++i) AddMesh(other, Vec3(float(i), 1, 0), 0);
    render.Synchronize(other);
    CHECK(SyncRows(render, copies[0], rows[0]) == 5);
    for (const RenderObject* object : render.Objects()) CHECK(RowMatches(rows[0][object->id.index], *object));
    render.Reset();
    render.Synchronize(scene);
    CHECK(SyncRows(render, copies[0], rows[0]) == render.Objects().size());
}

/// The renderer's main-pass collection in miniature: key from the record's mesh and material.
std::vector<DrawItem> Collect(const RenderScene& render, const std::vector<bool>& hidden)
{
    std::vector<DrawItem> items;
    for (const RenderObject* object : render.Objects()) {
        if (object->id.index < hidden.size() && hidden[object->id.index]) continue;
        const uint32_t material = object->material ? 1 + static_cast<uint32_t>(object->material->albedo.x * 4.0f) : 0;
        items.push_back({Key(object->meshHandle, material), object->id.index});
    }
    return items;
}

/// Randomized edit sequences: create, destroy, duplicate, move, material and mesh changes, visibility. After
/// every frame the batched draws must equal the one-draw-per-instance reference, every drawn record must appear
/// exactly once with its current key, and every row a draw reads must hold its record's current data.
void TestRandomizedScenes()
{
    std::mt19937 rng(99);
    Scene scene("Random");
    SceneSync render;
    std::vector<Entity> live;
    InstanceRowTracker tracker;
    std::vector<RenderInstanceRow> rows;
    DrawBatcher batcher;
    for (int frame = 0; frame < 300; ++frame) {
        const int edits = std::uniform_int_distribution<int>(0, 12)(rng);
        for (int e = 0; e < edits; ++e) {
            const int op = static_cast<int>(rng() % 6);
            if (op == 0 || live.size() < 4) {
                live.push_back(AddMesh(scene, Vec3(float(rng() % 100), 0, 0), rng() % 4));
            } else if (op == 1) {
                const size_t victim = rng() % live.size();
                scene.DestroyEntity(live[victim]);
                live.erase(live.begin() + static_cast<long>(victim));
            } else if (op == 2) {
                Entity source = live[rng() % live.size()];
                Entity copy = AddMesh(scene, source.GetComponent<TransformComponent>().position,
                                      source.GetComponent<MeshRendererComponent>().meshHandle);
                live.push_back(copy);
            } else if (op == 3) {
                live[rng() % live.size()].GetComponent<TransformComponent>().position = Vec3(float(rng() % 100), 1, 2);
            } else if (op == 4) {
                Entity target = live[rng() % live.size()];
                if (!target.HasComponent<MaterialComponent>()) target.AddComponent<MaterialComponent>();
                target.GetComponent<MaterialComponent>().albedo = Vec3(float(rng() % 4) * 0.25f, 0, 0);
            } else {
                live[rng() % live.size()].GetComponent<MeshRendererComponent>().meshHandle = rng() % 4;
            }
        }
        render.Synchronize(scene);
        std::vector<bool> hidden(render.SlotCount());
        for (size_t i = 0; i < hidden.size(); ++i) hidden[i] = rng() % 5 == 0; // culled this frame

        SyncRows(render, tracker, rows);
        const std::vector<DrawItem> items = Collect(render, hidden);
        std::vector<uint32_t> stream, offStream;
        std::vector<DrawBatch> on, off;
        batcher.Build(items, true, stream, on);
        batcher.Build(items, false, offStream, off);
        const auto expanded = Expand(on, stream);
        CHECK(expanded == Expand(off, offStream));
        CHECK(expanded == Reference(items));

        std::map<uint32_t, int> seen;
        for (const auto& [key, row] : expanded) {
            ++seen[row];
            const RenderObject* object = nullptr;
            for (const RenderObject* candidate : render.Objects()) {
                if (candidate->id.index == row) object = candidate;
            }
            CHECK(object != nullptr); // never a destroyed record
            if (!object) continue;
            CHECK(!hidden[row]);
            CHECK(key.vertexBuffer == 100 + object->meshHandle);
            CHECK(RowMatches(rows[row], *object));
        }
        for (const RenderObject* object : render.Objects()) {
            CHECK(seen[object->id.index] == (hidden[object->id.index] ? 0 : 1));
        }
        if (g_failures > 20) return;
    }
}

/// Few and many pipelines over several layers, shared and unique materials: the order never depends on how it is found.
void TestManyPipelines()
{
    std::mt19937 rng(7);
    DrawBatcher batcher;
    for (int pipelines : {1, 2, 3, 8, 9, 40}) {
        for (int layers : {1, 3}) {
            std::vector<DrawItem> items;
            for (int i = 0; i < 600; ++i) {
                DrawItem item{Key(i % 3 ? i : i % 50, 1 + i % 5), static_cast<uint32_t>(i)};
                item.key.pipeline = 1000 + rng() % pipelines;
                item.key.layer = rng() % layers;
                items.push_back(item);
            }
            std::vector<uint32_t> stream;
            std::vector<DrawBatch> batches;
            batcher.Build(items, true, stream, batches);
            CHECK(Expand(batches, stream) == Reference(items));
        }
    }
}

void Bench()
{
    std::cout << "items, distinct keys, build ms (instanced), build ms (off)\n";
    DrawBatcher batcher;
    for (int count : {1000, 5000, 10000, 25000, 50000}) {
        for (int distinct : {1, 50, count}) {
            std::vector<DrawItem> items;
            for (int i = 0; i < count; ++i) items.push_back({Key(i % distinct, 1), static_cast<uint32_t>(i)});
            std::vector<uint32_t> stream;
            std::vector<DrawBatch> batches;
            double ms[2] = {};
            for (int mode = 0; mode < 2; ++mode) {
                for (int rep = 0; rep < 20; ++rep) {
                    stream.clear();
                    batches.clear();
                    const auto start = std::chrono::steady_clock::now();
                    batcher.Build(items, mode == 0, stream, batches);
                    ms[mode] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                }
                ms[mode] /= 20.0;
            }
            std::cout << count << ", " << distinct << ", " << ms[0] << ", " << ms[1] << "\n";
        }
    }
}

} // namespace

int main()
{
    TestKeyHashSpread();
    TestOrderIndependentOfNumbering();
    TestCompatibility();
    TestOffMatchesOnAndReference();
    TestManyPipelines();
    TestRowTracking();
    TestRandomizedScenes();
    if (const char* bench = std::getenv("HEPHAESTUS_BATCHING_BENCH"); bench && std::string(bench) == "1") Bench();
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "RenderBatching tests passed\n";
    return 0;
}
