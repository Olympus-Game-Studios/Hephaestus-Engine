# Universal materials and shaders (A4): A4.1 and A4.2

Recorded 2026-12-21. A4 starts from the I1 baseline ([RENDERING_FOUNDATION_REVIEW.md](RENDERING_FOUNDATION_REVIEW.md)). This document covers the two prerequisites from the [readiness review](UNIVERSAL_MATERIAL_READINESS_REVIEW.md), which are now implemented:
- **A4.1:** one material reader.
- **A4.2:** a material identity that is not a component pointer.

It also covers the render scene synchronization investigation the brief asked for before any identity change, and proposes the interfaces for A4.3. Measurements and validation are in [A4_1_2_REPORT.md](A4_1_2_REPORT.md).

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

**Material Graph data.** The reader keeps the `graph` object in the document. The editor's graph model (`MaterialEditor::Graph`, in `HephaestusEditorCore`) interprets nodes and links. The runtime never needs it, because packaged games draw a graph through its compiled `.hemshader`. Moving graph lowering out of the editor library is A4.5.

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
| `ObjectOverride` | `RenderScene`: one id per record that has its own `MaterialComponent` copy | The record |
| `Runtime` | The renderer's built-in materials (placement ghost, editor camera mesh) | Static values |
| `Instance` | None yet. A4.3 defines parent plus typed overrides; the store already records a parent. | |
| `Preview` | None yet. The Material Graph preview draws an entity in its own preview engine, so its material is an `ObjectOverride` in that renderer's store. | |

A shader override is not a separate identity. A Material Graph preview's compiled program is attached to its entity's `ObjectOverride` identity: the renderer maps that id to the program each frame (`m_frameMaterialOverrides`). The values are the entity's own; only the program differs.

### Rules

- **What an id never depends on:** the address of a component or copy, Vulkan handles, registry entry numbers, or render scene slots. The values live with their owner, and the store keeps a borrowed pointer that the owner updates through `Changed` when they move.
- **Lifetime and ownership.** The owner creates an id, keeps the values alive and destroys the id:
  - the library destroys asset ids in `Clear` (renderer shutdown) or its destructor;
  - a record destroys its id when the entity's material is removed, when the record is destroyed, when the scene resets or switches, and when the render scene is destroyed.
- **Shared store.** The store is held by `std::shared_ptr`. The renderer owns it, and each render scene keeps it alive while it holds ids in it. That makes destruction order between a host's renderer and its render scene irrelevant.
- **Reuse.** A destroyed index is reused with the next generation, so a stale id never names another material. Generation 0 means "no material".
- **Invalidation.** Each id has a revision. Revisions come from one store-wide counter, so they are never 0 and never repeated. `Changed` advances it: the library calls it on hot reload, a record calls it when the entity's material changes.
- **Identity is not content.** Two entities with equal values have two identities, and so do two asset files with equal values. Editing one never changes the other. The registry still deduplicates their GPU data by value, so they share one entry and one instanced batch.
- **Switching stores** (a render scene synchronized with another renderer's store) gives every record a new id in the new store and returns the old ids.
- **No store** (the probe-bake extraction, verify mode): records keep their values without an identity. The renderer builds such values per record and never shares them by id.

### Integration

| Area | Change |
|---|---|
| Shared render scene | `RenderObject::materialId` (8 bytes). `RenderSceneSyncOptions::materials` names the store. `CompareWithFreshExtraction` synchronizes its fresh copy without a store, so verify mode adds no ids. |
| Asset management | `MaterialAssetLibrary` (`engine/Material`) owns loaded assets: path resolution, file-time checks (the material and its `.hemshader`), reading through the shared reader, reloading in place. An asset keeps its id across reloads and when its file is deleted (bounded retention, as before), until `Clear`. Unreadable files are reported once per file version. |
| I1 registry and record cache | `RenderMaterialSource::ResolveSlot` returns a `MaterialRef` (id plus values). `RenderMaterialCache::Slot` gains the id. The shared-entry map is keyed by `MaterialId`, and an entry is rebuilt when its material's revision changes as well as on the epoch. The registry, change log, GPU copies and per-record invalidation keys are unchanged. |
| Renderer | The asset cache, the failed-file map and the renderer's own parse are gone. Compiled programs are owned by a map keyed by `MaterialId`, and Material Graph preview overrides are keyed by the record's identity. `buildMaterialData` and the pipeline lookup take ids. |
| Scene loading | Records created at activation each get an id from a vector push. No file or registry work is added. |
| Hot reload | The library reports `Reloaded`: same id, new revision. The renderer invalidates its cache and rereads the program, as before. |
| Instancing | Unchanged: batch keys use registry entries, which are shared by value. |
| Material overrides | Slot paths resolve to asset ids, and an entity's own material to its `ObjectOverride` id. |
| Editor undo and redo | Undo restores component values, which is a new revision of the same identity. Undoing a deletion recreates the entity and so gives it a new identity. Whole-scene snapshots recreate records and therefore identities. |
| Material Graph preview | The preview engine's renderer has its own store. The preview entity's override program is keyed by its `ObjectOverride` id. |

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

A4b and A4c were reverted: they cost code and measured nothing. The proposed fix, lazy record identities, is open question 4 below. It is not implemented, pending review.

## Proposed interfaces for A4.3 (for review, not implemented)

The universal representation describes what a material means, independently of any renderer. Its first content is exactly what the Standard renderer draws today, with the conventions below made explicit. That allows A4.4 to move the Standard path onto it pixel-identically.

### Conventions, as the Standard renderer implements them today

| Property | Meaning, units and range | Today's Standard implementation |
|---|---|---|
| Base colour | Linear reflectance, 0–1 per channel. Texture is sRGB-encoded, decoded on sampling; texture × factor × vertex colour. | `albedo` × texture.rgb × `fragColor`; albedo textures sampled through an sRGB view |
| Metallic | 0 dielectric to 1 metal; factor × texture channel | `metallic` × channel |
| Roughness | Perceptual roughness 0–1; GGX alpha = roughness²; factor × texture channel | Clamped to 0.04–1 when shading |
| Specular | Dielectric reflectance scale 0–1: F0 = 0.08 × specular (0.5 gives 0.04) | As stated |
| Normal | Tangent-space map, sampled linear, unpacked as ×2−1. Frame from UV gradients: +X follows +U, +Y follows +V. | Screen-space derivative frame; meshes carry no tangents |
| Ambient occlusion | 0–1, applied to approximated indirect light only (ambient, probes, environment specular), never to direct light. Factor × texture channel. | As stated |
| Emission | Linear radiance: colour × intensity, added after lighting | `emissive` × `emissiveStrength` |
| Coverage | Opaque; masked (binary, cutoff = `opacityMask` against texture alpha × opacity); blended (`opacity`); additive | `blendMode` |
| UV source | Mesh UV 0, or world-aligned planar projection in metres per repeat (`worldTextureScale`) | `useWorldAlignedTexture` |
| Environment reflection strength | Standard-only artistic multiplier on environment specular | Becomes a Standard extension |
| Refraction | Reserved: unused by every renderer | Not carried until transmission is designed |

### Types (engine/Material, renderer-independent)

```cpp
enum class MaterialColorSpace : uint8_t { Srgb, Linear };
enum class MaterialUvSource : uint8_t { Mesh0, WorldPlanar };
struct MaterialTexture {           // a texture reference and how it is read
    std::string path;              // portable asset key
    MaterialColorSpace colorSpace;
    uint8_t channel = 0;           // scalar maps: 0 R .. 3 A
};
enum class MaterialCoverage : uint8_t { Opaque, Masked, Blended, Additive };

struct UniversalSurface {          // schema version 1: today's Standard semantics, made explicit
    Float3 baseColor{1, 1, 1};     std::optional<MaterialTexture> baseColorTexture;
    float metallic = 0;            std::optional<MaterialTexture> metallicTexture;
    float roughness = 0.5f;        std::optional<MaterialTexture> roughnessTexture;
    float specular = 0.5f;
    std::optional<MaterialTexture> normalTexture;
    float occlusion = 1;           std::optional<MaterialTexture> occlusionTexture;
    Float3 emissionColor{0, 0, 0}; float emissionIntensity = 0;
    MaterialCoverage coverage = MaterialCoverage::Opaque;
    float opacity = 1, alphaCutoff = 1;
    MaterialUvSource uvSource = MaterialUvSource::Mesh0; float worldUvScale = 1;
};

struct MaterialExtension {         // namespaced, versioned, with defaults; never changes the surface's meaning
    std::string id;                // "standard.environmentReflection"
    uint32_t version = 1;
    nlohmann::json values;
};

enum class MaterialFeature : uint32_t {    // bits: what evaluating the material needs
    BaseColorTexture = 1u << 0, NormalMap = 1u << 1, ScalarMaps = 1u << 2, WorldPlanarUv = 1u << 3,
    Masked = 1u << 4, Blended = 1u << 5, Emission = 1u << 6,
    CompiledGraph = 1u << 16, ScreenSpaceDerivatives = 1u << 17,   // raster-only today
};

struct UniversalMaterial {
    UniversalSurface surface;
    std::vector<MaterialExtension> extensions;
    uint32_t features = 0;          // derived when lowering, never authored
    // A4.5: lowered graph expression (typed DAG); absent for flat materials
};

/// Authored -> universal. Pure, deterministic, no I/O; diagnostics for anything it cannot represent.
UniversalMaterial LowerMaterial(const MaterialComponent& authored, std::vector<std::string>& diagnostics);
```

### Where it plugs in

- **`MaterialStore`** keeps identity and revision, unchanged. An owner keeps the universal representation instead of a `MaterialComponent`: the library per asset, a record per object override. `MaterialComponent` stays the ECS authoring component and the scene file format. A record lowers it when it changes, which happens only on `contentSync`, so the cost stays off unchanged frames.
- **A4.4: Standard compiler.** `RenderMaterialSource::BuildData` becomes the Standard compiler's pack step: universal to `MaterialUBO`. The registry, per-record cache and GPU copies stay exactly as I1 left them. Standard Fidelity and Performance share this compiler; Performance can omit features through the capability bits.
- **A4.6: capabilities.** Each renderer family declares the `MaterialFeature` bits it can evaluate faithfully, plus fallbacks. Comparing them with a material's `features` gives the compatibility diagnostics. For example, `NormalMap` on Spectra needs vertex tangents or ray differentials instead of `ScreenSpaceDerivatives`.
- **A4.7: revisions per material.** With revisions available, an asset reload can invalidate only the records that use that asset (cache slots record the ids they used) instead of advancing the global epoch.

Open questions for review:
1. Should `MaterialComponent` (scene and prefab format) gain `formatVersion` too, or stay versioned by the scene file?
2. Should the Standard-only `reflectionStrength` become an extension now (A4.3) or when a second renderer exists?
3. Should the planar world-UV projection stay a universal UV source? It is well defined in metres and portable.
4. **Lazy record identities.** A record's own material copy is always built with the record and never shared by id. Its identity is read only to find a shader override (a Material Graph preview) and the program of a translucent draw. Creating `ObjectOverride` ids only when one of those needs them would remove the 3–4% CPU and sync cost measured above (the A4d build shows the numbers). Ids would still be stable from first use, with the same lifetime rules. The cost is a `RenderScene` call that creates the id on first request. Should A4 adopt it before A4.3?
