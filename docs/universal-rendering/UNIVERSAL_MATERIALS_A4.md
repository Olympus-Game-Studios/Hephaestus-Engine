# Universal materials and shaders (A4): A4.1 to A4.5

Recorded 2026-12-21, updated 2026-12-22. A4 starts from the I1 baseline ([RENDERING_FOUNDATION_REVIEW.md](RENDERING_FOUNDATION_REVIEW.md)). This document covers:
- **A4.1:** one material reader (prerequisite P1 of the [readiness review](UNIVERSAL_MATERIAL_READINESS_REVIEW.md)).
- **A4.2:** a material identity that is not a component pointer (P2), with **lazy record identities** added after review.
- **A4.3:** the renderer-independent `UniversalMaterial` and `LowerMaterial`.
- **A4.4:** the Standard Material Compiler, which makes `UniversalMaterial` the input of Standard's material data.
- **A4.5:** universal Material Graphs: graphs validated into a renderer-independent IR that the Standard graph compiler consumes. Detailed in [UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md); summary at the end of this document.

It also covers the render scene synchronization investigation the brief asked for before any identity change, Measurements and validation are in [A4_1_2_REPORT.md](A4_1_2_REPORT.md) (A4.1, A4.2), [A4_3_REPORT.md](A4_3_REPORT.md) (lazy identities, A4.3), [A4_4_REPORT.md](A4_4_REPORT.md) (A4.4) and [A4_5_REPORT.md](A4_5_REPORT.md) (A4.5).

## Current implementation checked against the documents

The readiness review described the code correctly. Reading it again before the change found three more facts that A4 depends on:

| Finding | Where | Consequence |
|---|---|---|
| The renderer's reader called `get<float>()`, `get<bool>()` and `get<std::string>()` outside its try block | old `EngineFrameRenderer::loadMaterialFromPath` | A material file with a value of the wrong type (for example `"metallic": "high"`) threw out of the frame instead of loading. The editor's reader skipped such keys silently. |
| A file whose root was not an object loaded as the default material in the renderer, and failed in the editor | same | The two hosts disagreed on which files are valid. |
| Normal mapping builds its tangent frame from screen-space derivatives (`perturbNormal`, `dFdx`/`dFdy`). Meshes carry no tangents. | `shaders/triangle.frag` | Normal maps are raster-only today. This matters for Spectra (A4.3 and A4.6); see the proposal below. |

## A4.1: one material reader

`engine/Material/MaterialAsset.{h,cpp}` in `HephaestusRuntime` (Qt-free, no shader compiler) is now the only code that reads `.hematerial` files:

| API | Role |
|---|---|
| `ReadMaterialAsset(path, document, error)` / `ParseMaterialAsset(json, document, error)` | File or parsed JSON to `MaterialAssetDocument`: name, surface values (`MaterialComponent`), format version, the whole JSON root (unknown keys and the node graph), warnings |
| `StoreMaterialAssetValues(material, name, root)` | Writes every surface value into a root, keeping its other keys |
| `WriteMaterialAssetFile(path, root, error)` | Writes the file |
| `ResolveMaterialAssetPath(projectRoot, path)` | Where a material path points: absolute as is; relative under `assets/`, then the project root |
| `kMaterialAssetFormatVersion` | The newest format this build reads (1) |

Who reads and writes material files through it:

| Consumer | Before | Now |
|---|---|---|
| Editor (Material Graph editor, asset browser, thumbnails, automation `material.*`) | `MaterialAssetSerializer` parsed the file and the surface keys itself | `LoadMaterialAssetCompat` / `SaveMaterialAssetCompat` call the shared reader and writer. They still build the editor's `Graph` from the document's `graph` object. |
| Renderer (editor and packaged runtime) | Its own parse in `loadMaterialFromPath` | `MaterialAssetLibrary` (below) calls the shared reader |
| Model import | Writes a deliberate subset of keys | Unchanged: it is a writer, and the reader supplies defaults for the keys it leaves out |
| Asset reference index, project validator | Scan key names for references, never read values | Unchanged |
| Packaging | Copies material files and `.hemshader` products, never parses them | Unchanged |

**What is centralized:**
- **Defaults** are `MaterialComponent`'s, in one place. The reader applies a default for any key that is absent; nothing else restates them.
- **Validation** checks each key's type. A key of the wrong type keeps its default and adds a warning that names the key and the expected type. A channel index above 3 is read modulo 4, as both old readers did, with a warning. An unknown blend mode is read as opaque, with a warning.
- **Errors** are failures that prevent reading: the file cannot be opened, the JSON is invalid, the root is not an object, or the format is newer than this build reads.
- **Versions.** A file without `formatVersion` is version 1, which covers every file written before A4. A file declaring a newer version is refused, not read in part, so that saving it cannot drop what this build does not understand. Writing still produces version 1 files byte for byte as before (no `formatVersion` key), so existing projects see no change on save.
- **Migrations** have a single place in `ParseMaterialAsset`, after the version check. Version 1 needs none.
- **Path resolution:** `ResolveMaterialAssetPath` is the rule the renderer applied, now shared.

**Material Graph data.** The reader keeps the `graph` object in the document. The editor's graph model (`MaterialEditor::Graph`, in `HephaestusEditorCore`) interprets nodes and links. The runtime never needs it, because packaged games draw a graph through its compiled `.hemshader`. A4.5 kept graph lowering in the editor library, where graphs are compiled ([UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md), section 4).

**Behaviour differences from the old readers** (all on malformed files only):

| Input | Old editor reader | Old renderer reader | Unified reader |
|---|---|---|---|
| Value of the wrong type (string, null, array) | Default, silently | Threw out of the frame | Default, with a warning |
| Boolean where a number is expected | Default | Read as 0 or 1 | Default, with a warning |
| Negative or fractional channel index | Default | Wrapped or truncated | Default, with a warning |
| Root not an object | Error | Default material | Error: the material loads as nothing and the slot draws the default entry |
| Unknown keys, graph | Kept on resave | Ignored | Kept on resave; ignored by the renderer |

On every well-formed file, the unified reader returns field-for-field the same values as both old readers. `UniversalMaterialTests` checks this against frozen copies of both old readers over every material in the repository and a set of generated cases (see the report).

## A4.2: material identity

`engine/Material/MaterialStore.{h,cpp}` defines `MaterialId`, a pair of index and generation, and `MaterialStore`, which hands ids out.

| Kind (`MaterialKind`) | Producer today | Owner of the values |
|---|---|---|
| `Asset` | `MaterialAssetLibrary`: one id per material file | The library's asset entry |
| `ObjectOverride` | `RenderScene`: an id for a record's own `MaterialComponent` copy, created when a consumer requests it (`RequestMaterialId`, see "Lazy record identities") | The record |
| `Runtime` | The renderer's built-in materials (placement ghost, editor camera mesh) | Static values |
| `Instance` | None yet. A4.3 defines parent plus typed overrides; the store already records a parent. | |
| `Preview` | None yet. The Material Graph preview draws an entity in its own preview engine, so its material is an `ObjectOverride` in that renderer's store. | |

A shader override is not a separate identity. A Material Graph preview's compiled program is attached to its entity's `ObjectOverride` identity: the renderer maps that id to the program each frame (`m_frameMaterialOverrides`). The values are the entity's own; only the program differs.

### Rules

- **What an id never depends on:** the address of a component or copy, Vulkan handles, registry entry numbers, or render scene slots. The values live with their owner, and the store keeps a borrowed pointer that the owner updates through `Changed` when they move.
- **Lifetime and ownership.** The owner creates an id, keeps the values alive and destroys the id:
  - the library destroys asset ids in `Clear` (renderer shutdown) or its destructor;
  - a record creates its id on the first request and destroys it when the entity's material is removed, when the record is destroyed, when the scene resets or switches, and when the render scene is destroyed.
- **Shared store.** The store is held by `std::shared_ptr`. The renderer owns it, and each render scene keeps it alive while it holds ids in it. That makes destruction order between a host's renderer and its render scene irrelevant.
- **Reuse.** A destroyed index is reused with the next generation, so a stale id never names another material. Generation 0 means "no material".
- **Invalidation.** Each id has a revision. Revisions come from one store-wide counter, so they are never 0 and never repeated. `Changed` advances it: the library calls it on hot reload, a record calls it when the entity's material changes.
- **Identity is not content.** Two entities with equal values have two identities, and so do two asset files with equal values. Editing one never changes the other. The registry still deduplicates their GPU data by value, so they share one entry and one instanced batch.
- **Switching stores** (a render scene synchronized with another renderer's store) returns every record's id to the old store and marks those records changed; consumers request new ids in the new store.
- **No store** (the probe-bake extraction, verify mode): records keep their values without an identity. The renderer builds such values per record and never shares them by id.

### Integration

| Area | Change |
|---|---|
| Shared render scene | `RenderObject::materialId` (8 bytes), empty until requested. `RenderScene::RequestMaterialId(RenderObjectId)` creates it. `RenderSceneSyncOptions::materials` names the store. `CompareWithFreshExtraction` synchronizes its fresh copy without a store, so verify mode adds no ids. |
| Asset management | `MaterialAssetLibrary` (`engine/Material`) owns loaded assets: path resolution, file-time checks (the material and its `.hemshader`), reading through the shared reader, reloading in place. An asset keeps its id across reloads and when its file is deleted (bounded retention, as before), until `Clear`. Unreadable files are reported once per file version. |
| I1 registry and record cache | `RenderMaterialSource::ResolveSlot` returns a `MaterialRef` (id plus values). `RenderMaterialCache::Slot` gains the id. The shared-entry map is keyed by `MaterialId`, and an entry is rebuilt when its material's revision changes as well as on the epoch. The registry, change log, GPU copies and per-record invalidation keys are unchanged. |
| Renderer | The asset cache, the failed-file map and the renderer's own parse are gone. Compiled programs are owned by a map keyed by `MaterialId`, and Material Graph preview overrides are keyed by the record's identity. `buildMaterialData` and the pipeline lookup take ids. |
| Scene loading | Records are created without an identity (lazy). No file, registry or store work is added. |
| Hot reload | The library reports `Reloaded`: same id, new revision. The renderer invalidates its cache and rereads the program, as before. |
| Instancing | Unchanged: batch keys use registry entries, which are shared by value. |
| Material overrides | Slot paths resolve to asset ids, and an entity's own material to its `ObjectOverride` id. |
| Editor undo and redo | The editor's undo and redo (`EditorUndoManager`, also used by automation edits) restore a whole-scene snapshot. Deserializing marks the scene reconstructed, so the render scene resets: every record identity is returned and records come back without one. Asset identities are unaffected. (The A4.2 text said undo was a new revision of the same identity; that holds for component edits, not for the editor's snapshot undo.) |
| Material Graph preview | The preview engine's renderer has its own store. The preview entity's override program is keyed by its `ObjectOverride` id, which the renderer requests when it maps the override. |

Not changed:
- `vkDeviceWaitIdle` on a compiled-shader reload, and the global epoch for asset reloads (see A4.7).
- Particles: per-draw values with no identity. They drew without a compiled program before, and still do.

## Render scene synchronization regression (investigated before the identity change)

The foundation review measured I1's render scene sync as 8–25% slower than S4 at 25k–50k objects. The only render scene change in I1 was the `RenderObject::contentSync` field, written only when content changes. The hypothesis tested first was that I1's material cache stopped touching each record's material copy every frame, so the copy was no longer in cache when the next sync compared it (`SameMaterial`).

Experiment: the I1 editor with the material cache on and off (`HEPHAESTUS_MATERIAL_CACHE=0`, which re-resolves every record every frame) and the S4 editor. Three interleaved rounds, Bench_Vis_25000 and Bench_Vis_50000, four camera views each. Data: `build/rendering-baseline/a4/sync`.

| Render scene sync, median of 3 runs (ms) | S4 | I1, cache on | I1, cache off |
|---|---|---|---|
| Vis_25000, views 0–3 | 2.08 / 2.10 / 2.03 / 2.04 | 2.22 / 2.28 / 2.19 / 2.13 | 2.31 / 2.24 / 2.20 / 2.20 |
| Vis_50000, views 0–3 | 4.60 / 4.76 / 4.78 / 5.01 | 4.94 / 5.04 / 5.06 / 4.97 | 4.97 / 5.00 / 4.84 / 5.54 |

Findings:
- **The material cache is not the cause.** With the cache off, sync is no faster than with it on.
- **The regression is smaller than the review recorded:** 0.1–0.35 ms, about 3–8%, in every view of both scenes. The review's 8–25% included runs with larger spread.
- **Sync compares material values the same way in S4 and I1** (`SameMaterial` on the record copy). No material comparison or invalidation check was added to the sync path; the `contentSync` write runs only on content change.
- **What remains is a layout effect:** `RenderObject` grew by 8 bytes. A4.2 adds another 8 (`materialId`). The A4 measurements in the report check whether A4 makes sync slower again.

### What A4.2 costs, and where it comes from

A4 was measured against I1 with the same method: interleaved editor runs, 22 scenes, every waypoint, three Play workloads, GPU clocks logged. Details are in the report.
- **Material work is unchanged.** Unchanged frames upload no material entries, record misses are 0 and material resolve is 0.00 ms in every view. Registry size and GPU memory are identical.
- **CPU frame time and render scene sync rose about 3–4%** in sum over all views (+3.5% CPU, +4.1% sync), concentrated at 50,000 objects (Vis_50000, Outdoor_50000). Scenes below 10,000 objects are within noise.

Three builds isolated the cause:

| Build | What differs from A4 | CPU sum vs I1 | Sync sum vs I1 |
|---|---|---|---|
| A4b | `materialId` moved out of `RenderObject` into a side table (record back to I1's size) | No better than A4 | No better than A4 |
| A4c | `RenderMaterialCache::Slot` back to I1's 16 bytes, ids kept apart | No better than A4 | No better than A4 |
| A4d | The editor synchronizes without a store, so records have no identity; everything else is A4 | +0.8% | −0.6% |

Neither the record size nor the slot size explains it; creating an identity per record does. Nothing reads the store per frame, so the mechanism is not per-frame work. The affected views are bimodal in every build, I1 included: sync is either about 5.0 ms or 5.4–6.6 ms at 50,000 objects. A4 lands in the slow mode more often (8 of 12 runs of Vis_50000 "all", against 2 of 12 for I1 and 0 of 3 for A4d). That points at memory placement during record creation; it is not confirmed.

A4b and A4c were reverted: they cost code and measured nothing. The fix, lazy record identities, was approved and is described next.

## Lazy record identities (A4.2 closeout)

A record's own material copy is always built by value: the I1 cache builds its entry with the record (`acquireBuilt`), and the registry deduplicates it with any equal material, so the identity is not needed to draw it. Records therefore get no identity when they are created. Any consumer that needs to name a record's material asks for it:

```cpp
/// RenderScene: the identity of the record's own copy, created in the sync store on first request, stable after.
MaterialId RequestMaterialId(RenderObjectId id) const;
```

- **Who asks.** Today only the renderer's Material Graph preview overrides, when they map an entity's override program to its material for the frame. Any renderer, extension or tool can ask the same way: the call takes a record id, not a consumer type. Translucent draws and `HasProgram` read whatever identity the record has; with none, there is no program to find, which is correct because a program for a record's own copy exists only through an override.
- **What stays eager.** Asset identities (the library creates one per file when it loads it) and built-in materials (the renderer creates them on first use, as in A4.2).
- **Creating an identity is a content change.** `RequestMaterialId` gives the record a new `contentSync` stamp, so any cache slot resolved before the identity existed is rebuilt on its next use and records the new id. Stamps come from one per-scene counter shared with synchronization, so a stamp never repeats an older one (A4.2 used the sync serial, which could repeat within one sync). Batch membership cannot go stale: batch keys use registry entries, which are shared by value and do not change when an identity is created. A program attached to a new identity takes effect through the cache invalidation the program owner already performs (`SetMaterialShaderOverride` invalidates the cache).
- **`mutable`.** `materialId` and `contentSync` are `mutable` on `RenderObject` so that renderers, which hold a `const RenderScene*`, can create identities. It is lazy initialization of a value the record already owns; it changes nothing that is drawn.

Behaviour per event:

| Event | Record identity |
|---|---|
| Object created | None. Created on the first `RequestMaterialId`. |
| Object deleted | Destroyed with the record, if it was created. |
| Object duplicated | The copy is a new entity, so a new record with no identity. |
| Material property change | Same identity, new revision (`MaterialStore::Changed`), if it exists. Without one there is nothing to revise; the record's content stamp still changes, as in I1. |
| Material reassigned (slot path) | Slot paths resolve to asset identities. The record's own identity, if any, is untouched. |
| Entity material removed, then added again | Destroyed on removal; the new copy starts without one, and a later request creates a different id. |
| Undo and redo | A whole-scene snapshot restore resets the render scene: identities are returned, records come back without one, consumers request again. Asset identities are unaffected. |
| Entering and leaving Play Mode | Play runs in the edit scene after a snapshot, so records and any identities carry over into Play. Stopping restores the snapshot and resets the render scene: identities are returned. |
| Asset hot reload | Asset identity kept, new revision (unchanged from A4.2). Record identities are not involved. |
| Scene switch, unload, render scene destroyed | Every record identity is returned to the store. |
| Store switch (another renderer synchronizes the scene) | Ids returned to the old store; records that had one get a new content stamp; consumers request in the new store. |
| Material preview created | The preview renderer requests its entity's identity when it maps the override program, in its own store. |
| Material preview destroyed | The override is removed (cache invalidated); the identity stays with the record until the record or its copy goes. Identities are never recycled while their owner lives. |

The measured effect is in [A4_3_REPORT.md](A4_3_REPORT.md): Bench_Vis_50000 holds 1 record identity (32 B) instead of about 50,000 (about 1.8 MB), counters are unchanged (no uploads or record misses on unchanged frames, same registry entries and GPU memory), and the lazy-only build matches I1 on render scene sync. The remaining CPU difference from I1 is a small main-pass prepare cost present in every A4.2-derived build, not identity work.

## A4.3: universal material representation

`engine/Material/UniversalMaterial.{h,cpp}` (in `HephaestusRuntime`, Qt-free, no renderer or Vulkan includes) defines what a material means independently of any renderer, and `LowerMaterial` produces it from authored data. Version 1 describes exactly what the Standard renderer draws today. In A4.3 the Standard renderer did not read it yet; since A4.4 it is the only input of Standard's material data (see "A4.4: Standard Material Compiler").

### Five representations, five owners

| # | Representation | Type | Owner | Changes when |
|---|---|---|---|---|
| 1 | Authored data | `MaterialComponent` (ECS, scene and prefab format); `MaterialAssetDocument` (`.hematerial`: values, graph, extensions, unknown keys) | The scene; the file | The user edits |
| 2 | Identity and revision | `MaterialId`, `MaterialStore` | Library (assets), record (own copy, lazy), renderer (built-ins) | Identity: never while the owner lives. Revision: on every change of 1. |
| 3 | Universal semantics | `UniversalMaterial` | Beside the values it is lowered from: `MaterialAssetLibrary::Asset::universal` | Lowered once per revision of 1 |
| 4 | Renderer-specific compiled data | Standard: `MaterialUBO` (`CompileStandardMaterial`, since A4.4) | Each renderer | Built once per revision (I1 cache) |
| 5 | GPU material storage | `RenderMaterialRegistry` entries and their GPU copies | Each renderer | Uploaded only when an entry changes (I1) |

`UniversalMaterial` holds no pipelines, descriptors, shader programs, texture slots or GPU layout. Texture references are authored portable keys. Each renderer family compiles it into its own data (Standard: `MaterialUBO`; Spectra: hit-shader parameters; Canvas: sprite parameters), with its own GPU layout.

### Types

| Type | Content |
|---|---|
| `UniversalMaterial` | `version` (schema, `kUniversalMaterialVersion` = 1), `sourceFormatVersion` (the `.hematerial` format), `surface`, `extensions` (sorted by id), `parameters` (sorted by name), `requirements`, `preserved` (authored data lowering does not interpret). `Portable()`, `FindExtension()`, `operator==`. |
| `UniversalSurface` | The version 1 surface: base colour, metallic, roughness, specular, normal, occlusion, emission, coverage, opacity, alpha cutoff, UV source, each map an optional `MaterialTexture` |
| `MaterialTexture` | `path` (portable key), `colorSpace` (`Srgb`, `Linear`), `read` (`Rgba`, `Rgb`, `R`, `G`, `B`, `A`), `sampler` (`MaterialFilter::Anisotropic`, `MaterialWrap::Repeat`) |
| `MaterialUv` | `source` (`Mesh0`, `WorldAligned`), `worldScale` |
| `MaterialExtension` | `id` ("namespace.name"), `version`, `required`, `values` (JSON) |
| `MaterialParameter` | `name`, `type` (`Float` … `Float4`, `Bool`, `Texture`), `value`. No producer in version 1 (below). |
| `MaterialRequirements` | `required` and `optional` `MaterialFeature` bits, `rendererSpecific` capability names |

### Canonical semantics, version 1

These are the Standard renderer's actual behaviour (`material_surface.glsl`, `triangle.frag`, `buildMaterialData`, `VulkanTexture`), written as material semantics. Factors are stored as authored, not clamped: clamps are part of evaluation, so a roughness factor of 1.5 still scales a map of 0.5 to 0.75, as it does today.

| Property | Representation and default | Range and evaluation | Colour space, units |
|---|---|---|---|
| Base colour | `baseColor` (1, 1, 1); `baseColorTexture` (RGBA) | colour = `baseColor` × texture.rgb × vertex colour (white when the mesh has none). Not clamped. | Linear reflectance; texture sRGB-encoded, decoded on sampling |
| Metallic | `metallic` 0; `metallicTexture` (one channel) | factor × channel, clamped to 0–1 when shading | Linear |
| Roughness | `roughness` 0.5; `roughnessTexture` (one channel) | Perceptual: factor × channel, clamped to 0.04–1; GGX alpha = roughness² | Linear |
| Specular | `specular` 0.5 | Dielectric F0 = 0.08 × clamp(specular, 0, 1) (0.5 gives 0.04); metals use the base colour as F0 | Linear |
| Normal | `normalTexture` (RGB) | Tangent space, unpacked as rgb × 2 − 1, no strength factor. Tangent frame from UV gradients: +X along increasing U, +Y along increasing V of the UV source, +Z the interpolated vertex normal. | Linear |
| Ambient occlusion | `occlusion` 1; `occlusionTexture` (one channel) | factor × channel, not clamped; scales approximated indirect light only (ambient, probes, environment specular), never direct light | Linear |
| Emission | `emissionColor` (0, 0, 0), `emissionIntensity` 0; `emissionTexture` (RGB, version 4: none) | radiance = colour × texture.rgb × intensity, not clamped, added after lighting | Scene-linear, the same units as light intensities, before exposure |
| Coverage | `coverage` `Opaque` | See "Alpha and blending" | |
| Opacity | `opacity` 1 | clamped to 0–1 where used | |
| Alpha cutoff | `alphaCutoff` 1 (authored `opacityMask`) | clamped to 0–1 | |
| Textures | `MaterialTexture`: a texture is part of the surface only when enabled with a non-empty path | A disabled texture keeps its path in the authored data, but the surface does not read it | Base colour and emission sRGB; every other map linear |
| Scalar channels | `read` = `R`, `G`, `B` or `A` per scalar map | One packed texture can feed several maps (ORM) | |
| Sampling | `Anisotropic`, `Repeat` | Linear within and between mip levels, anisotropic filtering at the device maximum (Standard), coordinates tile | |
| UV source | `uv.source` `Mesh0`, `uv.worldScale` 1 | `Mesh0`: the mesh's first UV set. `WorldAligned`: world position projected onto the surface's plane, × `worldScale` repeats per metre. Faces with \|n.y\| > 0.7 use (x, z); others run U along the face's horizontal direction (sign chosen so opposite faces match) and V up its slope. Every map reads the same coordinates. Version 1 has no per-texture tiling, offset or rotation: Standard has none. | Metres, world Y up |
| Surface orientation | Not a material property | Sidedness is per object: the record's back-face culling flag (`kRenderBackfaceCulling`, from the mesh renderer) selects a culling pipeline; front faces are clockwise in Vulkan framebuffer space. Back faces, when drawn, are shaded with the unflipped interpolated normal. | |

**Version 2** (2026-12-27, renderer consolidation) adds:

| Property | Representation and default | Range and evaluation | Colour space, units |
|---|---|---|---|
| Baked lightmap | `lightmap`: none | colour = base colour × lightmap.rgb + emission; replaces every light, ambient and probe term. Read at the mesh's second UV set. | sRGB-encoded, decoded on sampling |
| Texture layers | `layers`: up to 4 `MaterialLayer` | Composited in order with their own factors, UV changes, waves and alpha tests; when present they make the whole colour, lighting included. A layer reading a missing lightmap is white. | sRGB-encoded, decoded on sampling |
| Coverage | `Multiply`, `Multiply2x` | What is behind × base colour (× 2), faded by coverage toward white (mid grey), unlit | |

A renderer declares these with `RendererCapability::BakedLightmap`, `TextureLayers` and `MultiplyBlend`; both Standard renderers have them.

**Alpha and blending.**

| Coverage | Visible where | Result | Lighting |
|---|---|---|---|
| `Opaque` | clamp(opacity) ≥ clamp(alphaCutoff); texture alpha ignored. With flat values the whole material is drawn or not (lowering reports a material that is never drawn). | Opaque, writes depth, casts shadows | Lit |
| `Masked` | clamp(opacity) × texture alpha ≥ clamp(alphaCutoff) | Opaque where visible, writes depth, the same cutout in shadow maps (the ID pass picks the whole mesh) | Lit |
| `Blended` | coverage = clamp(opacity) × texture alpha > 0.002 | Blended over what is behind, drawn after opaque surfaces, sorted far to near | Lit |
| `Additive` | coverage > 0.002, as `Blended` | (base colour + emission) × coverage added to what is behind | Unlit |

**Existing extensions.** Two authored fields have no portable meaning and become extensions, written only when they differ from their defaults:

| Field | Extension | Meaning |
|---|---|---|
| `reflectionStrength` | `standard.environmentReflection` v1, `{"strength"}`, optional | Standard's artistic multiplier on environment specular. Other renderers may ignore it. |
| `refraction` | `hephaestus.refraction` v1, `{"value"}`, optional | Reserved; no renderer reads it. Kept so it is not lost; a transmission design replaces it. |

**Custom parameters.** Flat materials have none: every value they have is a surface field. Material Graph parameter nodes (colour, float, texture, bool, vector, static switch) are interpreted by the editor's graph model and, since A4.5, lowered into `MaterialGraphIR` parameters when the graph compiles, so `parameters` is still empty in version 1. The type exists so that A4.5 and material instances (parent plus typed overrides by parameter name) share one representation.

### LowerMaterial

```cpp
UniversalMaterial LowerMaterial(const MaterialComponent& authored, std::vector<std::string>* diagnostics = nullptr);
UniversalMaterial LowerMaterialAsset(const MaterialAssetDocument& document, std::vector<std::string>* diagnostics = nullptr);
```

- **Pure and deterministic.** No I/O, no globals, no renderer. Extensions are sorted by id, the JSON it keeps is ordered by key, and diagnostics come in a fixed order. The same input gives an equal result (`operator==`), which the tests check for every material found.
- **Versioned.** The result carries its schema version and the source format version. A future version 2 lowering keeps version 1 behaviour for version 1 inputs.
- **Compatible.** For every material found (repository, benchmark project, s1val), raising the universal form back to the values Standard reads gives exactly the original values. A4.4 can therefore draw from the universal form with identical results.
- **Nothing is dropped silently.**
  - Unknown top-level keys are kept verbatim in `preserved`, with a diagnostic.
  - Authored `"extensions"` entries (`{"version": n, "required": b, "values": {...}}`, every key optional) become extensions. A malformed entry, an id that is not "namespace.name", or an entry that collides with an extension derived from a field is kept in `preserved["extensions"]`, with a diagnostic; the field wins a collision.
  - A texture enabled without a path is reported: the surface is drawn without it, as Standard does.
  - The graph is not copied. It stays in the authored document, and lowering marks the material as needing `standard.materialGraph`.
- **Format.** `"extensions"` is a new optional top-level key of `.hematerial`. Format version 1 is unchanged: older builds keep the key on resave, as they keep any unknown key, and the shared writer keeps it too.

### Caching and invalidation

- **Assets** are lowered by `MaterialAssetLibrary` when a file version is read: beside the values, at the same point, with the same revision. An unchanged asset is never lowered again. Diagnostics stay on the asset (`loweringDiagnostics`) and are not logged, so the runtime log is unchanged.
- **Records** (an entity's own copy) were not lowered in A4.3. Since A4.4 they are lowered transiently where Standard compiles them, in the I1 record cache rebuild, which runs only when `contentSync` changes (see A4.4).
- No new cache keyed by material is added. Invalidation stays with the two existing signals: the store revision (assets, built-ins, created record identities) and the record content stamp. The registry remains the only deduplicating GPU store.

### Requirements, extensions and compatibility

- **Features** (`MaterialFeature`, derived, never authored):
  - `BaseColorTexture`, `NormalMap`, `ScalarMaps`, `WorldAlignedUv`, `Emission` (colour and intensity both non-zero);
  - `Masked`, `Blended`, `Additive`;
  - `MaterialGraph`.
- **Required vs optional.** Required bits change what is visible, or its colour: coverage modes, the base colour texture, world-aligned coordinates, emission, graphs. Optional bits refine shading only: normal maps and scalar maps. A renderer may omit an optional feature and report the degradation. That policy belongs to A4.6; A4.3 only records the classification.
- **Renderer-specific capabilities** are named `"<renderer>.<capability>"` in `requirements.rendererSpecific`. Version 1 produces one: `standard.materialGraph`, for any material with a graph. The graph compiles to Standard GLSL (it replaces `material_surface.glsl` and may use screen-space derivatives or Standard's shading inputs). Its flat values are what other renderers would draw.
- **Extensions** are namespaced and versioned, and never change the surface's meaning.
  - An optional extension can be ignored by a renderer that does not know it.
  - A required one makes the material non-portable. A4.6 decides whether such a renderer refuses the material, substitutes it or reports it.
  - A renderer interprets an extension by id and version. An unknown version of a known id counts as unknown.
- **`Portable()`** is true when there is no renderer-specific capability and no required extension. Portable materials are the ones every renderer implementing version 1 can draw faithfully. Graph and custom-shader materials are distinguishable, because they are never portable. Arbitrary GLSL is not assumed to work in other rendering techniques.

**How future extensions preserve intent without coupling the surface to a renderer.**
- A capability that is portable in principle (clear coat, transmission, anisotropy, sheen) is added as a namespaced extension first: `hephaestus.clearcoat` v1, with its own units and defaults.
- When every renderer family implements it, it can move into a surface version 2. Lowering then maps the v1 extension onto the new fields.
- A capability only one renderer can provide uses that renderer's namespace (`standard.*`, `spectra.*`, `canvas.*`) and is optional unless the author marks it required.

**Fitness for the planned renderer families.**

| Family | What version 1 gives it |
|---|---|
| Standard Fidelity and Performance | Everything they draw today. Performance can omit optional features from the requirement bits. |
| Spectra Reference and Real-Time | Explicit units, colour spaces and coverage. A normal map needs a tangent frame from UV gradients per triangle (no screen-space derivatives at secondary hits). AO applies only to approximated indirect light, so a path tracer ignores it. `standard.materialGraph` marks what it cannot draw. |
| Canvas | Base colour, texture, coverage and emission; lit properties can be ignored. |

## Remaining architectural decisions

1. **Normal-map orientation.** Version 1 states the frame Standard uses: +Y along increasing V. Whether imported glTF normal maps match it depends on how the importer orients V. The orientation must be validated against a reference before Spectra.
2. **`MaterialComponent` versioning.** It is still versioned by the scene file, not by its own `formatVersion` (question 1 of A4.2).
3. **Record lowering point.** Decided in A4.4: transiently, in the record cache rebuild. Nothing is stored and no identity is created.
4. **Per-texture UV transforms and samplers.** These are absent from Standard and so from version 1. Adding them is a version 2 field, or a `hephaestus.uvTransform` extension first.
5. **Required/optional classification.** It is a first proposal; A4.6 confirms it against real fallbacks.
6. **Identity of graph previews and instances.** `Instance` and `Preview` kinds still have no producer. Instances need parameter overrides; since A4.5 graph parameters have stable references (node id, name, kind), but Standard still bakes their values, so overrides also need a per-material parameter block.

## A4.4: Standard Material Compiler

Since A4.4 every material the Standard renderer draws goes one way:

authored data → resolution → `UniversalMaterial` → `CompileStandardMaterial` → `MaterialUBO` → `RenderMaterialRegistry` → GPU.

The GPU layout, the shaders and the shading are unchanged. For every material, the compiled bytes are those the pre-A4.4 pack step produced, apart from one documented normalization (below). Measurements and validation are in [A4_4_REPORT.md](A4_4_REPORT.md).

### The compiler

`engine/Gfx/StandardMaterialCompiler.{h,cpp}` (in `HephaestusRuntime`, no Vulkan includes) owns everything about materials that is specific to Standard:

| Item | Where |
|---|---|
| `MaterialUBO`, the GPU layout (part of `kMaterialShaderInterfaceVersion`) | Moved from `EngineFrameRenderer.cpp`, unchanged |
| `CompileStandardMaterial(universal, program, textures, out)` | Fills one `MaterialUBO`. Returns false while a texture is still loading, so the I1 cache retries the slot |
| `StandardTextureSlots` | The renderer's texture slot table, behind two calls (`DefaultSlot`, `Slot(path, linear)`). Implemented by `EngineFrameRenderer::TextureSlotsAdapter` |
| `StandardBlendMode(coverage)`, `IsStandardTranslucent` | Standard's blend numbering: 0 opaque, 1 blend, 2 additive, 3 masked |
| `ApplyStandardParticleColor` | The per-particle colour and alpha a particle emitter applies to its compiled base material |
| `kStandardMaterialCompilerVersion` = 1 | Raised when the same universal material would compile differently. Compiled data is never stored outside a running renderer, so a renderer start rebuilds everything |

Pipelines, descriptors and texture loading stay in the renderer. `UniversalMaterial` holds none of them, and the compiler is the only code that turns its semantics into Standard data.

**Mapping.**
- Surface fields map one to one onto the `MaterialUBO` fields. Each map's texture slot comes from `Slot(path, colorSpace == Linear)`. A map is used only when its slot is not the fallback (it has loaded).
- `textureChannels` comes from each scalar map's read channel. **Normalization:** a scalar map that is not drawn reads no channel, so its bits are 0. Before A4.4 the authored channel of an unused map was copied. The shader reads the bits only when the map is used, so the image cannot change.
- `standard.environmentReflection` v1 `strength` gives `reflectionStrength`, 1 when absent. `hephaestus.refraction` v1 `value` gives the reserved `refraction` field. Any other extension is ignored by Standard and kept in the universal form.
- Coverage gives `blendMode`.
- A null material compiles to the defaults, as before.

**Pass routing reads compiled data.** Opaque, transparent and alpha-tested routing, the shadow skip for translucent casters, the masked shadow pipeline and the "all opaque" check all read `blendMode` from the compiled registry entry (`entryBlendMode`). They used to read `MaterialComponent` directly. Ray-traced instances read albedo and emission from the same entry. The probe GI bake reads the universal form. No pass reads `MaterialComponent` any more.

### Sources

Resolution is unchanged: the per-slot asset path, then the model's default for the slot, then the entity's own copy, then nothing. The preview ghost replaces all of them. The source decides where the universal form comes from:

| Source | Universal form | Identity |
|---|---|---|
| Material asset (slot path, model default, particle emitter material) | `Asset::universal`, lowered once per file version (A4.3) | The asset's, eager |
| Built-ins (preview ghost, camera gizmo) | Lowered once, when the built-in is created | Created with it |
| An entity's own copy (per-object properties, runtime changes in Play) | Lowered transiently in `buildMaterialData`, only when its cache slot rebuilds. Never stored | None created (lazy identities kept) |
| Material Graph override (shader override, Material Editor preview) | The record's or asset's form; the program is passed beside it | Requested by the override (A4.2 closeout) |
| Particles | The emitter asset's form, compiled once per emitter per frame; each particle applies `ApplyStandardParticleColor` to a copy | None |

`MaterialRef` carries `universal` beside `values`. It is set by the owner (assets, built-ins) and null for own copies.

**Per-object values become universal data without an identity or an asset.** Lowering is a pure function of the values, so a transient result is enough. Equal content still shares one registry entry through the registry's data hash. Content equality (registry dedup) and identity (`MaterialId`) stay separate, as in A4.2.

**Instances and previews.** No `Instance`-kind material exists yet; instances need A4.5's parameters. The Material Editor preview draws an asset through the override path and needs nothing new.

### Material Graph compatibility boundary

A4.4 does not compile graphs. The A4.5 boundary is:
- The graph stays in the authored document. Lowering marks the material `MaterialGraph` and `standard.materialGraph` (A4.3); its flat values are the portable fallback.
- Programs stay keyed by `MaterialId` and are compiled by the existing graph compiler into Standard GLSL.
- `CompileStandardMaterial` takes the program beside the universal form and fills `graphTextureSlots` from the program's texture list, as before. Parameters, operations, shader references and extension data are not dropped: they live in the document and the program, which A4.4 does not change.
- A4.5 replaces "graph → Standard GLSL" with "graph → portable form → each renderer". The compiler's program input is the seam.

### Compilation and invalidation

There is no new cache and no second registry. Compilation happens where the I1 cache built material data, and only when it did:

| Event | What is lowered | What is compiled |
|---|---|---|
| Unchanged frame | Nothing | Nothing (0 uploads) |
| Entity material edit, runtime change | That record's own copy | That record's slots |
| Asset edit or hot reload (`Reloaded`) | The asset, once, by the library | Every slot: the reload calls `Invalidate()` (epoch), as in I1. Own copies are lowered again during that rebuild |
| Asset graph program compiled (its `.hemshader` changes) | The asset, with the reload | Every slot (the asset's reload) |
| Model default change, graph override set or removed (shader override, Material Editor preview), project root change, a path resolving to another asset | Own copies in the rebuild | Every slot (epoch, unchanged from I1) |
| Texture finishes loading | Nothing | Slots that returned incomplete, on their retry |
| Compiler version change | Nothing | Everything, at renderer start |

Lowering an own copy costs about 0.03 µs for a plain material and about 0.7 µs for one with every map and extension (`StandardMaterialCompilerTests`, `HEPHAESTUS_MATERIAL_BENCH=1`). The cost matters only when every slot rebuilds (an epoch change). Per-material reload invalidation (A4.7) would remove the full rebuild.

### Migration

1. The compiler was added beside the old pack step. A temporary development switch (`HEPHAESTUS_MATERIAL_COMPILE_CHECK=1`) compiled every material both ways in the running editor and compared the bytes.
2. `StandardMaterialCompilerTests` compares the compiler with a frozen copy of the old pack step for every `.hematerial` in the repository and the benchmark projects, generated cases, and random values.
3. Consumers moved to compiled data, then the old pack step, the switch and the direct `MaterialComponent` reads were removed. One production compilation path remains.

### Out of A4.4

Graph lowering (A4.5), capability negotiation (A4.6), per-material reload invalidation (A4.7), cooking (A4.8), and any change to Standard's layout or shading.

## A4.5: universal Material Graphs

A graph material now compiles in two steps: authored graph → `LowerMaterialGraph` → `MaterialGraphIR` → Standard graph compiler (`GenerateMaterialShader(ir)`) → GLSL → glslang → `.hemshader`. The design, compatibility matrix and semantic contract are in [UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md). What it changes for this document:

- **Boundary with A4.4.** As planned in "Material Graph compatibility boundary" above, the program input of `CompileStandardMaterial` stays the seam. Programs are still keyed by `MaterialId` and fill `graphTextureSlots` from their texture list. Neither `UniversalMaterial` nor the compiled material layout changed.
- **Lowering of the material.** `LowerMaterialAsset` still marks graph materials `MaterialGraph` and `standard.materialGraph`, because Standard is the only renderer that draws them. The graph's portability, requirements, parameters and extensions are derived from the document by `LowerMaterialGraph` when it is compiled, and are not stored twice.
- **Invalidation.** Unchanged. An asset's program changes with its file version, whose reload already invalidates every cache (epoch). Per-material invalidation remains A4.7. In the Material Editor preview, a texture-only graph change now keeps its program and pipelines, and only the material's texture slots rebuild.

## A4.6: material compatibility and extensions

Whether a renderer can draw a material correctly, and if not what is responsible and what is drawn instead, is now decided by one evaluator, described in [MATERIAL_COMPATIBILITY_ARCHITECTURE.md](MATERIAL_COMPATIBILITY_ARCHITECTURE.md) ([report](A4_6_REPORT.md)). What it changes for this document:

- **Graph lowering replaces `standard.materialGraph`.** `LowerMaterialAsset` lowers a graph material's IR (`LoweredMaterialGraph`) and derives requirements from it: `MaterialGraph` required; `standard.glsl` renderer-specific for custom or unknown nodes; `graph.<node type>` or `graph.invalid` in the new `requirements.unsupported` for incomplete operations and graphs that do not lower. A graph of core nodes is portable. `Portable()` also requires `unsupported` to be empty.
- **Required/optional classification confirmed** (remaining decision 5). Required features without the capability are Unsupported unless the author chose a fallback. Optional ones are drawn without and reported (OptionalDisabled). Vertex colour counts as optional for flat materials.
- **Extension policy decided** (remaining decision on extensions above). A registry of `MaterialExtensionDescriptor` (namespaced id, versions, required renderer capabilities and material features, required and optional device features, `Ignore` or `Reject` fallback) decides what an unknown or uninterpretable extension means. Optional extensions are reported and drawn without; required ones are unsupported unless a fallback applies. Unknown extensions and keys are still preserved through load, edit and save.
- **Fallback.** New authored key `"compatibility": {"fallback": "none" | "surface" | "diagnostic"}` (`UniversalMaterial::fallback`; `IsMaterialAssetKey("compatibility")`). `DiagnosticMaterial()` is the documented diagnostic material. Grey is never substituted.
- **Ownership.** `MaterialAsset`, `UniversalMaterial`, the graph model and IR, the CPU evaluator, `CompiledMaterialShader` and compatibility form `HephaestusMaterialCore` (no Qt or Vulkan), which the runtime, the editor and packaging validation link.
- **Cache.** `MaterialAssetLibrary::Asset` keeps `graph` (the IR) and `compatibility`, evaluated once per file version and again only on `SetCompatibilityTarget`. Nothing runs per frame.

## A4.7: parameter blocks and selective invalidation

Parameter values are now separate from compiled programs, and a change rebuilds only what depends on it. The design is in [MATERIAL_PARAMETER_ARCHITECTURE.md](MATERIAL_PARAMETER_ARCHITECTURE.md) ([report](A4_7_REPORT.md)). What it changes for this document:

- **Parameters are declared.** `UniversalMaterial::parameters` is filled from the graph IR (`GraphMaterialParameters`). Each entry has a name, type, value, the declaring node's stable id, and `compileTime` (Static Switch). It has no renderer offsets.
- **The program seam.** `CompileStandardMaterial(..., graphParameterBase)` writes the material's block base into `MaterialUBO::graphParameterBase`, which took over a padding word, so the layout size is unchanged. `StandardGraphParameterValues` gives the block's values, taken from the universal material by node.
- **Programs are shared.** Programs are no longer owned per `MaterialId`: a material's binding points at a shared `GraphProgram` keyed by program identity, so equal graphs share pipelines. A reload that keeps its program keeps its pipelines.
- **Invalidation replaces the epoch for reloads.** The rows of the invalidation table above that said "Every slot (the asset's reload)" and "graph override set or removed" now rebuild only the records using that material (`InvalidateMaterial`) or that entity (`InvalidateRecord`). The global epoch remains for project root changes, a path resolving to another asset, model default changes and the cache-off switch.
- **`vkDeviceWaitIdle` on a compiled-shader reload is gone.** Pipelines whose last program user goes are destroyed after `MAX_FRAMES_IN_FLIGHT` frames.
- **Compatibility** is re-evaluated on reload only when `CompatibilityInputKey` changes. Value edits keep the result.

## A4.8: material cooking and A4 closeout

Packaging now cooks Standard's representation of each material instead of copying the editor's files: each graph program once (`shaders/materials/*.hemprogram`), each material's `.hemshader` as bindings only, no shader compiler sources, no unused programs. The authored `.hematerial` (graph, extensions, universal semantics) is packaged unchanged, so later renderers cook from the same source. The game links no shader compiler. Design: [MATERIAL_COOKING_ARCHITECTURE.md](MATERIAL_COOKING_ARCHITECTURE.md); report: [A4_8_REPORT.md](A4_8_REPORT.md); A4 review: [UNIVERSAL_MATERIAL_SYSTEM_FINAL_REVIEW.md](UNIVERSAL_MATERIAL_SYSTEM_FINAL_REVIEW.md).
