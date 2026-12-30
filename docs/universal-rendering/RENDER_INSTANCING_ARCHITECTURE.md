# Render instancing architecture (S3)

Status: landed in S3 (uncommitted working tree). Results: [RENDERING_S3_REPORT.md](RENDERING_S3_REPORT.md). Builds on the [Shared Render Scene](SHARED_RENDER_SCENE_ARCHITECTURE.md) (A3) and [render visibility](RENDER_VISIBILITY_ARCHITECTURE.md) (S2).

## Scope

S3 adds automatic instancing and draw batching for the Standard forward renderer (`EngineFrameRenderer`), without changes to scenes or components. Covered passes:

- main opaque and alpha-tested surfaces
- the editor ID (picking) pass
- directional and local shadows
- the probe GI sun map

Not batched, by design:

- **Translucent surfaces** are sorted far to near and drawn one at a time; the order is never changed.
- **Outlines** keep their own per-object pipelines and push constants (`OutlineRenderer`).
- **Particles** are translucent and stay one draw each.
- **Skinned meshes** merge only when they share one bone-palette descriptor set; different palettes are never combined.

The S2 per-view visibility still decides what each pass may draw. A culled record never reaches a batch. Shadow views do not use the main camera's visibility; each culls its own casters (S4, [SHADOW_VISIBILITY_ARCHITECTURE.md](SHADOW_VISIBILITY_ARCHITECTURE.md)).

The batching code (`engine/Render/RenderBatching.h`) is renderer-independent and needs no GPU, so it is unit tested directly. `EngineFrameRenderer` owns every Vulkan buffer and descriptor.

## Frame flow

```
RenderScene (records, synced once per frame)
  └─ prepareDrawLists(scene, config, imageIndex)        before command recording
       ├─ main pass      → DrawItems → DrawBatcher → batches + stream entries
       ├─ translucent    → sorted far to near → one stream entry each
       ├─ shadows        → per shadow view (directional, each local light) → batches
       ├─ probe sun map  → batches
       ├─ ID pass        → batches (only when a pick is pending)
       └─ uploadDrawLists: grow buffers if needed, write changed rows, stream, changed material entries
  └─ record passes: bind + vkCmdDrawIndexed(indexCount, instanceCount, indexOffset, 0, firstInstance)
```

Every pass is prepared before recording starts. The swapchain image's previous frame has already been waited on (`m_imagesInFlight`), so that image's buffers and descriptor set can be grown or rewritten safely at this point.

## Instance data

The GPU data lives in two storage buffers in descriptor set 0, read by the vertex stage (`shaders/instance_common.glsl`):

| Binding | Contents |
|---|---|
| 7 `InstanceRows` | `InstanceRow { mat4 model; uint entityId; uint flags; uint reserved0, reserved1; }`, 80 bytes, std430. This is `RenderInstanceRow` on the CPU; a `static_assert` checks the size. |
| 8 `InstanceStream` | `uint rows[]`: the row index of each instance in draw order. |

A vertex shader reads `instanceRows.rows[instanceStream.rows[gl_InstanceIndex]]`. A batch's `firstInstance` is its offset into the stream, so `gl_InstanceIndex` already includes it. This works the same for a direct draw and for an indirect command with `firstInstance`, which keeps the design ready for indirect submission without changes. The push constant `mat4 layer` multiplies the row's model matrix. It is identity except for view models in Play, which need the view-model rebase.

**Row ownership.** A render-scene record owns the row at its slot (`RenderObjectId.index`). Rows `[0, SlotCount())` belong to records. Transient rows come after them, rebuilt every frame:

- editor camera gizmo meshes
- particles
- probe-sun instances whose entity transform differs from the draw matrix

**Copies and updates.** Each swapchain image has its own copy of the row buffer, the stream buffer and the material table (`InstanceBuffers`). All three are host-visible (`VMA_MEMORY_USAGE_CPU_TO_GPU`) and mapped persistently.

`InstanceRowTracker` remembers, per copy, the record generation and `changedSync` that last wrote each row. A row is rewritten only when that pair differs, so:

- unchanged rows are never uploaded again (a static scene writes 0–1 rows a frame)
- a slot reused after a delete is rewritten, because its generation changes
- moving, animating or editing a record rewrites its row in each copy once

Transient rows invalidate their range in the tracker, so a record that later grows into that slot is rewritten.

**Growth and destruction.** The buffers start at 4,096 rows, 4,096 stream entries and 1,024 material entries, and double as needed:

- Rows and stream are capped by `maxStorageBufferRange`; the material table by the 32-bit dynamic offset.
- Growth creates and maps the new buffer before it destroys the old one, so a failed allocation keeps the previous buffer. A new row buffer clears that copy's tracker.
- Descriptors for bindings 1, 7 and 8 are rewritten after growth.
- The buffers are destroyed with the swapchain resources and at shutdown.

If rows or stream still do not fit, the frame draws no scene geometry, sets `instanceOverflow` and logs. It never reads out of bounds.

## Compatibility key

Two draws become one instanced draw only when their whole `DrawBatchKey` is equal:

| Field | Why |
|---|---|
| `pipeline` | Shader, vertex layout, blend, culling mode, wireframe and render pass are all baked into the pipeline. This includes material-graph pipelines. |
| `material` | Material registry entry (I1; the frame's material table in S3): equal GPU material data. |
| `vertexBuffer`, `indexBuffer`, `indexOffset`, `indexCount` | The same submesh of the same mesh. |
| `layer` | Depth layer: world, draw-over-world or view model (different viewport and transform). |
| `resourceSet` | A per-object descriptor set, which today is the skinned bone palette. 0 when none. |

The mesh alone is never enough. Per-instance values (transform, picking ID) come from the row, so the key does not need them. Changes are picked up naturally, because the next frame's items carry the new key and row:

- transform, material change or override
- selection (outlines are separate) or deletion
- duplication, animation, per-entity material copies

## Batching (`DrawBatcher::Build`)

1. Assign each item a group ID in order of first use. Neighbouring items often share a key, which skips the lookup. The lookup is a `FlatIndexMap`, an open-addressing table that reuses its storage, so it allocates nothing each frame.
2. Sort groups by key (`DrawBatchKey::operator<`): layer, then pipeline, then material, then buffers. This gives the fewest pipeline, material and buffer changes.
   Since I1, materials compare by their first use in the frame (`DrawMaterialOrder`, shared by the frame's batchers in the order lists are built: main pass, translucent, shadows) and buffers by their first use in the list, not by registry entry number or Vulkan handle. Entry numbers and handles follow allocation history, so ordering by them changed draw order, and with it overdraw, between runs and after edits, without changing the image (measured: +15% main-pass GPU time in Bench_Lighting).
3. Place each group's rows contiguously in the stream, keeping the input order within a group.
4. With instancing on, each group becomes one batch. With it off (`renderer.set_instancing false`, `HEPHAESTUS_INSTANCING=0`), every item is its own one-instance batch, with the same stream contents and order.

Instanced and non-instanced output therefore rasterize the same instances in the same order, so they match pixel for pixel by construction. The randomized tests check this against a stable-sorted reference.

## Material table

**The old limit.** Before S3, binding 1 was a dynamic uniform buffer of exactly 1,024 `MaterialUBO` slots, and each draw took the next slot. Draw 1,025 and later fell back to slot 0, the grey default material, without reporting it. So the limit counted draws, not materials.

**The S3 table.** Binding 1 stays a dynamic uniform buffer, so compiled material graph shaders (`.hemshader` interface v1) and the fragment shader are unchanged. The table changes in three ways:

- **Deduplication** (`RenderMaterialTable`), in two levels:
  1. Material objects are numbered by address, so a shared asset material is resolved once.
  2. Each number then gets an entry by its exact `MaterialUBO` bytes (64-bit hash plus `memcmp`). Per-entity copies with equal values share an entry, which is what lets batches form in scenes where every entity carries its own `Material` component.
  Entry 0 is the default material.
- **Growth.** The buffer doubles as needed; the dynamic offset is `entry × stride`. Capacity is bounded only by the 32-bit offset and memory.
- **Overflow is reported, never silent.** If the table cannot grow:
  - draws beyond capacity use entry 0 and are counted in `materialOverflow`
  - `Material table full` is logged once while the condition lasts
  - both values appear in `renderer.profile`, `renderer.get_stats` and the editor overlay

Masked shadow draws take their alpha-test values from the entry's material (`EntryMaterial`).

**Since I1** the per-frame table is replaced by the persistent `RenderMaterialRegistry`: entries are deduplicated the same way but live across frames under stable IDs, records resolve their materials once (`RenderMaterialCache`), and each image's buffer receives only changed entries. Masked shadow draws read their values from the registry entry. See [PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md](PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md). The section above describes S3.

## Passes

| Pass | Items from | Pipeline reads |
|---|---|---|
| Main opaque and alpha-tested | Visible records (S2) plus camera gizmos | `triangle.vert` and `triangle_skinned.vert` read rows; material by dynamic offset |
| Translucent | Visible records and particles, sorted far to near | One instance per draw at its own stream entry |
| Directional shadow | Shadow casters, collected and grouped once per frame, culled and batched per cascade (S4) | `shadowmap.vert`, `shadowmap_masked.vert/.frag`, `shadowmap_skinned.vert` (bones in set 1) |
| Local shadows | Casters within each light's range and the job's frustum, per spot light or point face (S4) | Same pipelines |
| Probe GI sun map | Probe-static records under the world transform | Plain shadow pipeline |
| ID (picking) | Visible pickable records plus camera gizmos, only for a pending pick | `entityid.vert` and `entityid_skinned.vert` pass the row's `entityId` as a flat varying |

## Diagnostics

The values below are in `renderer.profile` (per frame and summary), `renderer.get_stats` (`instancing`) and `RendererDiagnostics`:

- `enabled`
- main instances, batches, instanced batches and the largest batch
- translucent draws
- shadow instances and batches
- material objects, unique materials, material capacity and material overflow
- instance overflow
- pipeline and descriptor binds
- rows written and upload bytes
- instance buffer bytes
- batch build and upload times

The editor viewport overlay shows "Instances N in M". `renderer.set_instancing {enabled}` toggles batching at runtime in the editor and the packaged runtime, and the environment variable `HEPHAESTUS_INSTANCING=0` sets the startup default.

## Known limits and follow-ups

- ~~**Material data is rebuilt every frame.**~~ Done in I1: the persistent material registry builds an object's material data only when the object or a material source changes ([design](PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md)).
- **Skinned instancing across palettes** needs bone matrices in a shared buffer indexed per instance. It is a separate milestone.
- **Particles** are still capped at 768 draws a frame (a `shortcut:` note in the code). The cap came from the old 1,024-entry table.
- **Indirect submission and GPU-driven culling** are not implemented. The stream and `firstInstance` layout already matches `VkDrawIndexedIndirectCommand`.
- ~~Shadow casters are not culled per view~~: done in S4.
