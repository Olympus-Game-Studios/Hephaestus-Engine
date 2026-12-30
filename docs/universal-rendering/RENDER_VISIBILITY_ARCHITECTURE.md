# Render visibility architecture (S2)

Status: landed in S2 (uncommitted working tree). Results: [RENDERING_S2_REPORT.md](RENDERING_S2_REPORT.md). Builds on the [Shared Render Scene](SHARED_RENDER_SCENE_ARCHITECTURE.md) (A3) and the [scene lifecycle](SCENE_LIFECYCLE_ARCHITECTURE.md) (S1).

## Scope

Per-view CPU frustum culling over `RenderScene` records, backed by a spatial index owned by the render scene. One consumer uses it today: the main camera view of `EngineFrameRenderer`, for opaque and transparent geometry and the editor ID (picking) pass. The contract is renderer-family neutral. A query takes a render scene and a frustum and fills a per-view result keyed by record slot. Nothing in it knows about Standard pipelines, materials or passes.

Not culled by camera visibility, by design: directional and local shadows (each shadow view runs its own query since S4, see [SHADOW_VISIBILITY_ARCHITECTURE.md](SHADOW_VISIBILITY_ARCHITECTURE.md)), probe GI capture and ray-tracing instances (the TLAS needs off-screen geometry), probe baking, environment and sky, particles, outlines of selected objects, view models and draw-over-world objects.

## Three separate decisions

| Question | Owner | Where |
|---|---|---|
| Authored visibility: should this object render at all? (`hideInGame`, missing mesh) | Scene data | Checked in each pass, unchanged |
| Renderer eligibility: can this pass draw it? (skinned without pose, empty mesh, view model) | The pass | `EngineFrameRenderer` pass loops, `mainViewCulls` |
| Camera visibility: may it be visible in this view? | Per-view query | `QueryVisibility` → `RenderVisibilitySet` |

A record can be authored-visible, eligible and still culled for one view and visible for another. Culling never writes to the record or the ECS.

## Types (`engine/Render/RenderVisibility.h`)

- **AABB helpers.** `EmptyAabb`, `IsUsableAabb` (finite, min ≤ max), `ExpandAabb`, `TransformAabb` (centre/extent through the absolute 3×3: exact for rotation, nonuniform scale and shear).
- **`Frustum`.** Six normalized planes extracted from `projection × view` in double precision. Vulkan clip conventions: 0 ≤ z ≤ w, Y flipped. Works for perspective and orthographic. A degenerate projection gives `valid == false`, which culls nothing. `Classify(box)` returns Outside, Intersects or Inside. Outside requires the box to be entirely beyond one plane by more than a tolerance; see precision below.
- **`RenderVisibilitySet`.** A per-view result. It holds one `uint32_t` stamp per record slot, and a new query bumps a serial instead of clearing. Owned by the view and reused across frames. Several views can query the same scene at once; each keeps its own set.
- **`QueryVisibility(scene, frustum, mode, set)`.** `Off` marks everything. `Linear` tests every record and is the reference. `Spatial` walks the index. Records with `boundsUnknown` are always visible.
- **`RenderSpatialIndex`.** Owned by `RenderScene` and updated inside `Synchronize`.

## Bounds

`RenderObject::worldBounds` is the conservative bound of what the renderer draws for the record. `localBounds` stays as authored, for change detection only.

Authored `MeshRendererComponent::localBounds` is not trusted:
- It defaults to a unit cube.
- The runtime and Lua assign mesh handles without updating it.
- The builtin fallback for a missing mesh can differ in size.

So bounds come from a `RenderMeshBoundsSource`, which `EngineFrameRenderer` implements over its mesh library (`MeshGPU::bounds`). The hosts pass it in `RenderSceneSyncOptions::meshBounds`. Without a source, or with a mesh the source does not know, the record is `boundsUnknown` and always visible.

| Case | Bound |
|---|---|
| Static mesh, any transform | `TransformAabb(mesh bounds, model)` |
| Multi-part (`meshParts`) | Union of the parts |
| Skinned mesh | Union of bind pose, the upload ("rest") palette pose, and the current pose when one exists, computed by `PosedSkinBounds`, then the model transform |
| Skin data invalid (negative weights, weight sum > 1, joint ≥ palette size) or rest bounds missing | `boundsUnknown` |
| Mesh with no drawable geometry | Empty box, not unknown: nothing to draw |
| Non-finite bounds | `boundsUnknown` |

**Skinned bounds** (`SkinBounds`, built once per skinned mesh in `AddSkinnedMesh`):
- For every bone, the bind-space box of the vertices that bone influences. Posed bounds are the union over bones of `TransformAabb(box_b, palette_b)`.
- This is conservative for linear blend skinning. A blended vertex `Σ wᵢ Bᵢ v` with weights summing to 1 is a convex combination of the per-bone transformed points, so it lies inside their union.
- When weights sum below 1, the vertex blends toward the origin, so the origin is added (`includeOrigin`).
- Bones beyond the palette are identity, as the renderer pads them.
- Limbs and attachments that leave the bind-pose box are covered without per-vertex work at runtime. The test raises and swings an arm through 100 random poses and checks every vertex.

**Update policy.** Bounds are recomputed when the record changes (transform, mesh handle, parts, pose) or when the source's revision changes. `EngineFrameRenderer` bumps that revision whenever geometry behind a handle can change: add, dynamic upload, release, invalidate (hot reload), library clear. Static records are not recomputed on other frames. If the scene's synced revision does not match the renderer's at draw time (geometry changed after this frame's sync), the main view falls back to `Off` for that frame.

## Spatial index

The candidates were evaluated against how scenes in this engine actually change:
- Most records are static.
- Some move every frame (characters, physics).
- Records come and go in bursts (scene open, Play, hot reload).

| Candidate | Verdict |
|---|---|
| Linear test of every record | The reference. 0.86 ms per query at 50k with everything visible, 0.22 ms with nothing visible. Cost is per view: fine for one view, wasteful for several. |
| Uniform grid / spatial hash | Needs a cell size per scene: world sizes in the benchmarks range from 10 m to 6 km. Large objects (terrain) span many cells and need deduplication. |
| Octree / loose octree | Fixed world bounds or re-rooting, per-node allocation, duplicates or looseness factor to tune |
| Dynamic BVH (insert/remove with rotations) | General, but needs tree rotations and refit on every move. More code than the measured workloads justify. |
| **Static BVH + small dynamic list, periodic rebuild** | Chosen: one flat array, no per-frame rebuild, moving records stay out of the tree, rebuild cost amortized |

Layout:
- **Tree.** A flat array of nodes, each holding bounds, an entry range and a skip index for stackless traversal. Entries (slot, generation, bounds) are sorted so every node covers a contiguous range. A median split on the largest centroid axis, leaves of 6 entries.
- **List.** Records created or moved since the last rebuild, each tested linearly. A tree entry that moves is disabled in place (generation 0, counted as dead) and the record goes to the list.
- **Fallback list.** `boundsUnknown` records, always visible.
- **Settling and rebuild.** A list record that has not moved for 8 syncs counts as settled. `EndSync` rebuilds when settled + dead entries reach max(32, live / 8). So a scene that stops changing ends up fully in the tree, and constantly moving records stay in the list without forcing rebuilds.
- **Identity.** A per-slot position table maps record slot to tree or list position. Entries carry the record generation, so a recycled slot never matches a stale entry. Queries return slots; nothing from the render scene is copied beyond bounds.
- **Query.** Stackless traversal. An Outside node skips its subtree. An Inside node marks its whole entry range without testing children (entries with generation 0 are skipped). Then the list is tested linearly and the fallback list is marked visible.
- **Reset.** `RenderScene::Reset` (scene switch) clears the index and releases its memory.
- **Validate.** `Validate()` checks every invariant (positions, generations, node containment, counts). The tests call it after every sync.

## Precision

The frustum is extracted in double from float matrices. Each plane carries tolerances derived from the magnitudes of the terms combined into it:
- `relTolerance` for the normal, `max(1e-5, 2·FLT_EPSILON·Σ|terms| / length)`.
- `absTolerance` for the offset.

A plane formed by cancellation gets a proportionally wider margin. That is the far plane of a large far/near ratio, whose position the float projection only fixes to about 1%, and the GPU clips with the same float coefficients. Without this the randomized test found objects at the far plane that the clip-space reference kept but the culler removed. Side planes keep the 1e-5 floor, which is about 1 cm at 1 km from the origin.

## Diagnostics

- **`FrameSample`** carries the mode, candidates, eligible, culled, fallback, boxes tested, query ms, spatial update and build ms, tree, list and memory figures, main-pass draws and triangles, and the draws and triangles culled. `renderer.profile` and `renderer.get_stats` report them under `visibility`, including `mainDrawsBeforeCulling`.
- **`renderer.set_visibility {mode: off|linear|spatial}`** switches modes at runtime (editor and packaged runtime). `HEPHAESTUS_VISIBILITY=off|linear|spatial` sets the startup mode. The default is spatial.
- **Editor.** The viewport stats overlay shows `Visible visible/eligible` beside the draw count.
- **Bounds visualization.** Not added. The renderer has no general debug line pass; the gizmo pipelines are entity-specific. The per-object `visible` flag and bounds are reported through MCP instead.

## Known limits

- One camera view consumes visibility today (S4 added one query per shadow view on the same index). Editor previews (material and asset previews) draw one object and do not query. Multiple editor viewports would each need their own `RenderVisibilitySet`, which the API already supports.
- ~~The material UBO allows 1024 slots per frame.~~ Removed in S3 (growable, deduplicated table) and made persistent in I1. Until S3, culling changed which draws overflowed, so S2-era on/off captures of scenes with more than 1,024 materialed main draws differ legitimately.
- Skinned records without a pose use the upload palette, which is included in their bounds. A pose that changes without its record changing cannot happen: the pose is part of record change detection.
