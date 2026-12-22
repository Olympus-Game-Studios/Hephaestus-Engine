# A4.2 closeout and A4.3 report

Recorded 2026-12-22 on the working tree (uncommitted, on top of `1d192b9`). Design: [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md). Earlier measurements: [A4_1_2_REPORT.md](A4_1_2_REPORT.md).

Hardware: RTX 4090 (driver 621.47), i9-13900KF, Windows 11. Driver and clock settings were not changed. No AMD or Intel GPU was available, so the cross-vendor release gate is still open.

Builds compared:

| Label | What it is |
|---|---|
| I1 | Snapshot of the I1 milestone (`build/rendering-baseline/i1-editor`) |
| A4.2 | Snapshot of A4.1 + A4.2 as committed in `1d192b9` (`a4-editor`) |
| a4l | A4.2 plus lazy record identities only (`a4l-editor`) |
| a43 | Final working tree: lazy identities plus A4.3 (`a43-editor`, the same binary as `windows-release/Release`) |

## 1. Lazy material identity implementation

Design and per-event behaviour: "Lazy record identities (A4.2 closeout)" in the design document.

- **The API.** `RenderScene::RequestMaterialId(RenderObjectId) const` returns the identity of a record's own material copy and creates it in the sync store on first request. It is generic: it takes a record id, not a consumer type. Its one caller today is the renderer's Material Graph override mapping (`EngineFrameRenderer`, frame start).
- **Eager identities kept.** Assets get theirs when the library loads them and built-ins on first use, as in A4.2.
- **Synchronization** never creates a record identity. A material edit calls `MaterialStore::Changed` only if one exists.
- **Content stamp.** Creating an identity gives the record a new `contentSync` value. Any cache slot resolved without the id is then rebuilt on its next use. Values come from one per-scene counter (`m_contentStamp`) shared with synchronization, so a value never repeats. In A4.2 it was the sync serial, which could repeat within one sync.
- **Batch membership** depends on registry entries, which are shared by value, so a late identity cannot leave a stale batch. The registry test checks this directly (section 6).
- **Unchanged from A4.2:** ids are never component addresses or GPU handles; hot reload keeps the asset id and advances its revision; equal values deduplicate to one entry; unchanged frames upload nothing.
- **`mutable` fields.** `materialId` and `contentSync` became `mutable`, because renderers hold a `const RenderScene*`. This is lazy initialization of state the record already owns.

Identities measured in the editor (`renderer.profile`, `materials.identities`):

| Scene | A4.2 (one per record plus assets and built-ins, by design; the A4.2 profile does not report the count) | a43 (measured) |
|---|---|---|
| Vis_50000 | about 50,000 (about 1.8 MB) | 1 (32 B) |
| Materials_5000 | about 5,000 | 11 (416 B) |
| SharedMaterials_25000 | about 25,000 | 11 (416 B) |
| MaterialAssets_5000 (new: 5,000 objects, each with its own file) | — | 5,011 (172,640 B), 912 registry entries |

The identity that remains in Vis_50000 is a built-in material. MaterialAssets_5000 keeps one identity per asset, by design (assets stay eager).

## 2. Performance reassessment and root cause

**Method.** The same as A4.2:
- a fresh editor per run, immediate present, 300 profiled frames per view, GPU clocks sampled;
- builds interleaved round by round;
- three sessions, because a full round takes about 8 minutes per build.

Data: `build/rendering-baseline/a4/perf_l`, `perf_l2`, `perf_l3`.

Sums of view medians (ms):

| Session | Scenes | Build | CPU frame | Sync | Prepare |
|---|---|---|---|---|---|
| 1 (3 rounds) | 22 + Play | I1 | 87.39 | 81.54 | 19.78 |
| | | A4.2 | 89.61 | 83.62 | 21.21 |
| | | a4l | 89.31 | 82.54 | 20.96 |
| 2 (3 rounds) | 22 + Play + MaterialAssets_5000 | I1 | 88.30 | 83.39 | |
| | | A4.2 | 90.19 | 85.83 | |
| | | a43 | 90.21 | 87.84 | |
| 3 (4 rounds) | 10 sync-heavy, no Play | I1 | 72.98 | 75.47 | 18.66–19.22 per run |
| | | a4l | 74.34 | 75.20 | 19.45–19.78 per run |
| | | a43 | 74.42 | 79.34 | 19.35–20.02 per run |

Large scenes (medians of the runs in sessions 2 and 3, ms; session 3 shown):

| View | CPU I1 / a4l / a43 | Sync I1 / a4l / a43 |
|---|---|---|
| Vis_50000[all] | 7.55 / 7.63 / 7.61 | 4.98 / 4.95 / 5.25 |
| Vis_50000[half] | 5.53 / 5.61 / 5.71 | 5.18 / 5.04 / 5.33 |
| Vis_50000[none] | 2.31 / 2.30 / 2.36 | 5.06 / 4.92 / 5.35 |
| Outdoor_50000[eye] | 4.78 / 4.77 / 4.85 | 5.67 / 5.16 / 5.61 |
| Outdoor_50000[edge] | 8.01 / 8.12 / 7.80 | 5.60 / 5.65 / 5.35 |

Material counters, every view, every build:
- 0 entries uploaded and 0 record misses on unchanged frames;
- registry entries, upload bytes and VMA peak identical.

What this shows:

- **Sync.** The lazy-only build (a4l) matches I1 in both sessions where they ran together: +1.2% in session 1, −0.4% in session 3. Its Vis_50000[all] sync never landed in the slow mode (above 5.3 ms) in 7 runs; I1 did in 4 of 10. Creating identities was the A4.2 sync cost, and it is gone.
- **The A4.2 regression reproduced only in part.** In these sessions A4.2 measured +2.5% CPU and +2.5–2.9% sync over I1, against +3.5% and +4.1% in the A4.2 report. Its Vis_50000[all] sync was slow in 1 of 6 runs here, against 8 of 12 before. The effect is bimodal and run-dependent. Memory placement during record creation is consistent with that, but it was not confirmed and is not claimed as the cause.
- **The final build's extra sync is not per-frame work.** a43 shows about +5% sync over a4l and I1 in session 3. Yet between a4l and a43, A4.3 changed no code that runs per frame: `RenderScene`, the cache and the renderer are identical, and only the material library (at load) and tests changed. Two binaries with identical frame code measure differently, which is consistent with a code-layout or alignment effect. The mechanism is not confirmed. Per view the difference is 0.2–0.4 ms and runs both ways (Outdoor_50000[edge] is faster in a43).
- **CPU residual.** Main-pass prepare is +0.7–1.0 ms summed (about +5% of prepare, +1–2% of CPU frame) in every A4.2-derived build: A4b, A4c, A4d, a4l and a43. That is about 2 ns per visible object, at most +0.12 ms per view at 50,000 objects. Record size, slot size and identity creation are ruled out (A4b, A4c, A4d). The cause is not identified. It is documented as a residual, not fixed.
- **Memory.**
  - Identity memory falls from about 1.8 MB to 32 B at 50,000 objects.
  - The render scene stays 48.85 MB at 50,000 objects (I1 48.36 MB). The +8 B per record for `materialId` is kept.
  - The record cache stays 4.40 MB (I1 4.00 MB).
  - Registry and GPU memory are identical.
- **Scene open.** Times are quantized to about 15 ms ticks, with noise in both directions. Session 2 sums: I1 3,679 ms, A4.2 3,751 ms, a43 3,818 ms. MaterialAssets_5000 opens in 40–58 ms in every build that has it.

**Conclusion.**
- The identity cost the brief asked about is recovered.
- The remaining differences against I1 are about +1–2% CPU and a run- and binary-dependent sync difference. Both are within the variation seen between runs, and between binaries with identical frame code.
- No per-frame material work was added.

## 3. UniversalMaterial structure and ownership

Five representations, one owner each (the design's "Five representations, five owners" table):

| Representation | Type | Owner |
|---|---|---|
| Authored data | `MaterialAssetDocument` (`.hematerial`), `MaterialComponent` | Material reader, scene |
| Identity and revision | `MaterialId`, revision | `MaterialStore` |
| Universal semantics | `UniversalMaterial` | `MaterialAssetLibrary::Asset::universal` (assets) |
| Renderer-compiled data | `MaterialUBO` (Standard), programs | Standard renderer, `RenderMaterialCache` |
| GPU storage | Registry entries, descriptor tables | `RenderMaterialRegistry` |

`engine/Material/UniversalMaterial.h` depends only on `MaterialAsset.h`, `MaterialComponent` and nlohmann::json. It has no Standard or Vulkan includes, so any renderer can read it.

Its parts:
- `UniversalSurface` (the version 1 surface);
- `MaterialExtension` list, sorted by id;
- `MaterialParameter` list (no producer in version 1);
- `MaterialRequirements`;
- `preserved` JSON for everything it does not understand.

## 4. LowerMaterial implementation

- `LowerMaterialAsset(const MaterialAssetDocument&, diagnostics*)` and `LowerMaterial(const MaterialComponent&, diagnostics*)`.
- The output depends only on the input: the same input always gives the same, equal (`==`) output. Extensions are sorted by id. It has no global state, file access, clock or renderer.
- It is versioned: the output carries `version = kUniversalMaterialVersion` (1) and the source `formatVersion`.
- **When it runs.** Assets are lowered once per file version, in `MaterialAssetLibrary::Load`, and the result is stored on the asset beside the values the renderer already reads. Hot reload replaces it with the rest of the asset.
- **No new cache or registry.** The result is cached by the asset's existing revision. Nothing lowers per frame. Records are not lowered yet: A4.4 decides where (remaining decision 3).
- **Diagnostics** are collected on `Asset::loweringDiagnostics`, not logged. They cover empty texture paths, emission with zero intensity, an opaque material that cuts holes, refraction and malformed extensions.
- **Factors are not clamped.** Version 1 records what was authored. The renderer's clamps are documented as renderer behaviour (canonical semantics table).
- **Cost.** 3,000 files load and lower in 168.6 ms in the library test (Release), the whole load path included.

## 5. Canonical material semantics

The full tables are in the design: "Canonical semantics, version 1" and the alpha and blending table. In summary:

- **Base colour.** Linear factor × texture RGB (sRGB-decoded) × vertex colour.
- **Metallic and roughness.** Factors × the named channel of linear textures. Standard clamps roughness to 0.04–1.
- **Specular.** F0 = 0.08 × specular.
- **Occlusion.** Indirect light only.
- **Normal maps.** Tangent space, RGB × 2 − 1, +X along U and +Y along V, using a derivative tangent frame.
- **Emission.** Linear colour × intensity.
- **UV.** Mesh UV set 0, or world-aligned. World-aligned uses XZ where |n.y| > 0.7, and its scale is repeats per metre.
- **Sampler.** Linear, mipmapped, anisotropic, repeat.
- **Coverage.**
  - Opaque: Standard's legacy hole rule is kept, with a diagnostic.
  - Masked: opacity × texture alpha against the cutoff. It applies in the main and shadow passes, not the ID pass.
  - Blended.
  - Additive: unlit, (base + emission) × opacity.
- **Sidedness.** Stays per object (`kRenderBackfaceCulling`). It is not a material property in version 1.
- **Not in version 1:** per-texture UV transforms and samplers. Standard has neither, and adding them is remaining decision 4.

## 6. Extension and compatibility architecture

- **`MaterialRequirements`** has three parts:
  - `required` feature bits: the coverage mode, base colour texture, world-aligned UV, emission;
  - `optional` bits: normal map, scalar maps;
  - `rendererSpecific` entries, with a `MaterialGraph` bit.
- **Portability.** `Portable()` is false when anything is renderer-specific. A Material Graph or custom shader therefore always shows as not portable, and its graph JSON is kept.
- **Extensions.**
  - A material can carry namespaced, versioned extensions (`id`, `version`, `required`, `values`) from an optional `"extensions"` object in `.hematerial`.
  - Malformed or conflicting entries are kept in `preserved["extensions"]` with a diagnostic.
  - Unknown top-level keys are kept in `preserved`. `IsMaterialAssetKey` decides what is known.
- **Existing values that become extensions:**
  - `standard.environmentReflection` (`strength`, emitted when not 1);
  - `hephaestus.refraction` (`value`, emitted when not 0, with a diagnostic because Standard ignores it);
  - `standard.materialGraph`.
- **Not in scope here:** capability negotiation, fallbacks and renderer refusal. Those are A4.6.

## 7. Tests and runtime validation

Builds and unit tests:

| Check | Result |
|---|---|
| Release build, all targets | exit 0, no warnings |
| Release ctest | 87/87 passed |
| Debug build, all targets | exit 0 |
| Debug ctest | 87/87 passed |
| `UniversalMaterialTests` with the benchmark project and S1 validation folders | compared 5,028 materials with both pre-A4 readers; lowered 5,025 (4 with graphs) without loss; 3,000 generated files loaded and lowered in 168.6 ms |

New tests:
- **`RenderMaterialRegistryTests` (`TestMaterialIdentities`):** no identities after sync; a request creates one and changes the stamp; repeated requests return the same id; a bare entity or empty material gets none; edits revise; remove and re-add gives a new id only on request; destroy, store switch, reset and anonymous scenes.
- **The pair test:** unrequested copies share one entry. A late request rebuilds the record once (`recordMisses == 1`) with the same entry and no program. A program then moves it out of the shared batch, and removing the program returns it.
- **`UniversalMaterialTests`:**
  - `LoweringCanonicalValues`: every key, defaults equal to `UniversalMaterial()`, coverage bits, diagnostics, unclamped factors.
  - `LoweringLegacyCompatibility`: determinism, plus a round trip through Standard's inputs for every repository and project material; a graph means not portable.
  - `LoweringExtensions`: authored, malformed and conflicting entries, and save round trips.
  - `LibraryLowering`: the asset's description matches and updates on reload; 3,000 distinct files give distinct ids, and touching one gives exactly one reload.

Runtime validation of the final build:

All runs use the final Release or Debug editor, with Vulkan validation (errors and warnings) and render scene verify on unless noted. Data: `build/rendering-baseline/a43/`.

| Check | Result |
|---|---|
| **Release, cache off vs on.** 21 scenes (the A4.2 set plus MaterialAssets_5000), every waypoint and an orthographic top view, a 24-step sweep, stepped Play of Animated, Mixed_5000 and Mixed_25000 | **101/101 pixel-identical**; 0 validation messages, 0 verify mismatches, 0 fatal |
| **Release edit sequence** (shared asset edit, hot reload, masked cutoff, create and assign, trash, entity material edit) | 10/10 identical off and on; every edit changed the image |
| **I1 vs final** (same tags as the I1 parity run) | **87/87 editor views and sweep steps pixel-identical.** The 9 stepped-Play captures differ by the amounts two sessions of the same build differ (Animated 13–15% of pixels, Mixed 1.0–2.5%), as in I1 and A4.2: Play advances in real time before stepping |
| **Lifecycle, Release and Debug.** 5 cycles over Vis_5000, SharedMaterials_25000, Materials_5000, Unique_1000 and Static; 10 Play start/stop cycles each in Mixed_5000, Animated and MultiMaterialRuntimeTest | Identities stay flat: 9 on every scene after the first load (Vis_5000 1 on first load, then 9: the 8 retained SharedMaterials assets), 11 while playing. A4.2 had 410 to 5,009 here. 0 record misses and 0 uploads in steady state; registry ids stop at 5,010. Vis_5000 entries go 102 → 110 after the first cycle, the bounded retention documented in I1 |
| **Debug editor.** Static, ShadowTowers, Transparent, MultiMaterialRuntimeTest, Lighting (perspective and orthographic), stepped Play of Animated, then the edit sequence | 21/21 identical off and on; 0 validation messages, 0 verify mismatches, 0 fatal. As in I1 and A4.2, `asset.trash` exceeded the automation timeout in Debug |
| **Undo and redo** through the real shortcuts (Ctrl+Z, Ctrl+Y, Ctrl+D) after automation edits, Materials_2000 and SharedMaterials_25000. Run on the final Release and Debug editors and, as a reference, the I1 editor | Undo of entity material edits, slot reassignment and deletion restores the earlier image, and redo the later one, in all three editors. Identities return to the scene's after a snapshot restore (1, plus the created asset). Each restore differs from the original by at most 1 of 255 in a few pixels in Materials_2000, **identically in I1**: the snapshot re-reads material values from scene text. **Undo after Ctrl+D leaves the copy in place (2,004 entities), identically in I1**: an existing editor issue, not caused by A4. The SharedMaterials duplicate step and the Debug SharedMaterials pass were cut short by automation timeouts (listing or opening 25,000 entities) in every editor, I1 included. 0 validation messages, 0 verify mismatches, 0 fatal |
| **Picking and outlines** (Static, Materials_2000, SharedMaterials_25000: select, multi-select, move, clear; mouse picks) | 12/12 outline captures identical off and on; mouse picks select the same objects off and on; 0 validation messages, 0 verify mismatches |
| **Material Editor preview** (S1Preview, a compiled graph; uses `RequestMaterialId` through the override path) | Renders; the window capture matches A4.2's except the status bar's frame time and memory text. 0 validation messages; the editor exits with code 0 |
| **Development and Release packages** (`pkgproj-s4`, `HephaestusBuild`). Each player identical to its build's game executable; 11 scenes, cache off and on, 15 s each, validation and verify | Both packages build (exit 0). 44/44 runs shut down cleanly (log reaches physics shutdown); 0 validation messages, 0 verify mismatches, 0 fatal, 0 `[MaterialAssets]` messages. The numeric exit code was not captured this time (the script ran under Windows PowerShell 5.1, whose `Start-Process` returned none). Release player, Vis_25000: **0 record identities** (A4.2: 25,000); cache on 0 record misses and 0 uploads, cache off 25,000 misses |

Two harness problems were found and fixed during the runs; neither is a product change:
- Killed editor sessions leave a crash-recovery snapshot, and the next editor opens a modal **Recover Unsaved Work** dialog that blocks closing (automation keeps working). The first suite's editors were therefore stopped by the script instead of exiting; the rerun scripts dismiss the dialog, and those editors exit with code 0. The A4.2 snapshot editor behaves the same with the dialog present.
- The undo script used one camera table entry that does not exist and kept entity references that a snapshot restore invalidates; it now falls back to the default camera and resolves entities by name.

## 8. Visual and performance results

- **Visual.** The final build is pixel-identical to I1 in all 87 editor views and sweep steps, cache off and on agree in 101/101 comparisons, picking outlines agree, and the Material Editor preview matches A4.2. MaterialAssets_5000 is new, so it has no I1 reference; its 5 views are identical off and on.
- **Performance.** See section 2. Lazy identities recover the A4.2 identity cost. Neither build adds per-frame material work, and both keep zero uploads on unchanged frames.

## 9. Remaining architectural decisions

From the design document:
1. **Normal-map orientation** of imported glTF maps against Standard's +Y-along-V frame. Validate before Spectra.
2. **`MaterialComponent` versioning.** It is still versioned only by the scene file.
3. **Where records are lowered.** In the record cache rebuild (proposed), or keep packing `MaterialComponent` directly for records.
4. **Per-texture UV transforms and samplers.** A version 2 field, or a `hephaestus.uvTransform` extension first.
5. **The required/optional classification** is a first proposal. A4.6 confirms it against real fallbacks.
6. **`Instance` and `Preview` identity kinds** have no producer yet. Instances need A4.5's parameters.

Measurement items left open:
- **The prepare residual (section 2):** cause not identified.
- **The sync difference between binaries with identical frame code:** consistent with code layout, not confirmed.
- **AMD and Intel:** not measured. This remains a release gate.

## 10. Proposed A4.4 (not started)

Details are in "Proposed A4.4 integration" in the design document.
- Standard packs `MaterialUBO` from `UniversalMaterial` (`PackStandardMaterial`) instead of from `MaterialRef`.
- Assets pass `Asset::universal`.
- Records lower their own copy when their cache slot rebuilds, so unchanged frames still do no material work.
- Programs stay keyed by `MaterialId`.
- **Parity gate before removing the old path:**
  - pack every material both ways and compare the bytes, as a test and as a development switch;
  - repeat the I1 pixel comparisons and the interleaved benchmarks.
- **Out of A4.4:** A4.5 to A4.8.
