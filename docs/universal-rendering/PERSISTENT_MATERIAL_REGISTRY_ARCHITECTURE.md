# Persistent Material Registry Architecture (I1)

I1 replaces S3's per-frame material table with two persistent structures in `engine/Render/RenderMaterialRegistry.h`:

- `RenderMaterialRegistry` holds GPU material data, deduplicated by value, under stable IDs.
- `RenderMaterialCache` holds resolved materials per render scene record.

The renderer keeps one GPU copy of the registry per swapchain image and uploads only the entries that changed. Neither structure is a new authoritative scene representation. They are caches over the Shared Render Scene (`RenderScene`) and the material assets, and every entry can be rebuilt from those.

Measurements and validation: [RENDERING_I1_REPORT.md](RENDERING_I1_REPORT.md). Context: [RENDER_INSTANCING_ARCHITECTURE.md](RENDER_INSTANCING_ARCHITECTURE.md) (S3, binding 1 and batch keys) and [SHADOW_VISIBILITY_ARCHITECTURE.md](SHADOW_VISIBILITY_ARCHITECTURE.md) (S4).

## What changed from S3

| S3 (per frame) | I1 (persistent) |
|---|---|
| Every frame resolved every visible object's material in every pass, built its `MaterialUBO` and hashed it into a fresh `RenderMaterialTable` | A record's materials are resolved once and reused until the record or a material source changes |
| Table entries lived for one frame | Registry entries live while referenced; IDs are stable in that time |
| The whole table was uploaded to the image's buffer every frame | Each image's buffer receives only the entries changed since that image last synchronized |
| Masked shadow push constants came from the `MaterialComponent` | They come from the registry entry's data (the same values) |

The S3 guarantees stay: binding 1 is still a dynamic uniform buffer of `MaterialUBO` with no fixed slot limit, compiled material shaders (`.hemshader` interface v1) are unchanged, and a buffer that cannot grow is reported through `materialOverflow` rather than drawn in grey without notice.

## Registry

```
Acquire(data)  ── hash (64-bit) ─▶ live entry with equal bytes? ── yes ─▶ refcount + 1, same id
                                        │ no
                                        ▼
                           reuse last freed id, or append ─▶ copy data, refcount 1, log id
Release(id)    ── refcount − 1 ─▶ 0 ─▶ free id (default entry 0 never freed)
```

- **Identity.** An ID names one entry's data for as long as one reference is held. Holders keep their reference for as long as they use the ID, so a cached ID never silently points at other data.
- **Deduplication.** Equal `MaterialUBO` bytes share one entry: hash plus `memcmp`. This keeps S3's batching in scenes where every entity carries its own `Material` copy.
- **Capacity.** IDs are dense. `Capacity()` grows only to the largest number of entries alive at once, and freed IDs are reused last-freed first. There is no fixed limit; the GPU buffer doubles as needed, bounded by the 32-bit dynamic offset.
- **Change log.** Each new or reused ID is appended to a log. `ChangedSince(cursor)` returns the IDs changed since a cursor, or false if the log has been trimmed past it. `TrimChanges(cursor)` drops what every copy has applied.
- **Default.** Entry 0 is the default material, rebuilt by `Reset` when the renderer starts or destroys its resources.

The registry is renderer-independent and GPU-free; `RenderMaterialRegistryTests` exercises it without a device.

## Record cache

`RenderMaterialCache::Record(scene, object, source)` returns the record's slots: `{material, entry, program}` per material slot. The renderer reads them in every pass:

- main pass and transparency
- shadow collection, including masked casters
- probe GI trace instances
- texture warm-up

A record's cache is rebuilt only when one of its keys differs:

| Key | Changes when |
|---|---|
| `generation` | The record slot is reused by another entity |
| `contentSync` (new on `RenderObject`) | Flags, mesh parts, material paths or the record's own material copy changed in `RenderScene::Sync`. Not transform, pose or bounds |
| epoch | A genuinely global material source changed (see below) |
| stale shared entry (A4.7) | `InvalidateMaterial` marked a shared entry the record uses; only records listed as its dependents rebuild |
| record invalidated (A4.7) | `InvalidateRecord` marked that record (an editor shader override changed) |
| retry | Data was incomplete (a texture not loaded yet) and the 500 ms retry interval passed |
| slot count | A pass asks for a slot beyond those resolved |

The rebuild acquires the new entries before releasing the old ones, so entries that stay the same keep their IDs and are never freed and recreated.

**Shared materials.** Materials the renderer owns, material assets and built-ins, are built once per epoch and shared by material identity (`AcquireShared`, keyed by `MaterialId` since A4.2; an entry is also rebuilt when that material's revision changes). Materials with equal values but different identities still share one registry entry, because the registry deduplicates by value. A scene of 25,000 objects using eight asset materials builds eight `MaterialUBO`s, not 25,000. A record's own `MaterialComponent` copy is built with the record, by value; it needs no identity, so records get one only when a consumer requests it (A4.2 closeout). Creating it re-stamps the record's `contentSync`, so a slot resolved before records the identity at its next rebuild.

**Destroyed records** release their entries at the next `BeginFrame`, which detects destruction through `RenderScene` statistics. A scene switch (a different `RenderScene`) releases every record.

**Visibility is never cached.** Each frame still queries the spatial index (S2) for the camera and each shadow view (S4). The cache only answers "what does this record draw with", not "is it drawn".

## Invalidation

Every path that can change what a material resolves to either changes the record's keys or advances the epoch:

| Change | Mechanism |
|---|---|
| Runtime property change on an entity's `Material` | Record copy differs → `contentSync` |
| Material or shader override assigned to an entity (`appliedMaterialPaths`, `Material` added or removed) | `contentSync` |
| Mesh changed, record created or destroyed | `contentSync` / generation / `BeginFrame` sweep |
| Material asset saved or edited (hot reload in place) | `loadMaterialFromPath` reloads the cache entry → `InvalidateMaterial(id)`: only records using that material rebuild (A4.7; before, `Invalidate()`) |
| Material path resolving to another file (asset created, moved or deleted) | `resolveMaterialFromPath` sees a different result than its last check → `Invalidate()` |
| Model default materials changed (reimport) | `m_meshDefaultMaterials` check → `Invalidate()` |
| Material graph compiled or removed (`SetMaterialShaderOverride`) | The override's binding version changes; the next frame calls `InvalidateRecord` for that entity's record only (A4.7; before, `Invalidate()`) |
| Project root changed | `Invalidate()` |
| Texture finished loading after a failed attempt | Incomplete data → rebuilt after `Retry()` (500 ms) |
| Renderer resources destroyed (device loss, shutdown) | `resetMaterialRegistry()`: cache cleared, registry reset, every GPU copy marked for full rewrite |

Path and model-default checks are swept once per 500 ms in `beginMaterialFrame`, not per object, which keeps hot reload responsive without per-object file lookups.

**Dependents (A4.7).** Each shared entry keeps the indices of the records that acquired it. The list is compacted (stale indices removed, duplicates dropped with a visit stamp) when it grows past twice its last compacted size plus 64, so churn stays bounded. `InvalidateMaterial` marks the material's shared entries stale and visits only their dependents. `RenderMaterialCache::Totals` counts global, material and record invalidations; `renderer.profile` reports them as `materials.changes`. Randomized tests compare the cache against one rebuilt from scratch every frame. Parameter blocks and programs are described in [MATERIAL_PARAMETER_ARCHITECTURE.md](MATERIAL_PARAMETER_ARCHITECTURE.md).

`renderer.set_material_cache false` (or `HEPHAESTUS_MATERIAL_CACHE=0`) advances the epoch every frame, so every record resolves again each frame. That is the comparison switch the roadmap required; captures with it on and off are identical.

## GPU copies

Each swapchain image's `InstanceBuffers` records `materialCursor` and `materialsWritten`. In `uploadDrawLists`, which runs after the image's previous use has been waited on:

1. If the registry's capacity exceeds the buffer, the buffer grows (create first, then destroy) and the copy is marked unwritten.
2. If the copy has been written and the log still reaches its cursor, only `ChangedSince(cursor)` entries are copied. Otherwise every live entry is.
3. The cursor advances; the log is trimmed to the oldest cursor among written copies.
4. Only the written ID range is flushed.

An unchanged frame therefore writes 0 material bytes. A new entry is written to each copy once, when that copy's image next renders. Entries freed while an older frame may still read them are safe: a freed ID can be reused only by a later frame's data, and that data reaches a copy only when its image is rendered again, after its previous frame completed.

**Transient materials** (particles) are acquired each frame and released after the next frame's entries are acquired, so a steady emitter reuses its entries.

## Draw order

Batches used to sort by material entry number, which in S3 was first use in the frame. Registry IDs follow allocation and edit history instead, so sorting by them reordered opaque draws: same image, more overdraw (Bench_Lighting main pass +15% GPU before the fix). `DrawMaterialOrder` ranks materials by first use across the frame's lists, in the order S3 numbered them: the default first, then the main pass, translucent draws, shadows. `DrawBatcher` sorts by that rank, and by first use of vertex and index buffers instead of their Vulkan handle values. Handle order made Bench_Geometry's draw order, and its GPU time, differ from run to run in S4 as well. Pipelines keep their handle order: they are created in a fixed order at startup.

## Draw-item caching: what is cached and what is not

| Persistent (cached) | View-dependent (per frame, never cached) |
|---|---|
| Resolved material per slot, registry entry and shader-program flag (`RenderMaterialCache`) | Camera and shadow-view visibility (S2 index, S4 queries) |
| Instance rows (S3 `InstanceRowTracker`) | Draw items, batch grouping and stream order |
| Registry data on the GPU (per copy) | Translucent sort order |

Draw items themselves are still rebuilt each frame from cached materials and the visibility result. I1 measured caching them per record (see the report): after the registry, item construction is no longer the main cost, and a cached item list would duplicate `RenderScene` state that already has a change signal (`contentSync`). It is left as a follow-up.

## Memory

- Registry: per entry, 208 bytes of data plus about 50 bytes of index (refcount, hash, lookup node). The per-frame log is trimmed every frame.
- Record cache: about 56 bytes per record slot plus 16 bytes per material slot.
- GPU: one buffer per image of `Capacity() × stride` (stride: 208 bytes rounded up to the device's uniform offset alignment, 256 on the test hardware).

All of these are bounded by the largest scene loaded in the session: capacity follows the peak live entry count, and the record cache follows the peak record slot count.

**Known bounded retention:** shared entries for material assets that were resolved and later deleted stay until the next invalidation or reset. Their number is bounded by the asset materials loaded in the session, the same bound as the material asset library that owns them (`MaterialAssetLibrary`, A4.2; see [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md)).

## Diagnostics

`renderer.profile` per frame (`materials`) and the summary report:

- `entries`, `ids`, `capacity`: live entries, IDs and buffer capacity
- `recordHits`, `recordMisses`, `sharedMisses`
- `entriesUploaded`, `uploadBytes`, `fullUpload`
- `created`, `freed`
- `resolveMs` (source checks plus cache rebuilds), `syncMs` (GPU copy writes)
- `registryBytes`, `cacheBytes`

`instancing` gains `mainPrepareMs` and `mainBatchMs`.

## Compatibility with Universal Materials (A4)

The registry stores opaque fixed-size data and knows nothing about `MaterialUBO`'s fields. The renderer supplies the data through `RenderMaterialSource::BuildData`. A4 can therefore:

- change the entry layout or size (`Reset(entrySize, …)`)
- register several material domains in separate registries
- move to bindless arrays: IDs are already dense, stable while referenced and change-logged

None of that needs a change to the cache or invalidation model. What A4 should not do is resolve materials in passes directly; it should extend `RenderMaterialSource` so that every pass keeps reading the record cache.

**A4.8.** Cooking changes what a packaged game reads from disk (bindings plus a shared program file), not what the registry or record cache stores. The `SharedEntry` growth in A4.7 (40 → 72 B: `stale`, `dependents`, `compacted`) is the fixed +32 B per shared entry seen in `cacheBytes`; see [A4_8_REPORT.md](A4_8_REPORT.md) section 6.
