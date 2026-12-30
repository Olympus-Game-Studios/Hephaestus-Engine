# Shadow visibility architecture (S4)

Status: landed in S4 (uncommitted working tree). Results: [RENDERING_S4_REPORT.md](RENDERING_S4_REPORT.md). Builds on [render visibility](RENDER_VISIBILITY_ARCHITECTURE.md) (S2) and [instancing](RENDER_INSTANCING_ARCHITECTURE.md) (S3).

## Scope

Every shadow view of the Standard forward renderer (`EngineFrameRenderer`) decides its own potential casters, then batches only those:

| Shadow view | Count per frame | Volume tested |
|---|---|---|
| Directional cascade | 4 (one sun) | The cascade's orthographic clip volume, plus planes bounding the casters whose shadows can reach the camera slice that samples the cascade |
| Spot light | 1 per shadowed spot light (up to 8) | The light's perspective clip volume and its range |
| Point light face | 6 per shadowed point light (up to 4) | Each face's 90° clip volume and the light's range |

Shadow views never use the main camera's visibility. Every view queries the render scene's spatial index (S2) with its own volume.

Unchanged, by design:

- **Shadow technique.** Same cascade fitting, splits, resolutions, filtering, biases, atlas layout and light limits.
- **Probe GI sun map.** It still draws every probe-static record. It is a GI input with its own fixed volume, and its rows use the entity transform, not the draw matrix that record bounds describe.
- **Ray-traced shadows and the TLAS.** These need off-screen geometry.

## Frame flow

```
updateLightingUBO        light uniforms, local shadow jobs (one per spot light or point face),
                         and the cascade matrices the shaders will sample with
computeShadowCascades    cascade matrices, splits and radii for drawing (same function and inputs)
prepareDrawLists
  ├─ for each shadow view: volume = Frustum(view-projection) [+ receiver planes for cascades]
  ├─ for each shadow view: QueryShadowCasters(scene, volume, range, mode) → that view's RenderVisibilitySet
  ├─ collectShadowCasters      draw items only for casters that at least one view kept
  ├─ shadowBatcher.Group       hash those items into batch groups once and sort the groups
  └─ for each shadow view: shadowBatcher.BuildVisible(items, view's set) → that view's BatchRange
recordShadowPass         each cascade draws its own BatchRange
recordLocalShadowPass    each tile draws its own BatchRange
```

Before S4, the directional pass collected every caster once and replayed the same batches in all four cascades. The local pass walked every record once per tile. S4 queries every view first and builds draw items (material resolution, pipeline and key) only for casters some view kept. Collection cost now follows the union of what the shadow views keep, not the scene size. With culling off every caster is collected, as before.

Since I1, collection reads each caster's resolved materials from the persistent record cache ([PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md](PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md)) instead of resolving them per frame, and masked batches key on registry entries.

## Why culling by the shadow view's clip volume is exact

Shadow pipelines rasterize with depth clamp off (`depthClampEnable = VK_FALSE` in all three shadow pipelines). The vertex shaders only apply `lightViewProj × model × position`, with skinning for skinned meshes. So the GPU clips every primitive outside a view's clip volume, and a caster whose conservative bounds lie outside that volume cannot write that view's shadow map. This holds wherever the main camera is. A caster behind the camera that lies inside a cascade's volume is kept, because its shadow can fall into view.

`Frustum::FromViewProjection(identity, viewProj)` gives the planes. The S2 precision tolerances apply, so a box touching a plane is never reported outside.

## Receiver planes for directional cascades

Each cascade is a square around the bounding sphere of its camera slice. The last cascade of the default 500 m shadow distance is about 1 km across, so the clip volume alone keeps almost every caster in it.

A caster can only change what is seen if its shadow reaches a fragment that samples that cascade. The shader (`triangle.frag`, `sampleDirectionalShadow`) decides who samples what:

- **Who samples.** Only main-view fragments sample the cascades. Probe shaders use their own sun map.
- **Cascade c's receivers** are the points of the main camera frustum with view depth from the start of the previous cascade's cross-fade band to the cascade's own split. That start is `split[c] − 0.1 × (split[c] − start of cascade c − 1)`, or 0 for cascade 0.
- **How far a sample reaches.** A receiver samples from its position plus a normal offset, at most 2 texels plus the light's normal bias. Filter taps spread at most 24 Poisson-scaled texels (under 30).

A caster point q shadows a receiver p only when p = q + t·L for some t ≥ 0, where L is the light direction. So the casters that matter are those whose projection along L overlaps the receivers' projection along L.

`AddCascadeReceiverPlanes`:

1. Computes the eight corners of the camera slice from the inverses of the main view and projection, in double precision.
2. Projects them onto a basis perpendicular to L.
3. Takes the 2D convex hull (at most 8 edges).
4. Adds one plane per hull edge to the cascade's frustum. Each plane is parallel to L and pushed outward by the margin: 34 texels of that cascade plus the normal bias. The added planes go to the front of the plane list: they reject most casters, and the box test stops at the first plane a box is outside.

Planes parallel to L keep everything between the light and the slice, so off-screen casters toward the sun stay. The cascade's own six planes still bound the result. A degenerate slice or singular matrix adds no planes, which leaves the volume conservative.

Receiver planes are used only when the lighting uniforms sample exactly the matrices and splits the cascades are drawn with. `updateLightingUBO` records those, and they are compared bitwise. That always holds with one shadowed sun. With several, the uniforms already disagree with the drawn cascades, a pre-existing issue described in the report. Receiver planes are also off when the main view is orthographic or culling is off.

What can change: only shadow-map texels that no visible fragment samples. Captures with culling on, off and linear are byte-identical at every tested waypoint, sweep step, moving-light step and Play frame. The report lists them.

## Local lights

The range test predates S4: casters entirely farther from a local light than its range were already skipped. It now uses the conservative world bounds (`AabbIntersectsSphere`) instead of the bind-pose mesh bounds. The old test could drop a skinned caster whose pose left its bind-pose box.

Each spot light and each point light face then intersects that with its own clip volume. The spatial query applies both tests in one walk: the frustum on nodes and entries, and the range on entries (`RenderSpatialIndex::Query` takes an `accept` predicate). Linear mode applies the same two tests to every record.

## Bounds

S4 reuses `RenderObject::worldBounds` from S2. They describe what the renderer draws:

| Case | Handling |
|---|---|
| Static and moving geometry | Mesh bounds under the draw matrix, updated on every change |
| Nonuniform scale, rotation | `TransformAabb` over the eight corners (conservative) |
| Skinned characters | Union of per-bone boxes under the bind, rest and current palettes (S2) |
| Large objects (terrain, floors) | One box. Kept by every view it touches, never split. |
| Alpha-tested (masked) casters | Same bounds. The masked pipeline only discards fragments. |
| Objects crossing cascade boundaries | Kept by every cascade whose volume they touch |
| Unknown or unusable bounds | `boundsUnknown`: kept by every view, counted as fallback |
| Mesh library changed after the last sync | Culling is off for the frame (same guard as the main view) |

## Instancing integration

- **Shared caster list.** `collectShadowCasters` builds the per-frame list of instances of the casters that any view kept (`FrameDrawLists::shadowCasters`). Each item carries its S3 batch key and its record slot as the row. A record's items are adjacent, so a view's batching pass also counts its kept records.
- **Grouped once, filtered per view.** `DrawBatcher::Group` hashes the caster list into batch groups once per frame. Each view then calls `BuildVisible`, which counts and writes only the instances its visibility set keeps, with no hashing. The result is exactly what batching that view's filtered list (`AppendVisibleItems` then `Build`) gives: same groups, same order, same stream. A test checks this for both instancing modes. Kept instances keep their order, so batches still rasterize exactly like individual draws.
- **Batching is per view.** One visible instance never brings the rest of its batch along. A cascade that sees 12 of 5,000 cubes draws 12 instances.
- **Compatibility keys are S3's:** pipeline, masked material entry, vertex and index buffers, index range and bone palette.
- **Storage.** Stream entries are per view, in the same per-image stream buffer S3 sized. No new GPU buffers.

## Toggle and diagnostics

- **Toggle.**
  - `renderer.set_shadow_culling {mode: off|linear|spatial}` works in the editor and the packaged runtime. `HEPHAESTUS_SHADOW_CULLING` sets the startup mode. The default is spatial.
  - Off draws what S3 drew: every caster in every cascade, and every caster within a local light's range.
  - Linear tests every record. It is the reference for spatial.
  - The toggle is independent of `renderer.set_visibility` and `renderer.set_instancing`.
- **`renderer.profile` and `renderer.get_stats`** report a `shadowCulling` section per frame. Fields:
  - mode, views, caster records, casters collected (kept by at least one view)
  - eligible, kept and culled caster records (summed over views); submitted instances; batches
  - fallback records
  - recorded shadow draws and triangles
  - collection, query, batching and recording time
  - extra memory
- **Per-view detail.** `renderer.get_stats` lists `shadowViews`: kind, cascade or face index, atlas tile, eligible, kept and culled caster records, submitted instances, batches, fallback records, boxes tested, triangles, query and batch time.
- **Why records, not instances, for eligibility.** Counting the instances an unculled view would draw means resolving every caster's materials, which is the work culling avoids. Culling decides per record anyway.
- **GPU time** per shadow pass comes from the existing `DirectionalShadow` and `LocalShadows` timestamps.
- **Editor viewport overlay** shows `Shadow casters kept/eligible`, summed over views.

## Memory

No GPU memory is added. On the CPU:

- the caster list (56 bytes per collected caster instance)
- one visibility set per shadow view (4 bytes per record slot each: 4 cascades plus up to 8 spot lights and 24 point faces)
- the per-view volumes and statistics

All of it is reused every frame. Measured values are in the report (`shadowCulling.memoryBytes`).

## Known limits

- **Pre-existing: missing shadows from tall casters.** A cascade's depth range extends `radius + max(radius, 10 m)` toward the light. Casters beyond that are clipped by the GPU and do not cast, with or without S4. Pancaking (depth clamp) would fix it, but that changes the shadow technique and is out of scope.
- **Pre-existing: several shadowed suns.** The shadow pass draws the first enabled shadowed directional light. The lighting uniforms take the last one. S4 keeps both behaviours and turns receiver planes off in that case.
- **Coverage.** A large object counts as one caster wherever it is. Instances are culled per record, not per triangle.
- **No caching.** No shadow caching or static and dynamic split; static shadow caching is S4 B.
- **Main view only.** One main view per frame. A second editor viewport would compute its own receiver planes from its own matrices.
