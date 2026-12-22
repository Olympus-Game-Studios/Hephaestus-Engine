# Universal material readiness review (before A4)

Recorded 2026-12-21 against the working tree at the end of I1 (uncommitted on top of `ea15a53`). This answers one question: can A4 (Universal Materials and Shaders, roadmap R3) start on the current architecture, and what must be settled first. It reviews code, not plans. File references are to the current tree. The performance and visual baseline A4 must preserve is in [RENDERING_CUMULATIVE_BENCHMARKS.md](RENDERING_CUMULATIVE_BENCHMARKS.md) and [RENDERING_FOUNDATION_REVIEW.md](RENDERING_FOUNDATION_REVIEW.md).

## Verdict

**A4 can start.** None of the open scalability items (I4, SF1, SF2, static shadow caching, L1–L3 mesh lifetime, incremental sync) touches the material contract, and the Persistent Material Registry already separates "which material does this record draw" from "how does the renderer pack it". Two items must be **A4's first step, not deferred inside it**:

1. **One renderer-independent material asset model and reader.** Today there are two `.hematerial` readers that do not read the same thing (details below).
2. **A material identity that is not a `MaterialComponent*`.** The record cache, the shared-material map and the compiled-program map are all keyed by the address of an ECS authoring struct.

Status: P1 and P2 were implemented as A4.1 and A4.2 (approved); see [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md) and [A4_1_2_REPORT.md](A4_1_2_REPORT.md). A4.3 (the universal representation) followed; see [A4_3_REPORT.md](A4_3_REPORT.md).

Both are small relative to A4 and both are prerequisites for every later A4 item (capabilities, reflection, Spectra). Everything else listed below is A4 scope, not a precondition.

## How materials work today

| Stage | Where | What it holds |
|---|---|---|
| Authored data | `MaterialComponent` (`engine/Scene/Components.h:650`) | PBR scalars, five optional texture paths and flags, ORM channel selectors, world-aligned mapping, blend mode, `refraction` (reserved, unused) |
| Asset file | `.hematerial` JSON | The scalars and paths above, plus an optional node graph (`nodes`, `links`) |
| Editor reader/writer | `MaterialAssetSerializer` (`engine/UI/MaterialEditor`, library `HephaestusEditorCore`) | Graph and legacy PBR (`LoadMaterialAssetCompat`, `BuildMinimalGraphFromLegacyPbr`) |
| Graph evaluation | `MaterialGraphEvaluator::EvaluateGraph` (editor) | Flattens a graph into a `MaterialComponent` when it can; `GraphNeedsCompiledShader` decides when it cannot |
| Graph shader | `MaterialShaderGenerator` + `MaterialShaderCompiler` (editor, glslang) | GLSL inserted into a copy of `shaders/triangle.frag`, compiled to SPIR-V (raster and a ray-query variant) |
| Compiled product | `CompiledMaterialShader` (`engine/Assets`, runtime) → `<name>.hemshader` | `kMaterialShaderInterfaceVersion = 1`, source hash, texture list, two SPIR-V blobs |
| Runtime reader | `EngineFrameRenderer::loadMaterialFromPath` (`engine/Gfx/EngineFrameRenderer.cpp:4078`, parse at 4133, "standalone, no MaterialEditor dependency") | Reads only the flattened scalars and paths; loads the `.hemshader` beside it; polls both files' timestamps |
| GPU layout | `MaterialUBO` (`EngineFrameRenderer.cpp:48`, 208 bytes, `graphTextureSlots[16]` at offset 144) | Built by the renderer's `RenderMaterialSource::BuildData` |
| Persistent storage | `RenderMaterialRegistry` / `RenderMaterialCache` (`engine/Render`, GPU-free) | Deduplicated entries, refcounted dense ids, change log; per-record resolved slots `{material*, entry, program}` |
| Probe GI and RT | `ProbeTraceInstance` (`engine/Gfx/ProbeRayTracer.h`) | Albedo and emissive per instance only; no textures, graph or roughness at secondary hits |
| Packaging | `PackageStager` (`engine/Build`) | Copies the whole `assets/` tree and every built-in `.spv`; no reachability-based cooking |

## Readiness by capability

| Capability the brief asks about | Current state | Gap | Readiness |
|---|---|---|---|
| Renderer-independent material semantics | The semantics are the fields of `MaterialComponent`, an ECS component, interpreted by the Standard renderer's `BuildData` and by `triangle.frag`. Units, colour space and ranges are implicit. | No typed description of what each property means independent of the raster shader. | **Partial.** The field set is small and stable; it can be lifted into a versioned description without changing behaviour. |
| A universal material representation | Two representations: flattened PBR (what the runtime reads) and the graph (editor only). The runtime never sees the graph, only its compiled raster SPIR-V. | Graph semantics are lost at compile time; Spectra or any other renderer cannot evaluate a graph material except by running the raster fragment shader. | **Missing.** This is A4's core work (typed expression graph, roadmap R3 A). |
| Renderer-specific material compilation | Exists for one target: graph → GLSL template → SPIR-V, editor-only. Built-in materials use the fixed `triangle.frag` path. | Compilation is a text template over one shader; no target abstraction; generator lives in `engine/UI/MaterialEditor`, which reads as UI although the library is Qt-free. | **Partial.** The compiled-product file format and interface version are the right shape to extend. |
| Material capability declarations | None. A graph either flattens or needs a compiled shader (`GraphNeedsCompiledShader`). Compatibility is tested for asset round trips and migration (`MaterialCompatibilityTests`) and node support (`MaterialNodeSupportTests`), not per renderer. | No per-target capability model, no declared required attributes (UVs, tangents), no fallback policy. | **Missing.** |
| Persistent material storage | **Done in I1.** Registry and record cache, invalidated by record content, an epoch (asset reload, path change, graph compile, project root) and a texture retry. | Keyed by `MaterialComponent*` (see prerequisite 2). One registry per renderer, one layout. | **Ready**, with the identity change. |
| Shader reflection and parameter binding | None. `MaterialUBO` offsets are mirrored by hand in GLSL (`static_assert(offsetof(MaterialUBO, graphTextureSlots) == 144)` is the only guard). Push-constant layouts are commented. No SPIR-V reflection library is vendored (`extern/` has none). | Layout drift is caught only by visual tests. | **Missing.** Needed before more than one GPU layout exists. |
| Renderer-specific extensions | Material shader interface v1 lets a graph replace the surface function of `triangle.frag`. No extension namespace in the asset. | No typed, namespaced extension fields with versions and defaults. | **Missing** (A4 or later). |
| Compatibility and fallback diagnostics | A `.hemshader` with another interface version is ignored with a log line and the material draws with the standard surface; a failed pipeline build logs and falls back; registry overflow is counted (`materialOverflow`). | Fallbacks are logged, not reported per asset and target; no cook-time error. | **Partial.** The fallback paths exist; the reporting does not. |
| Selective shader and asset cooking | Not present: packaging copies all assets and all built-in shaders. `.hemshader` is precompiled in the editor, so packaged games need no compiler. | No reachability closure, no per-target variants, no dedup of identical outputs. | **Missing** (roadmap R7 closure reports). Not an A4 prerequisite. |
| Future Spectra material evaluation | The RT path (probe tracing, ray-traced shadows) knows albedo and emissive per instance. Graph materials have a ray-query raster variant only. | No hit-time material evaluation, no closure/BSDF definitions, no texture access at secondary hits. | **Missing**, as expected. A4 must not close this door (see below). |

## The Persistent Material Registry: what becomes shared and what stays per renderer

The registry was written GPU-free and layout-agnostic (`Reset(entrySize, defaultData)`, opaque bytes, `RenderMaterialSource` supplies them). That boundary is the right one for A4 with one change: the record cache currently mixes renderer-independent and renderer-specific state in one `Slot`.

| Part | Today | A4 target |
|---|---|---|
| Material identity and version | `const MaterialComponent*` (record copy, asset cache entry or built-in) | **Shared.** A handle for "material asset + instance overrides + revision", owned by a renderer-independent material store in the runtime library. |
| Record → material resolution (`RenderMaterialCache`, keyed by record generation, `contentSync`, epoch, retry) | Shared mechanism, renderer-supplied resolver | **Shared.** Resolves records to material handles once; every renderer reads it. |
| Change tracking | Epoch for "some source changed", per-record `contentSync`, 500 ms file-time recheck | **Shared.** Per-material revisions instead of a global epoch where possible, so editing one material does not rebuild every record. |
| Dedup, refcounted dense ids, change log (`RenderMaterialRegistry`) | One instance, entry = `MaterialUBO` | **Shared code, one instance per GPU layout.** The class needs no change; each renderer (and each layout within a renderer, if A4 introduces several) owns its own instance. |
| Entry layout and packing (`MaterialUBO`, `BuildData`, texture slot indices) | Standard renderer | **Renderer-specific.** Standard packs raster parameters; Spectra would pack closure parameters and texture handles for hit evaluation. They need not match. |
| Programs and pipelines (`Slot::program`, `m_materialShaderPrograms`, surface pipelines) | Standard renderer, keyed by `MaterialComponent*` | **Renderer-specific**, keyed by the shared material handle plus target. |
| GPU copies (one dynamic UBO per swapchain image, incremental upload) | Standard renderer | **Renderer-specific.** |
| Draw ordering (`DrawMaterialOrder`) | Standard renderer, first use in frame | **Renderer-specific.** Never order by registry id (I1 measured +15% main-pass GPU when it did). |

So: Standard and Spectra share **material meaning, authored values, identity, resolution and change tracking**; they do **not** share entry layouts, programs or GPU buffers. Splitting `RenderMaterialCache::Slot` into a shared half (material handle, revision) and a per-renderer half (registry entry, program) is the concrete refactor. It is mechanical and keeps I1's guarantees; the parity harness from I1 (cache off vs on, 96/96 identical) applies unchanged.

## Prerequisites

### Must be done first in A4 (block the rest of A4)

| # | Item | Why it blocks | Size |
|---|---|---|---|
| P1 | **One material asset model and reader in the runtime library** (`engine/Assets` or a new `engine/Material`), used by the editor, the renderer and packaging. Remove the renderer's own JSON parse at `EngineFrameRenderer.cpp:4133`. | The editor reader understands graphs; the renderer reader understands only flattened PBR. Any universal representation must be read once, by code that both hosts and every renderer share. It also moves file parsing and timestamp polling out of the renderer. | M |
| P2 | **Material identity independent of `MaterialComponent*`** in `RenderMaterialCache`, the shared-material map and `m_materialShaderPrograms`. | Every A4 feature (instances, overrides, per-target programs, capability reports) needs a stable key that survives reloads and is not an ECS struct address. | M |

### Should be decided in A4's design (not blocking its start)

- **Where compilation lives.** Move graph lowering and generation out of `engine/UI/MaterialEditor` into a Qt-free, renderer-independent library that the editor and a cook step both link. glslang stays editor/cook-only.
- **Reflection before a second layout.** Add SPIR-V reflection (or a generated host manifest checked against reflection) before introducing any layout other than `MaterialUBO`; today a mismatch is caught only by captures.
- **Hot reload through the asset system.** Reloading a compiled material shader currently calls `vkDeviceWaitIdle` before destroying the old pipelines (`loadMaterialFromPath`). A4 should retire old pipelines through frame retirement, as meshes already are.
- **Texture binding model.** `graphTextureSlots[16]` is a fixed per-material limit and textures are indices into the renderer's slot table; descriptor indexing is supported by the device but not enabled. Decide whether A4 enables it (bindless) before designing parameter blocks.
- **Particles and translucency.** Particles still draw per object and are capped at 768 draws (`shortcut:` note at `EngineFrameRenderer.cpp:5120`); translucent draws are per object. Both read materials through the cache today, so A4 does not need to change them, but the cap should be removed (I3) before particle materials gain features.

### Not prerequisites

I4 (cached shadow caster items), I4 B (front-to-back order), SF1 (tall casters), SF2 (several shadowed suns), static shadow caching, L1–L3 (mesh handle generations, residency, handle ownership), incremental render-scene sync and cross-vendor validation. None changes how materials are identified, resolved or packed. Their priorities are in [RENDERING_FOUNDATION_REVIEW.md](RENDERING_FOUNDATION_REVIEW.md#remaining-technical-debt).

## What A4 must preserve

- **Visual baseline:** the I1 captures (editor waypoints, sweep, stepped Play, RT scenes) and the material edit sequence from I1. Every A4 step that does not intend to change shading should be pixel-identical to I1, as A3–I1 were to their predecessors.
- **Performance baseline:** unchanged frames upload 0 material bytes and resolve 0 records; material work on an unchanged 50k-object frame is about 0.002 ms. A4 parameter edits must reach the registry through the record or material revision, not a per-frame rebuild.
- **The registry contract:** opaque fixed-size entries, ids reused only after every GPU copy has passed the frame that freed them, no fixed capacity.
- **Compatibility:** v1 `.hemshader` files and existing `.hematerial` files load unchanged (the roadmap's "no destructive resave").
- **The comparison switches** (`renderer.set_material_cache`, `HEPHAESTUS_MATERIAL_CACHE`) until A4's own parity harness replaces them.

## Not closing the door on Spectra

A4 does not need to implement hit-time evaluation, but three choices would make it expensive later:

1. Making the GLSL fragment template the material's source of truth. Lowering should produce a target-neutral typed description first, and the raster shader second.
2. Packing Spectra-relevant properties (roughness, transmission, IOR, textures) only into the raster UBO. The shared material store should keep authored values; each renderer packs its own.
3. Letting compiled raster variants stand in for capability checks. A material that only works because of screen-space derivatives or raster-only inputs should be flagged at lowering time, per the tiers in [UNIVERSAL_MATERIAL_AND_SHADER_SYSTEM.md](UNIVERSAL_MATERIAL_AND_SHADER_SYSTEM.md).
