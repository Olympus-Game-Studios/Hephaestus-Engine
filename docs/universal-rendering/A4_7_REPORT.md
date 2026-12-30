# A4.7 report: Material Parameter Blocks and Selective Invalidation

Recorded 2026-12-24 on top of `7f9dc22` (A4.6, approved). Design: [MATERIAL_PARAMETER_ARCHITECTURE.md](MATERIAL_PARAMETER_ARCHITECTURE.md). Earlier reports: [A4_5_REPORT.md](A4_5_REPORT.md), [A4_6_REPORT.md](A4_6_REPORT.md).

Hardware: RTX 4090, i9-13900KF, Windows 11. Driver and clock settings were not changed. No AMD or Intel GPU was available, so the cross-vendor release gate is still open.

| Label | What it is |
|---|---|
| a46 | A4.6 as approved (`build/rendering-baseline/a46-editor`, the `7f9dc22` Release build) |
| a47 | This change (`build/windows-release/Release`) |

Data is in `build/rendering-baseline/a47/`. Projects:
- `a47val`: the A4.5 graph validation project with its 54 materials recompiled to interface version 2, plus the shared-graph scene below. `a47val-a46` is the same project as A4.6 sees it (version 1 programs).
- `pkgproj-a47`: the graph package project, also version 2.
- `project` and `pkgproj-s4`: the rendering baseline projects.

**What changed.**
- **Program and bindings.** A compiled graph is a program (SPIR-V, identified by `sourceHash`, `surfaceHash` and the interface version) plus bindings (textures and runtime parameter values). `.hemshader` interface version 2 stores the surface hash and the parameters; version 1 files still load.
- **Parameter blocks.** Float, Bool, Color and Vector2 parameters are read from `materialParameters[material.graphParameterBase + N]`, a std430 storage buffer at set 0, binding 9. `RenderParameterBlocks` (`engine/Render`, GPU-free) holds the blocks: deduplicated by value, reference-counted, with freed space reused and a change log for incremental uploads. Static Switch and constants stay compile-time.
- **Universal declarations.** `UniversalMaterial::parameters` is filled from the IR (`GraphMaterialParameters`): name, type, value, node id, `compileTime`.
- **Program sharing.** `EngineFrameRenderer` shares `GraphProgram`s (SPIR-V and surface pipelines) by program identity. Pipelines whose last user goes are destroyed `MAX_FRAMES_IN_FLIGHT` frames later; the `vkDeviceWaitIdle` on reload is gone.
- **Selective invalidation.** `RenderMaterialCache::InvalidateMaterial` (per shared entry, through dependent lists) and `InvalidateRecord` replace the global epoch for asset reloads and editor shader overrides.
- **Editor compile reuse.** `CompileMaterialShader` compiles only programs it does not already know: the replaced `.hemshader` (passed by the serializer) or one of the last 32 compiled. The Material Editor preview rebinds parameter values without compiling.
- **Compatibility.** `CompatibilityInputKey` lets `MaterialAssetLibrary` keep a result when a reload changes no evaluation input.
- **Diagnostics.**
  - `renderer.profile` gained `materials.changes`, plus program, pipeline, invalidation and parameter-buffer columns.
  - Its change deltas now count the first profiled frame.
  - It accepts `firstFrame`, so a script can summarize from a frame before its change.
- **MCP.** `material.set` takes `parameters` by name and reports `shaderPrograms {compiled, reused}`. New tool: `material.compile_stats`.

## 1. Parameter architecture

See [MATERIAL_PARAMETER_ARCHITECTURE.md](MATERIAL_PARAMETER_ARCHITECTURE.md), sections 1–3.

**Declarations.** The universal declaration is renderer-independent: name, type, JSON value, node id and compile-time flag, with no offsets or handles. The node id is the parameter's identity, so renaming or moving a parameter keeps it.

**Standard's layout.** Standard's block layout is the order of the program's runtime parameters, one vec4 each. A unit test confirms the layout does not depend on node ids: two graphs differing only in node ids generate the same program.

**Classification.**

| Kind | Parameters | Effect of a change |
|---|---|---|
| Runtime | Float, Bool, Color, Vector2 | New block values |
| Binding | Texture | A texture slot |
| Compile-time | Static Switch, constants, structure | A program |

**Memory.**
- A block costs 16 bytes per distinct value.
- Each in-flight frame's copy starts at 256 vec4s: 4 KiB, 8 KiB for the two frames in flight.
- A material without runtime parameters has no block (base 0) and takes the same draw path as before.

## 2. Shader program identity and reuse rules

**Identity.** A program's identity is `(sourceHash, surfaceHash, interfaceVersion)`. The renderer confirms a hash match by comparing SPIR-V.
- `sourceHash` hashes the generated graph code, which contains no runtime values and no texture paths.
- `surfaceHash` hashes `triangle.frag` and its includes, so an engine shader change can never reuse a stale program.

**Reuse.**
- **Editor.** The editor compiles only when neither the replaced file nor its 32-entry process cache has that identity.
- **Renderer.** All bindings with the same identity share one `GraphProgram` and its pipelines.

**Never part of identity:** parameter values, texture paths, material names, node ids and positions.

**Structurally equal graphs share programs.** Programs are shared whenever the generated code is equal, even when the graphs look different. The validation material `Node_StaticSwitchParameter` has two branches with the same structure (texture → tiling parameter → sample). Flipping its switch therefore selects different bindings (texture and parameter node) but generates the same code, so the program is reused: 4 flips, 0 compiles, VVL-clean (`a47-ss-vvl`). A switch between structurally different branches compiles (unit test).

| Validation set | Materials | Programs (a47) |
|---|---|---|
| A4.5 graph scene | 54 graph materials | 45 programs (9 share) |
| Shared-graph scene | 2,000 graph materials with their own tilings | 1 program |

## 3. Dependency and invalidation architecture

`RenderMaterialCache` keeps, per shared entry (asset or built-in material), the indices of the records that acquired it. Lists are compacted when they pass twice their compacted size plus 64, with a visit stamp removing duplicates. A churn test confirms each list stays proportional to its users.

| Event | a46 | a47 |
|---|---|---|
| Material asset reloaded | Global epoch: every record of every scene re-resolves | `InvalidateMaterial`: its shared entries and only their dependent records |
| Editor shader override set, rebound or removed | Global epoch | `InvalidateRecord` for that entity's record, detected by binding version |
| Program unchanged by the reload | `vkDeviceWaitIdle`, program and pipelines destroyed and rebuilt | Program and pipelines kept; new parameter block only |
| Program changed | `vkDeviceWaitIdle`, pipelines rebuilt | New or shared program; old pipelines retired for `MAX_FRAMES_IN_FLIGHT` frames |
| Project root, a path resolving to another asset, model defaults, cache switched off | Global epoch | Global epoch (genuinely global) |
| Compatibility on reload | Always re-evaluated | Re-evaluated only when `CompatibilityInputKey` changes |

Measured per edit, with full frame coverage (`firstFrame`): 1 material and 1 record invalidated, 0 global invalidations.
- **Sometimes 2.** The `.hematerial` and `.hemshader` writes of one save can be seen as two reloads.
- **Scale.** The same held in the 4,000-object scene: 1 record of 4,000.

## 4. Shader compilation counts, before and after

| Workload | a46 | a47 |
|---|---|---|
| Runtime parameter edit, `Layered` (80 edits a46, 120 a47; `material.set` after a file edit) | 1 glslang compile per save | **0 compiles** (120/120 reused) |
| 2,000 materials sharing one graph, each saved once (`A47Shared`) | 2,000 compiles; 151–155 s, 75–80 ms per save | **1 compile** (79 ms of glslang), 1,999 reused; 138 s, 68 ms per save |
| The same 2,000 saved again with their `.hemshader` on disk | 2,000 compiles | 0 compiles (reused from the replaced file; `a47-shared-vvl`) |
| Constant (compile-time) edit, `Node_ConstantVec3` (10 edits) | 10 | 10 |
| Static Switch flip, structurally equal branches (`Node_StaticSwitchParameter`) | 1 per flip | 0 |

**Compile cost.** glslang takes 0.4–5.4 ms per graph for the raster and ray-traced builds (`MaterialGraphIRTests` bench: simple, random, layered).

**Where save time goes.** Saves take 30–90 ms in both versions. Most of it is outside shader compilation (document write, asset notification), and A4.7 does not change that part (section 10).

## 5. Material rebuild costs, before and after

**Pipelines per runtime parameter edit.**
- **a46:** one new program per edit. A value seen for the first time costs a cold driver compile of 470–555 ms in the frame that first draws it, then ~1 ms from the persistent pipeline cache.
- **a47:** 0 pipelines created in 120 edits.

**Pipelines per compile-time edit (a47).** One program per edit:
- 465–483 ms for SPIR-V the driver has never seen;
- 0.8–1.9 ms from the pipeline cache.

Asynchronous or prewarmed pipeline creation is not part of A4.7 (section 10).

**Records rebuilt per edit.**

| Scene | a46 | a47 |
|---|---|---|
| Graph scene | All 54 records (epoch) | 1 |
| Shared-graph scene | All 4,000 records | 1 |

The randomized registry test compares the selective cache with a cache rebuilt from scratch every frame: identical entries and programs, byte-identical registry data.

**Parameter update cost.** One block write per changed material, plus its 256-byte material entry, in the frame after the reload. In the shared scene, `S_7`'s block is 2 vec4s, so 32 bytes. Unchanged frames upload nothing (section 7).

## 6. Frame-time consistency

**Method.**
- The editor is vsync-bound (16.7 ms), so CPU frame time includes the wait.
- "Change window" means every frame from the change to 120 frames after it. a46 windows start when `material.set` returns (a46 has no `firstFrame`), so they can miss the change frame: they are a lower bound for a46's spikes.
- a47 windows start at the frame before the change, so they include the editor's own save, which runs on the UI thread. That is why a47 frame intervals reach 60–70 ms (≈ the save time) in every window. CPU frame time (renderer work per frame) is the comparable figure.

**Runtime parameter edits** (`Layered`, graph validation scene):

| Run | Edits | Change-window CPU max ms (median / p95 / max) | Edits with a renderer frame > 33 ms | Compiles / pipelines | Invalidations (material / record / global) |
|---|---|---|---|---|---|
| a46 (4 runs) | 80 | 34.1–35.2 / 36.5–555.3 / 36.5–555.3 | 57 of 80 (CPU frame or frame interval > 33 ms) | 1 per edit / 1 per edit | epoch |
| a47 (4 runs, window after the save) | 80 | 19.9–21.2 / 23.4–29.1 / 29.1 | 0 | 0 / 0 | 16–18 / 16–18 / 0 (some reloads landed before the window) |
| a47 (2 runs, window from before the change) | 40 | 20.5–21.9 / 23.0–26.1 / 26.1 | 0 renderer frames > 33 ms | 0 / 0 | 22 / 22 / 0 (each edit 1, sometimes 2) |

**Constant edits** (`Node_ConstantVec3`, 10 per run):

| Run | Result |
|---|---|
| a46 | 10 compiles; a 470–501 ms frame in each edit (cold driver compiles) |
| a47 `a47-ss` | 10 compiles; 465–483 ms frames, the same cold driver compile |
| a47 `a47-ss-2` and `a47-ss-3` | Pipeline-cache hits, 0.8–1.9 ms; no renderer frame over 24 ms |

**Shared-graph scene** (4,000 objects, top-down view, 10 graph and 10 flat edits per run):

| Measurement | a46 | a47 |
|---|---|---|
| Graph edits with a ≥ 489 ms frame | 7 of 10 (pipeline compiles) | 0 of 10. CPU max 24–53 ms, invalidations 1 (2 in two edits), 0 compiles, 0 pipelines |
| Flat edits, CPU max ms | 26–38 | 21–44 |
| Steady CPU median / p95 / max ms | 13.65 / 17.95 / 25.72 | 13.50 / 16.19 / 21.18 |
| Steady GPU median ms | 3.28 | 2.73 |

The shared scene has periodic CPU prepare peaks (p95 ≈ 12 ms) in both builds. They come from the 500 ms material path check over 4,000 paths. That is I1 behaviour, unchanged.

**Steady state across the rendering baseline** (interleaved, two rounds, 65 views, a46 → a47). Totals: CPU frame 71.79 → 72.74 ms (+1.3%), GPU 51.83 → 52.42 ms, CPU prepare 54.74 → 55.50 ms, sync 79.83 → 82.24 ms, scene opens 3,813 → 3,964 ms. Both builds have 0 uploads and 0 record misses in every view.

Almost all of the CPU difference is in `Outdoor_50000`:
- **eye** is +0.51 ms, but only in round 1 (4.69 ms against 3.64/3.67 for a46). Round 2 gives 3.65 ms, the same as a46.
- **edge** is slower in both rounds (6.16/6.49 against 5.98/5.82 ms), about +0.4 ms or +7%.

Other views move either way by 0.16 ms or less; `Indoor_25000`, for example, is 0.1–0.16 ms faster in a47. Sync is GPU and present wait, and it moves with the GPU timings.

The `Outdoor_50000` edge view is the one result that lines up with a possible regression. It was not investigated further. The steady-frame paths that A4.7 changes are a `graphParameterBase` write per material on rebuild and the parameter-buffer descriptor, and they cost nothing on unchanged frames (0 uploads, 0 rebuilds). A repeat run with more rounds would settle whether the difference is real.

Registry bytes in `VisNoShadow_25000` and `Vis_50000` go down from 34,445 to 34,165 B. Cache bytes go up by 32 B. The source of that change was not traced.

## 7. GPU upload and memory

| Measurement | Result |
|---|---|
| Unchanged frames | 0 material entries uploaded, 0 parameter bytes uploaded: graph scene (240 frames), shared scene (240 frames) and every parity view |
| Parameter edit | The edited block (32 bytes for the shared scene's 2-vec4 block) and one 256-byte material entry, in one frame |
| Parameter buffers | 8,192 bytes in the graph and shared scenes: 256 vec4s × 2 frames in flight, never grown. The 2,000 shared materials' distinct tilings fit in the initial capacity |
| Registry and cache, graph scene (a46 → a47) | Entries 32 → 35, registry 9,315 → 12,964 B, cache 8,928 → 10,872 B. Materials that differed only in baked parameters used to share one entry; they now point at their own blocks unless the values are equal. The cache adds the dependent lists |
| Registry and cache, shared scene (a46 → a47) | Entries 903 → 945, registry 327,339 → 328,683 B, cache 641,040 → 785,072 B (dependent lists for 4,000 records) |
| Compiled shader memory, shared scene | a46: 2,000 programs and 2,000 pipeline sets. a47: 1 program and 1 pipeline set |
| Dependent lists | Proportional to users: under churn each list stays ≤ 2 × users + 64 (test) |
| Lifecycle (5 scene-switch cycles, 10 Play cycles) | Per scene, registry bytes are the same from the second visit on and cache bytes from the third (no growth over the remaining cycles); a47-life, -2, -3 |

## 8. Automated test results

| Check | Result |
|---|---|
| Release build, all targets | Pass |
| Debug build, all targets | Pass (after the final change) |
| ctest Release | 90/90 (after the final change) |
| ctest Debug | 90/90 (after the final change) |
| `RenderMaterialRegistryTests` | Pass. New `TestParameterBlocks`: sharing, prefixes, release, reuse of freed space, change log and trimming, and a 20,000-step randomized run checking values, no overlap and bounded capacity. New `TestSelectiveInvalidation`: 1,000 records per material with only one material's users rebuilt; unused materials; records that moved; churn bound; per-record invalidation; deletion and slot reuse; scene switch; randomized per-material reloads, assignment changes and deletions compared each frame with a cache rebuilt from scratch |
| `MaterialGraphIRTests` | Pass. 5,170 recorded graphs (fixtures re-recorded for block reads), 0 mismatches. New: a parameter change keeps the program; block values; block reads; layout independent of node ids; a static switch between different structures changes the program |
| `MaterialCompatibilityTests` | Pass. New checks: the runtime parameter is a binding with its value; v2 round trip (parameters, surface hash); a version 1 file still loads; a parameter change reuses the program (compile counters); a constant change compiles; lowering declares the parameter with its node identity |
| `StandardMaterialCompilerTests` | Pass. New `ParameterBlocks`: base only when the program has parameters; values from the universal material by node; compile-time parameters ignored; fallback to compiled values |
| `RendererCompatibilityTests` | Pass. New `InputKey`: value edits keep the key; extensions, requirements, mesh data and graph structure change it; runtime parameter values do not. A value-only reload keeps its result (`kept` + 1, no evaluation) |
| `RenderProfilingTests` | Pass. New: `renderer.profile` `firstFrame` (starts there, waits for its frames, rejects 0, unrendered and overwritten frames) |

**Brief section 11 mapping.**

| Area | Coverage |
|---|---|
| Declaration and identity, layout, deduplication, independent values, updates without recompiling, static changes, texture bindings, topology | `MaterialGraphIRTests`, `MaterialCompatibilityTests`, `StandardMaterialCompilerTests` |
| Dependency invalidation, deletion and replacement, stale references, scene switching, randomized edits against a full rebuild | `RenderMaterialRegistryTests` |
| Hot reload | Library tests, plus the runtime edits below |
| Frames in flight | Retirement uses I1's `RetireIdleEntries`; checked at runtime under VVL |
| Play transitions and memory retention | Lifecycle runs (section 9) |

## 9. Visual and runtime validation

| Run | Result |
|---|---|
| Graph validation scene, a47 Release editor (VVL), vs a46 | Pixel-identical (max 0); 0 steady uploads; compatibility identical (59 compatible, 1 optional disabled, 3 fallback); exit 0; VVL 0; verify 0 |
| Same, Debug editor (VVL) | Pixel-identical to a46; exit 0; VVL 0 |
| Parameter edits, Release (VVL) | 6 edits: 0 compiles, 0 pipelines, 1 material and 1 record per edit; exit 0; VVL 0 |
| Parameter edits, Debug (VVL) | 4 edits: 0 compiles; VVL 0. The editor was killed after the run, like a46's Debug runs (pre-existing) |
| Static Switch flips (VVL) | 4 flips: 0 compiles, 0 pipelines; exit 0; VVL 0 |
| Shared-graph scene, 4,000 objects, 2,000 graph materials (VVL) | 0 compiles (reused from files); 10 graph and 10 flat edits; exit 0; VVL 0 |
| Shared-graph scene, a47 vs a46 capture | Pixel-identical (max 0, 2907×1347), with F_3 reset to its generated value in both projects (an earlier run had left it edited, which caused a 71-pixel difference on one sphere). Both runs exit 0; VVL 0; verify 0 |
| Release parity: 21 scenes, cache off/on, sweep, Play (3 scenes) | All captures identical off/on; VVL 0; verify 0. The first run did not exit within 60 s of the close request and was killed (exit -1); see below |
| Cross-check a46 → a47 (101 captures) | 92 identical. The 9 Play captures differ, matching a45 → a46 (Play captures vary between sessions; same scenes, similar magnitudes) |
| Release edits (material and shader overrides, instancing) | Identical off/on; identical to a46 (3/3); VVL 0. First run exit -1 (as above); rerun under VVL exit 0 |
| Release lifecycle (scene switching, repeated Play) | Same "entries vary" note as a46 (pre-existing); verify 0. First run exit -1; two reruns exit 0 |
| Debug editor: 5 scenes, Play, edits | Completed; VVL 0; verify 0; killed after the run like a46 (pre-existing) |
| Undo (Release) | The same pre-existing failure and timeout as a46 (undo after duplicate leaves the copy) |
| Particles, Probe GI, ray tracing vs a46 (VVL) | RT captures identical (6/6). Probe GI within 1 level (max 1, settling). Particles differ by 0.03–0.06% of pixels, like a45 vs a44 (simulation timing differs per run). Exit 0; VVL 0; verify 0 |
| Material Editor preview, through the UI | Opened `UiParam` (Vector2 Parameter → Texture Sample UV → Saturate) from the Content Browser, selected the parameter node and typed new X values into the details spin box. The preview sphere changed without reopening (blue at X 0.2, purple at 0.5, 0.75, 3 and 8; `a47/uiparam/cmp-0.2-0.5.png`). `material.compile_stats` stayed at `compiled` 1 (the compile when the editor opened) through every edit and the save; the save reused the program (`reused` 2). The saved file holds the new value and its `.hemshader` was rewritten. Exit 0; VVL 0. The details row for this node is labelled "Vector3" (an existing label, not changed in A4.7) |
| Packages, pkgproj-s4, Development and Release (11 scenes × cache off/on) | Both package (exit 0); players match the builds; 44/44 runs exit 0, VVL 0, verify 0, fatal 0 |
| Packages, pkgproj-a47 (54 graph materials, version 2 programs) | Both package; 4/4 runs exit 0, VVL 0, verify 0; 2 compatibility reports (Transform, Triplanar), as in a46 |

**Exit -1 in three Release runs of the first chain.** In `a47-par`, `a47-edits` and `a47-life` the editor never logged a close event and was killed after 60 s. a46 exited 0 in the same runs.
- **Reruns.** The same sequences run five more times (parity once, edits twice, lifecycle twice) all exited 0. The editor was responding at close.
- **Likely cause.** It owns a visible `PseudoConsoleWindow` beside its Qt window, and `Process.CloseMainWindow` sends WM_CLOSE to whichever of the two Windows reports as the main window. A harness-side cause is therefore plausible.
- **Not proven.** The harness now records the close target and retries on the Qt window, and none of the later runs needed the retry. This is not proven to be harness-only.

**Mesh inputs.** Mesh inputs stay Unverified, as documented in the architecture (section 8): `Vertex` is a fixed layout and sources do not record authored attributes. No run reports mesh compatibility as verified.

## 10. Remaining limitations

**Editor and pipelines.**
- **First draw of a new program.** It still compiles its pipelines on the driver in the frame that first draws it: 465–483 ms cold, about 1 ms from the persistent pipeline cache. This affects compile-time edits and new graphs, not runtime parameters. Asynchronous or prewarmed pipeline creation is not done.
- **Save cost.** An editor save costs 30–90 ms on the UI thread, independent of shader compilation (document write and asset notification). A4.7 removed glslang from it for runtime parameters, not the rest.
- **Double reloads.** One save can be seen as two reloads, when the `.hematerial` and `.hemshader` writes land in different checks: 2 invalidations instead of 1. Harmless, but double work.

**Format and storage.**
- **Version 1 files.** They keep baked values until the material is saved again. Nothing recompiles a project automatically; that belongs to A4.8 cooking.
- **Stale hand edits.** A hand edit of a `.hematerial` that changes only runtime values is drawn correctly without the editor (values come from the universal material by node). A hand edit that changes structure leaves a stale program until saved, as before.
- **Unbatched equal values.** Materials with equal flat values but different parameter values no longer share a registry entry, so they do not batch together. That is correct, but it is three more entries in the graph scene.
- **Stage and size.** The parameter buffer is fragment-stage only, with up to 4,096 parameters per program.

**Validation.**
- **Mesh compatibility.** Still unverified (no attribute presence in mesh data).
- **Hardware.** AMD and Intel validation remains an outstanding A4 release gate.

## 11. Recommendations for A4.8

**Cooking.**
1. **Cook programs and blocks.** Cook the program/binding split. A cooked package can store one program per identity and per-material bindings (textures, parameter values) as data, recompiling version 1 programs and dropping duplicate SPIR-V. In the shared scene that is 1 program instead of 2,000.
2. **Prewarm pipelines.** Record each package's program identities and create their pipelines at load (or prewarm the pipeline cache), so a first draw never pays the 465 ms cold compile.
3. **Record mesh attributes.** Record mesh attribute presence when cooking meshes, so mesh compatibility can become verified.

**Editor.**
4. **One reload per save.** Write `.hemshader` before `.hematerial`, or coalesce the two notifications, so a save is one reload.
5. **Asynchronous pipelines.** Move pipeline creation for new editor programs off the frame (draw with the standard surface until ready). That is the remaining editor spike after this milestone.
