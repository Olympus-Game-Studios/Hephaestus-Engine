# A4.4 report: Standard Material Compiler

Recorded 2026-12-22 on the working tree (uncommitted, on top of `1d192b9`, with the A4.2 closeout and A4.3). Design: "A4.4: Standard Material Compiler" in [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md). Earlier reports: [A4_1_2_REPORT.md](A4_1_2_REPORT.md), [A4_3_REPORT.md](A4_3_REPORT.md).

Hardware: RTX 4090 (driver 621.47), i9-13900KF, Windows 11. Driver and clock settings were not changed. No AMD or Intel GPU was available, so the cross-vendor release gate is still open.

Builds compared:

| Label | What it is |
|---|---|
| I1 | Snapshot of the I1 milestone (`build/rendering-baseline/i1-editor`) |
| a43 | Lazy identities plus A4.3, as approved (`a43-editor`) |
| a44 | Final working tree (`a44-editor`, the same binary as `windows-release/Release`) |

Data: `build/rendering-baseline/a44/`.

## 1. Implementation summary

- **New:** `engine/Gfx/StandardMaterialCompiler.{h,cpp}` (in `HephaestusRuntime`, no Vulkan). `CompileStandardMaterial(const UniversalMaterial*, const CompiledMaterialShader* program, StandardTextureSlots&, MaterialUBO&)` is now the only producer of Standard's material data. `MaterialUBO` moved there unchanged, with Standard's blend numbering (`StandardBlendMode`, `IsStandardTranslucent`), the particle colour step (`ApplyStandardParticleColor`) and `kStandardMaterialCompilerVersion`.
- **`MaterialRef`** gained `universal`. Assets pass `Asset::universal` (lowered by the library, A4.3). Built-ins lower once when created. An entity's own copy is lowered transiently in `buildMaterialData` when its cache slot rebuilds.
- **Consumers moved to compiled data.**
  - Main pass routing (opaque, alpha-tested, translucent), the translucent pipeline choice, shadow caster routing (translucent skip, masked pipeline) and the "all opaque" check read `blendMode` from the registry entry (`entryBlendMode`).
  - Ray-traced instances read albedo and emission from the entry.
  - The probe GI bake reads the universal form.
  - Particles compile the emitter's material once per emitter per frame and apply the particle colour to a copy.
  - `TranslucentDraw` keeps a blend mode instead of a `MaterialComponent*`.
- **Not changed:** GPU layout, shaders, pipelines, descriptors, draw order, batching keys, the registry, the record cache and its invalidation, `UniversalMaterial` semantics. One small change to `UniversalMaterial`: `preserved` defaults to null instead of an empty JSON object, so lowering a plain material allocates nothing. Its meaning and the tests are unchanged.
- **Files:** `StandardMaterialCompiler.{h,cpp}` and `StandardMaterialCompilerTests.cpp` are new. Changed: `EngineFrameRenderer.{h,cpp}`, `MaterialStore.h`, `UniversalMaterial.h`, `RenderMaterialRegistryTests.cpp`, `CMakeLists.txt`.

## 2. Compiler architecture

```
authored (MaterialComponent, .hematerial)
   │ resolution: slot path → model default → own copy (EngineFrameRenderer::resolveMaterialForSlot, unchanged)
   ▼
MaterialRef {id, values, universal}
   │ universal: kept by the owner (asset, built-in) or LowerMaterial(values) on a cache slot rebuild
   ▼
CompileStandardMaterial(universal, program, texture slots) ─► MaterialUBO
   │ only when the I1 record cache rebuilds a slot
   ▼
RenderMaterialRegistry (dedup by bytes, refcounts, change log) ─► GPU (incremental upload, frames in flight)
```

- **Shared and Standard data stay apart.** `UniversalMaterial` holds no slot, layout or pipeline. The compiler holds everything Standard-specific about materials. Pipelines and descriptors stay in the renderer. Texture slots are reached through `StandardTextureSlots`, which the renderer implements (`TextureSlotsAdapter`), so the compiler links no Vulkan and is tested without a GPU.
- **Mapping.** Surface fields map one to one. `standard.environmentReflection` sets `reflectionStrength`, and `hephaestus.refraction` sets the reserved `refraction` field. Unknown extensions are ignored by Standard and kept in the universal form. Coverage gives `blendMode`. The program's texture list fills `graphTextureSlots`.
- **One normalization.** The channel bits of a scalar map that is not drawn are 0. Before A4.4 the authored channel was copied. The shader reads the bits only when the map is drawn, so the image cannot change. The effect is that materials differing only in an unused channel now share a registry entry. No measured scene had any.
- **Graph boundary (A4.5).** Graphs stay in the document, programs stay keyed by `MaterialId`, and the compiler takes the program beside the universal form. Lowering marks graph materials `standard.materialGraph` and non-portable (A4.3).

## 3. Source coverage

| Source | Universal form | Identity | Verified by |
|---|---|---|---|
| Material asset (slot path) | `Asset::universal`, once per file version | Asset's | Parity scenes, edits (asset edit, hot reload) |
| Model default material | Same (an asset) | Asset's | Parity scenes with model defaults (MultiMaterialRuntimeTest, Animated) |
| Per-object properties (own copy) | Transient lowering on slot rebuild | None created | Vis/Outdoor/Indoor scenes, entity edits, registry test |
| Runtime changes in Play | Same as own copy | None created | Stepped Play parity, lifecycle Play cycles |
| Built-ins (preview ghost, camera gizmo) | Lowered once at creation | Built-in's | Picking and outline captures, editor views |
| Shader override / Material Editor preview | Asset's or record's, with the program | Requested by the override | Material Editor preview capture |
| Particles | Emitter asset's, compiled per emitter per frame | None | Particle captures (alpha-blend, masked, additive emitters) |
| Instances | No producer yet (needs A4.5 parameters) | — | — |

- **Precedence is unchanged:** resolution is the same code, and A4.4 only changes what happens after it.
- **Per-object values do not allocate identities or duplicate assets.** Lowering is pure, so a transient result is enough; equal content still deduplicates in the registry. Measured identities equal A4.3's in every scene (section 7).

## 4. Compilation and invalidation lifecycle

Compilation happens exactly where the I1 cache built material data, and only then. There is no new cache, registry or revision:

| Event | Lowered | Compiled |
|---|---|---|
| Unchanged frame | nothing | nothing; 0 uploads |
| Entity material edit, runtime change | that copy | that record's slots |
| Asset edit, hot reload | the asset, by the library | every slot (the reload's epoch, as in I1); own copies are lowered again during it |
| Asset graph program changed | the asset, with the reload | every slot |
| Graph override set or removed, model default changed, project root changed, a path resolving to another asset | own copies, in the rebuild | every slot (epoch, unchanged from I1) |
| Texture finishes loading | nothing | slots that returned incomplete, on their 0.5 s retry |
| Compiler version raised | nothing | everything, at renderer start |

`RenderMaterialRegistryTests` (`TestStandardCompilation`, GPU-free) checks this with counting sources:
- the first frame lowers 50 own copies and compiles 51 slots;
- unchanged frames lower and compile nothing and log no registry change;
- an edit lowers and compiles once;
- a hot reload plus invalidation re-lowers the 50 copies (the full rebuild documented above);
- a program attach fills graph slots;
- a late texture stays incomplete without per-frame retries and compiles after `Retry`;
- every slot's entry equals a fresh compile;
- a scene switch keeps only the default and the retained asset entry.

## 5. Legacy equivalence results

The old pack step was kept during migration and compared byte for byte with the compiler. The normalization in section 2 was applied to the old output before comparing.

| Comparison | Scope | Result |
|---|---|---|
| `StandardMaterialCompilerTests` `LegacyEquivalence` (frozen copy of the old packer) | Every `.hematerial` in the repository, the benchmark project and the S1 validation project, each with and without a graph program; generated cases; 4,000 random value sets | **9,032 materials identical, 0 failed** |
| Running editor, `HEPHAESTUS_MATERIAL_COMPILE_CHECK=1` (temporary): every compile also ran the old packer | 21 parity scenes with the cache off and on, stepped Play of Animated and Mixed_5000 | **8,388,608 compiles compared, 0 mismatches** (first counter print past the total) |
| Same | The edit sequence (asset edit, hot reload, masked cutoff, create, assign, trash, entity edits) | 262,144 compared, 0 mismatches |
| Same | Material Editor preview of a compiled graph (S1Preview) | 2 compared, 0 mismatches |

The check was rerun on the optimized final compiler with the same result, before the old code was removed. Investigated discrepancies:
- The channel bits of unused maps: documented and normalized.
- Before the optimization, lowering cost (section 7), not data.

There were no other discrepancies.

## 6. Removed legacy code

- The pack body of `EngineFrameRenderer::buildMaterialData` (field-by-field copy from `MaterialComponent`). It now lowers if needed and calls the compiler.
- The `MaterialUBO` definition in `EngineFrameRenderer.cpp`, which moved.
- Direct `MaterialComponent` reads in passes:
  - shadow caster routing and the masked check;
  - the "all opaque" check;
  - main pass translucent routing;
  - the translucent pipeline choice through `TranslucentDraw::material`;
  - ray-traced instance albedo and emission;
  - the probe bake's material table.
- Per-particle `MaterialComponent` copies (`DrawLists::particleMaterials`) and their per-particle packing.
- The temporary comparison: `LegacyMaterialData`, the `HEPHAESTUS_MATERIAL_COMPILE_CHECK` switch and its counters. The frozen copy used as a reference lives only in `StandardMaterialCompilerTests`.

One production compilation path remains.

## 7. Performance benchmarks

**Method.**
- **Interleaved session.** Three rounds of a44, a43 and I1 in that order, each a fresh editor with immediate present and 300 profiled frames per view. The scenes are the 23 of the A4.3 session (67 views) plus stepped Play of Animated, Mixed_5000 and Mixed_25000. GPU clocks are sampled. Data: `a44/perf`.
- **Full rebuild.** The cache is turned off, so every record is resolved every frame. This is a diagnostic mode. Data: `a44/rebuild`.
- **Micro-benchmark.** `HEPHAESTUS_MATERIAL_BENCH=1 StandardMaterialCompilerTests`.

**Sums of view medians (ms, median of 3 rounds per view):**

| | I1 | a43 | a44 |
|---|---|---|---|
| CPU frame | 88.44 | 90.42 | **73.32** |
| Main-pass prepare | 71.44 | 73.32 | **56.29** |
| Render scene sync | 83.51 | 88.25 | 84.90 |
| Material resolve | 0.32 | 0.44 | 0.31 |
| GPU frame (clock-dependent, see below) | 58.96 | 60.29 | 51.93 |
| Scene open (23 scenes) | 3,742 | 3,703 | 3,716 |

Large scenes (ms, I1 / a43 / a44):

| View | CPU | Prepare | Sync |
|---|---|---|---|
| Vis_50000[all] | 7.98 / 7.74 / 4.11 | 7.57 / 7.33 / 3.79 | 5.90 / 5.29 / 5.16 |
| Vis_50000[none] | 2.28 / 2.40 / 1.77 | 1.99 / 2.09 / 1.50 | 5.09 / 5.49 / 4.98 |
| Outdoor_50000[eye] | 4.73 / 4.88 / 3.67 | 4.24 / 4.37 / 3.19 | 5.41 / 5.62 / 5.07 |
| Outdoor_50000[edge] | 7.59 / 7.86 / 6.79 | 6.69 / 6.90 / 5.79 | 5.04 / 5.34 / 6.23 |
| Vis_25000[all] | 2.48 / 2.58 / 2.04 | 2.28 / 2.37 / 1.84 | 2.22 / 2.35 / 2.26 |
| Indoor_25000[corner] | 2.65 / 2.92 / 2.20 | 2.44 / 2.69 / 1.99 | 2.32 / 2.87 / 2.44 |
| SharedMaterials_25000[all] | 2.03 / 2.03 / 2.07 | 1.82 / 1.83 / 1.88 | 1.71 / 1.81 / 1.82 |
| MaterialAssets_5000[all] | 0.67 / 0.70 / 0.65 | 0.52 / 0.56 / 0.51 | 0.27 / 0.27 / 0.28 |
| Materials_5000 | 0.15 / 0.16 / 0.15 | 0.09 / 0.10 / 0.09 | 0.30 / 0.30 / 0.32 |
| Play Mixed_25000 | 1.22 / 1.30 / 1.18 | 1.09 / 1.16 / 1.04 | 2.92 / 3.05 / 2.98 |

**Prepare got cheaper. This was investigated, not assumed.**
- Draws, batches, shadow instances and triangles are identical in all three builds.
- The gain appears only in scenes where objects use their own material copies (Vis, VisNoShadow, Indoor, Outdoor). Scenes drawing shared assets (SharedMaterials_25000, MaterialAssets_5000) are unchanged.
- **Cause.** Before A4.4, every main and shadow pass read `blendMode` from each object's separately allocated `MaterialComponent`, which is 50,000 scattered reads per pass at 50k objects. A4.4 reads the compiled entry from a registry of about 100 entries that stays in cache. The A4.2/A4.3 prepare residual (+0.7–1.0 ms summed over I1) is more than recovered.
- **GPU times are not comparable for the large scenes.** In the A4.4 runs the GPU ran at full memory clock (10,501 MHz against 810–5,001 MHz) and about 2.5 GHz graphics (about 1.1–1.8 GHz in the other builds). A separate six-run test of Vis_50000 (`a44/clock`) shows this follows the A4.4 binary from either location. It is consistent with the driver raising the power state when the frame rate doubles. GPU work per frame is unchanged: same draws, same triangles, identical images. The GPU frame sums are therefore not claimed as a gain.

**Full rebuild (cache off, ms per frame):**

| Scene | Resolve a43 → a44 | CPU frame a43 → a44 |
|---|---|---|
| Vis_50000 | 8.53 → 10.90 | 15.60 → 16.00 |
| Outdoor_50000 | 9.68 → 11.91 | 14.77 → 16.27 |
| Materials_5000 | 0.82 → 1.06 | 1.35 → 1.57 |
| MaterialAssets_5000 | 1.61 → 1.62 | 2.30 → 2.31 |
| SharedMaterials_25000 | 3.22 → 3.16 | 5.54 → 5.53 |

- Lowering own copies costs about +2.3 ms per full rebuild at 50k distinct copies.
- Assets cost nothing extra, because they are lowered once by the library.
- This applies only to frames that rebuild every slot (hot reload, graph override changes, model default changes). Per-material reload invalidation (A4.7) would remove it.
- Before the optimizations below, Vis_50000 was 17.8 ms.

**Micro-benchmark (µs per material):**

| Material | Old packer | Lower + compile (own copy) | Compile a kept form (asset) |
|---|---|---|---|
| Plain (no textures, no extensions) | 0.007 | 0.041 | 0.0097 |
| Every key (4 maps, 2 extensions) | 0.145 | 0.90–0.96 | 0.205 |

**Optimizations made after measuring:**
- `preserved` no longer allocates an empty JSON object.
- The compiler's null-material defaults are static.
- Extension lookup no longer builds strings.
- **Tried and rejected:** a per-frame memo of lowered values keyed by the authored bytes. It helped Vis_50000's full rebuild (17.8 → 12.9 ms) but slowed scenes of distinct materials (Materials_5000 1.64 → 2.43 ms), so it was removed.

**Unchanged:**
- 0 entries uploaded and 0 record misses on every unchanged view in every build.
- Registry bytes, record cache bytes, render scene memory, identities and peak VMA are identical to a43 in every view. Peak VMA alternates between the same two values in all builds.
- In Play, MultiMaterialRuntimeTest and Mixed_5000 have equal resolve medians, p99 and maxima in a44 and a43, measured over 6 windows of 1,200 frames. The maxima, about 0.06–0.15 ms, are the material file recheck every 0.5 s, present in both builds.
- Scene open sums are within noise.
- Thousands of assets on disk: `UniversalMaterialTests` loads and lowers 3,000 files in 165 ms, unchanged from A4.3, because A4.4 adds no load-time work.

**Not measured as intended:**
- **Edit benchmark.** A benchmark of frames right after material edits (`a44/edits`) did not isolate the edit frames: the editor renders frames between automation calls, so the rebuild landed outside the profiled window in every build. The per-edit cost is bounded by the full-rebuild and micro-benchmark numbers above (about 1 µs per changed copy).
- **Graph materials.** Their per-frame cost was not benchmarked separately. Their compile adds only the program's texture slot lookups, as before.

## 8. Visual and runtime validation

All runs use the final Release or Debug build, with Vulkan validation (errors and warnings) and render scene verify on unless noted.

| Check | Result |
|---|---|
| Release build, all targets / Release ctest | exit 0, no warnings / **88/88 passed** |
| Debug build, all targets / Debug ctest | exit 0 / **88/88 passed** |
| **Release, cache off vs on.** 21 scenes, every waypoint plus orthographic, 24-step sweep, stepped Play of Animated, Mixed_5000, Mixed_25000 | All identical; 0 validation messages, 0 verify mismatches, 0 fatal |
| Release edit sequence (shared asset edit, hot reload, masked cutoff, create and assign, trash, entity material edits) | All identical off and on; every edit changed the image |
| **I1 vs a44** | **87/87 editor views and sweep steps pixel-identical** |
| **A4.3 vs a44** | **92/92 editor views and sweep steps, and 3/3 edit captures, pixel-identical** |
| Stepped Play captures vs I1 and A4.3 | The 9 captures differ by the amounts two sessions of one build differ (Animated 16–20% of pixels, Mixed 0.2–3.3%), as in the I1 and A4.3 reports: Play advances in real time before stepping |
| **Lifecycle, Release and Debug.** 5 cycles over Vis_5000, SharedMaterials_25000, Materials_5000, Unique_1000, Static; 10 Play cycles in Mixed_5000, Animated, MultiMaterialRuntimeTest | Identical to A4.3: 9 identities after the first load, 11 in Play; 0 misses and 0 uploads in steady state; registry ids stop at 5,010; Vis_5000 entries 102 → 110 (the bounded retention documented in I1) |
| **Debug editor** (Static, ShadowTowers, Transparent, MultiMaterialRuntimeTest, Lighting, stepped Play of Animated, edits) | 21/21 captures identical off and on (views, Play, and the edit steps before trash), 0 validation messages, 0 verify mismatches. As in I1 and A4.3, `asset.trash` exceeded the automation timeout in Debug, which ended the edit sequence |
| **Undo and redo** (real shortcuts) in Materials_2000 and SharedMaterials_25000, Release and Debug | Material edits, assignment and deletion undo and redo correctly; identities return to the scene's. **Undo after Ctrl+D leaves the copy (2,004 entities)**, the existing editor issue also seen in I1 and A4.3. The 25,000-entity duplicate step timed out (listing entities), as in every build. 0 validation messages, 0 verify mismatches |
| **Picking and outlines** (Static, Materials_2000, SharedMaterials_25000) | 12/12 outline captures identical off and on; mouse picks select the same objects off and on; editor exit code 0 |
| **Material Editor preview** (S1Preview, a compiled graph through the override path) | Renders; 0 validation messages; editor exit code 0 |
| **Particles** (new deterministic scene: alpha-blended, masked and additive emitter materials; stepped Play) | Draw counts identical to A4.3 (255, 375, 429). Images differ from A4.3 by less than two A4.4 sessions differ from each other (max-difference pixels 0.007–0.011% vs 0.04–0.09%): emission starts in real time before stepping |
| **Probe GI settling** (Static_GI, Lighting_GI at 2, 4 and 8 s) | Every pair of builds and sessions within 1 of 255 (A4.4 vs A4.4 the same) |
| **Ray tracing** (Static_RT, Lighting_RT at 2, 4 and 8 s) | **Identical** across a44 (two sessions), a43 and I1 |
| Shadows: directional, point and spot (ShadowLights_10000, ShadowTowers, Lighting), animated characters (Animated), transparency and alpha test (Transparent, the masked material in SharedMaterials_25000), instancing | Covered by the parity and cross-build captures above: identical |
| **Development and Release packages** (`pkgproj-s4`, `HephaestusBuild`); each player identical to its build's game executable; 11 scenes, cache off and on, 15 s each | Both packages build (exit 0). **44/44 runs exit with code 0** (numeric exit codes captured), 0 validation messages, 0 verify mismatches, 0 fatal, 0 `[MaterialAssets]` messages |
| Editor exits | Release editors in the parity, edits, lifecycle, picking and preview runs exited on their own. Exit codes were captured from the picking, preview and particle runs on (code 0); the scripts read empty codes before that and were fixed. Two Debug editors were stopped by the script: the first after the known `asset.trash` timeout, the second because the crash-recovery dialog left by the first blocked closing (the harness issue documented in A4.3). A Debug editor launched and closed directly exited in 1 s with code 0 |

## 9. Remaining limitations

- **Full rebuilds lower own copies again:** about +2.3 ms at 50k distinct copies, on frames where every slot rebuilds. It is removable with per-material invalidation (A4.7). Storing a universal form per record was rejected for memory.
- **Particles compile their base material every frame**, once per emitter, as the old code packed it per particle. That is cheaper than before, but still per frame.
- **Graph materials still draw through Standard GLSL programs.** Their portable form is A4.5.
- **No `Instance` material kind** exists yet.
- **Measurement gaps:**
  - the edit-frame benchmark did not isolate the edit frames;
  - GPU frame times are confounded by power-state differences between builds;
  - the A4.3 sync difference between binaries (code layout) is still unexplained;
  - AMD and Intel are not measured and remain a release gate.
- **Tracked separately, not caused by A4:**
  - undo after duplicate leaves the copy;
  - large-scene undo, listing and duplicating 25,000 entities exceed the automation timeout;
  - `asset.trash` is slow in Debug.

## 10. Recommendations for A4.5

- **Lower graphs into the universal form** (operations, parameters, texture references) and add a graph compiler per renderer. Standard's program input to `CompileStandardMaterial` is the seam: replace "document graph → Standard GLSL keyed by `MaterialId`" with "universal graph → Standard program", keeping `graphTextureSlots` as the binding contract until Standard's layout changes.
- **Keep the compatibility path** for existing compiled `.hemshader` programs until every graph lowers without loss, and compare the two the way A4.4 did: byte equality of compiled data plus pixel parity.
- **Instance materials** (parameters over a parent) need A4.5's parameters. They should get identities from the library like assets, not per record.
- **Consider A4.7's per-material invalidation early,** because hot reload and graph edits currently rebuild every slot and now also re-lower every own copy.
- **Re-measure on AMD and Intel** before declaring A4 complete. For GPU timing comparisons, pin or log the power state, since frame-rate changes now move it.
