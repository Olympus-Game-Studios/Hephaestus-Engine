# A5.1 report: pipeline preparation and frame pacing

Status: implemented 2026-12-24, **not committed**, awaiting review. A5.2 has not started. Baseline: A4.8 (3151844), built from a detached worktree for every A/B comparison. Hardware: RTX 4090, driver 621.47, Vulkan SDK 1.4.363.0, Windows 11. Design: [PIPELINE_PREPARATION_ARCHITECTURE.md](PIPELINE_PREPARATION_ARCHITECTURE.md). Plan: [STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md](STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md). Charter: [HEPHAESTUS_PERFORMANCE_CHARTER.md](HEPHAESTUS_PERFORMANCE_CHARTER.md).

## 1. Milestone sequence

A5.1 pipeline preparation and frame pacing (this report); A5.2 incremental render-scene sync (I5); A5.3 cached draw items and opaque order (I4 A+B); A5.4 contained render-pass extraction (R5 A subset); A5.5 GPU resource lifecycle and residency (L1, L2, L5, L3); A5.6 Standard correctness (SF1, SF2, skinned graph shaders, mesh attributes); A5.7 performance diagnostics and workflows; A5.8 load-time and lifecycle follow-ups (L4, L6, parallel material loading); A5.9 final validation with AMD and Intel. Dependencies, independent items and later work are in the [plan](STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md).

## 2. Pipeline audit

Every Standard pipeline except one family is created at renderer init and on swapchain recreation: surface (all blend modes, ray-traced variants), skinned, shadow and masked shadow, tone map, bloom, ID and outline, gizmos, skybox, HephaestusUI, probe compute. **Material graph programs were the only pipelines created during gameplay**: on a program's first visible draw, and again for every program after any swapchain recreation (which destroys them). A graph set's key is the program identity (`MaterialProgramKey`: source hash, surface hash, interface version; parameters and textures excluded since A4.7) plus the ray-traced variant flag; vertex layout is fixed and viewport/scissor dynamic, so a set built ahead of time is exactly the set the draw would build. Full audit: [architecture §1](PIPELINE_PREPARATION_ARCHITECTURE.md#1-audit-where-standard-creates-pipelines).

## 3. Strategy

Prepare where requirements become known, before recording, in parallel ([architecture §2](PIPELINE_PREPARATION_ARCHITECTURE.md#2-strategy)):

- **Packaged scene load:** `GameMain` synchronizes the render scene after meshes load and calls `EngineFrameRenderer::PrepareScene` (scene lifecycle stage `renderPrepare`), at startup and on reload.
- **Editor scene open, and new requirements in both hosts:** each `RenderFrame` asks `RenderPreparationTracker` (renderer-independent, `engine/Render/RenderPreparation`) what changed since the last preparation, using the render scene's monotonic content stamp: nothing, the whole scene, or the records stamped since. Their materials resolve exactly as drawing resolves them; programs of visible rigid records are marked needed; pending sets build on worker threads (automatic: half the hardware threads, 1–8; `HEPHAESTUS_PIPELINE_PREPARE` sets the count, `0` restores A4.8).
- **Hot reload, Material Editor overrides, swapchain recreation:** mark the program(s) pending; the next frame prepares them before recording.
- **Late requirements:** a set no preparation saw is built at draw time exactly as before, logged as unexpected with material, program, pass and frame, and counted (`pipelinesDrawTimeTotal`). Rendering is never skipped and no material is drawn with another's pipelines.
- **Pipeline cache:** unchanged persistent `VkPipelineCache`; creation feedback (Vulkan 1.3) now counts application cache hits and misses.

**Frame pacing fix found during measurement.** The editor rechecked every material file and model default it had ever resolved, all in one frame every 500 ms, never forgetting earlier scenes. A5.1 forgets them on a scene change, spends at most 0.25 ms per frame on rechecks, and the packaged game does not recheck at all (`SetAssetChangeChecks(false)`). See §5.3.

**Fallback review (brief §8).** A cooked program that is missing, stale or unreadable at runtime is never compiled (the game has no compiler). Before A5.1 it was always drawn with its surface values, even when its author chose the `diagnostic` fallback, which disagreed with compatibility's own substitute rule. It now takes the author's fallback: diagnostic material for `diagnostic`, otherwise the surface values. Build time versus runtime is documented in [MATERIAL_COOKING_ARCHITECTURE.md §7](MATERIAL_COOKING_ARCHITECTURE.md#7-pipelines).

### Code changes

| Area | Change |
|---|---|
| `engine/Render/RenderPreparation.*` (new), `RenderScene::ContentStamp()` | change scope from content stamps |
| `EngineFrameRenderer` | `PrepareScene`, per-frame preparation, parallel `buildProgramPipelines`, draw-time fallback logging, `needed`/pending tracking through reloads, overrides and swapchain recreation, preparation statistics, recheck budget and scene pruning, `SetAssetChangeChecks`, author fallback for unreadable programs |
| `VulkanPipeline::CreateSurfacePipelines` | documented thread-safe for different outputs; exceptions become a failed build |
| `CompiledMaterialShader` | `MaterialProgramKey` (the key formula, shared with tests) |
| `RenderProfiling`, `VulkanDevice`, Gfx modules | `CreateShaderModuleCounted`; creation feedback hit/miss counting; new frame sample fields |
| `RendererDiagnostics` | `pipelinePreparation`, `costs.shaderModules`, `costs.pipelineCacheFeedback`, profile `spikes` and `pipelineFrames`, per-frame pipeline fields |
| `GameMain` | `renderPrepare` stage at startup and reload; asset rechecks off |
| `EditorMainWindow` | overlay "Late pipelines N" |
| Tests | `RenderSceneTests` preparation tracking (scene, none, move, spawn, material change, destroy, other scene, second scene, reset); `MaterialCookTests` program key (parameters and textures share a key; graph, surface and interface changes do not) |

## 4. Frame and first-use measurements

**Editor, first visibility** (A4.5 graph scene, camera opened facing away, then turned to the 54 graph materials; `a51-firstuse-*`):

| | Sets built before the turn | Built at draw time on the turn | Turn frame |
|---|---|---|---|
| Preparation off (A4.8 behaviour) | 0 | 44 main pass + 1, all in frame 722 | one 35.3 ms stall (pipelines alone) |
| A5.1 | 45 at scene open (longest set 2.4 ms, 50 ms summed over threads) | 0 | no pipeline work; profile max 19.4 ms at vsync (16.1 ms median) |

The 45 sets (not the 30 the packaged game drew on frame 1 in A4.8) are every program a visible rigid record uses; A4.8 built the other 15 later, when they first came into view.

**Hot reload and edits** (`a51-ss-vvl`, `a51-pe-*`): each structural graph edit compiled one program and was prepared as "new requirements" before its first draw (5 passes, 1 set each); 0 draw-time builds. Parameter edits: 0 compiles, 0 pipelines and no global invalidation, as in A4.8 (21 per-material invalidations per 20 edits; A4.8 22; the one-invalidation difference was not investigated). Change-window CPU max: A4.8 20.4–20.5 ms median, A5.1 18.8–19.6 ms. Every edit in both builds still has one frame interval above 33 ms (63–81 ms): the editor's save path, outside A5.1.

**Validation runs:** 0 draw-time builds in every editor run (Release and Debug) and every packaged run.

## 5. Startup, scene load and steady state against A4.8

### 5.1 Packaged startup (A4.5 graph package, Release, 3 interleaved rounds, no validation layers, medians)

| Variant | App cache | Start to Ready | Scene open | `renderPrepare` | Prepared (materials / pipelines) | Draw-time sets (ms) | Frame 1 CPU |
|---|---|---|---|---|---|---|---|
| A4.8 | warm | 427 ms | 37.7 ms | — | — | 30 (23.3) | not logged by A4.8 |
| A5.1 off (A4.8 path) | warm | 418 ms | 37.9 ms | — | — | 30 (23.3) | 74.1 ms |
| **A5.1** | warm | 471 ms | 95.3 ms | 57.3 ms | 45 sets, 50.6 / 6.6 ms, 180 hit / 0 miss | 0 | **3.9 ms** |
| A5.1 serial | warm | 488 ms | 116.2 ms | 78.5 ms | 45 sets, 46.1 / 32.3 ms | 0 | 3.8 ms |
| A4.8 | cold | 341 ms | 37.6 ms | — | — | 30 (26.2) | — |
| A5.1 off | cold | 338 ms | 37.2 ms | — | — | 30 (25.3) | 80.0 ms |
| **A5.1** | cold | 410 ms | 100.8 ms | 63.5 ms | 45 sets, 56.3 / 7.3 ms | 0 | **3.8 ms** |

Reading: A5.1 moves the first frames' work into scene load and shortens it: frame 1 goes from 74–80 ms (material loads plus 30 pipeline sets) to 3.8–3.9 ms, and scene load grows by about 60 ms. Parallel building makes the pipeline share 4.6–4.9× faster than serial (6.6–7.3 vs 32–34 ms); material loading (36–56 ms, on the calling thread) is now the dominant preparation cost (follow-up: parallel material loading, A5.8).

**Library package** (pkgproj-a48lib: 3,051 materials and 1,045 programs packaged, scene uses 45; A4.8 = the same package with the A4.8 game executable, since A5.1 does not change packaging): A5.1 warm 450 ms to Ready, scene open 78.4 ms, `renderPrepare` 43.3 ms (36.1 / 7.0), frame 1 3.9 ms; A4.8 412 ms, 37.4 ms, 30 draw-time sets. Preparation cost follows what the scene uses, not the library size.

**Cache conditions.** "Warm" = persistent application cache loaded; "cold" = `HEPHAESTUS_PIPELINE_CACHE=0`. The NVIDIA driver's own shader cache was warm in every run; **a cold driver cache was not tested** (it would need driver settings changed). Cold application cache starts faster than warm in both builds (about 80 ms): loading the 45 MB user cache file costs more than it saves when the driver cache is warm. The file accumulates every project's pipelines and is never pruned (follow-up).

### 5.2 Editor steady state (interleaved A4.8, A5.1, A5.1, A4.8; 9 scenes in one session each, MaterialAssets_5000 before ShadowLights_10000; mean of 2 runs)

| Scene / view | CPU median A4.8 / A5.1 ms | p99 A4.8 / A5.1 | max A4.8 / A5.1 |
|---|---|---|---|
| Bench_Static 0 | 0.40 / 0.40 | 0.79 / 1.07 | 0.87 / 1.26 |
| Bench_Static 1 | 0.39 / 0.40 | 0.79 / 0.99 | 1.05 / 1.25 |
| Bench_Animated 0 | 0.76 / 0.76 | 1.26 / 1.69 | 1.37 / 1.85 |
| Bench_Transparent inside | 0.42 / 0.41 | 0.82 / 0.83 | 0.92 / 1.31 |
| Bench_Transparent edge | 0.37 / 0.37 | 0.76 / 0.94 | 0.83 / 1.02 |
| Bench_Materials_5000 0 | 0.61 / 0.60 | 0.77 / 0.76 | 0.84 / 0.82 |
| Bench_SharedMaterials_25000 all | 2.11 / 2.06 | 2.72 / 2.48 | 2.98 / 2.82 |
| Bench_SharedMaterials_25000 half | 1.63 / 1.63 | 2.11 / 1.98 | 2.41 / 2.14 |
| Bench_SharedMaterials_25000 tenth | 1.40 / 1.39 | 1.82 / 1.79 | 1.96 / 2.01 |
| Bench_SharedMaterials_25000 none | 0.84 / 0.81 | 1.12 / 1.06 | 1.27 / 1.18 |
| Bench_MaterialAssets_5000 all | 0.70 / 0.81 | 2.35 / 1.17 | 2.50 / 1.41 |
| Bench_MaterialAssets_5000 half | 0.63 / 0.79 | 2.09 / 1.00 | 2.62 / 1.04 |
| Bench_MaterialAssets_5000 tenth | 0.58 / 0.72 | 2.07 / 0.97 | 2.52 / 1.08 |
| Bench_MaterialAssets_5000 none | 0.29 / 0.41 | 1.63 / 0.60 | 1.95 / 0.68 |
| Bench_ShadowLights_10000 overview | 1.74 / 1.58 | 4.63 / 1.87 | 5.59 / 2.17 |
| Bench_ShadowLights_10000 street | 1.72 / 1.56 | 4.49 / 1.89 | 5.55 / 2.02 |
| Bench_Vis_50000 all | 5.40 / 4.48 | 20.60 / 6.19 | 26.55 / 6.32 |
| Bench_Vis_50000 half | 5.02 / 3.49 | 14.33 / 4.95 | 16.70 / 5.24 |
| Bench_Vis_50000 tenth | 4.61 / 2.99 | 10.72 / 4.81 | 11.49 / 5.49 |
| Bench_Vis_50000 none | 3.36 / 1.95 | 10.36 / 2.98 | 11.91 / 3.20 |
| Bench_Outdoor_50000 eye | 4.68 / 4.51 | 18.26 / 5.71 | 21.82 / 6.25 |
| Bench_Outdoor_50000 edge | 7.24 / 6.03 | 17.22 / 8.84 | 17.82 / 10.68 |
| Bench_Outdoor_50000 overview | 6.21 / 4.77 | 12.47 / 6.34 | 14.31 / 7.09 |
| Bench_Animated play (Play) | 0.20 / 0.16 | 7.32 / 0.27 | 12.34 / 0.35 |

Sum of the 24 medians: A4.8 51.32 ms, A5.1 43.07 ms (−16.1%). **This is not a general speed-up.** The scenes opened after MaterialAssets_5000 (ShadowLights, Vis_50000, Outdoor_50000, Play) carried 5,000 stale material file rechecks in A4.8; that is where p99 and maximum fall most (Vis_50000 all p99 20.6 → 6.2 ms, Play p99 7.3 → 0.27 ms) and it is the transition fix of §5.3. Scenes before it are equal in median; their p99 rises 0.2–0.4 ms in Static and Animated (rechecks of a few hundred files now spread over several frames instead of one frame per half second; the 300-frame windows are shorter than the half-second interval, so A4.8's single-frame spike often fell outside them). MaterialAssets_5000 median +0.1 ms (bounded rechecks, §5.3).

**Large scenes opened alone** (fresh session per scene, interleaved A4.8, A5.1, A5.1, A4.8): Vis_50000 all 4.77 / 4.80 ms median, tenth 2.84 / 2.98, none 1.76 / 1.84, half 3.42 / 4.24; Outdoor_50000 eye 3.93 / 4.35, edge 6.53 / 6.16, overview 4.57 / 4.44 (A4.8 / A5.1). Work counters are identical (instances, batches, uploads, preparation 0 ms and material resolve 0 ms per frame in A5.1). The Vis_50000 half difference is in batch building, render-scene sync and GPU pass time, none of which A5.1 changes, and the A5.1 half runs ran at lower GPU clocks (median 1,710 and 1,920 MHz against 2,205 and 2,130). So with a scene opened alone A5.1 is equal to A4.8 within run-to-run variation, and the steady battery's improvement on these scenes comes from what A4.8 carried over from earlier scenes, not from faster rendering. The p99 and maximum part is the half-second recheck burst; why A4.8's median was also 0.2–1.4 ms higher after the switch was not isolated (a burst every half second alone would not move a median).

### 5.3 Scene transitions

Opening ShadowLights_10000 after MaterialAssets_5000 (A5.1 editor before and after the recheck fix, `a51/pathcheck`):

| Run | Median | p99 | Max | Material resolve max |
|---|---|---|---|---|
| ShadowLights alone | 1.53 ms | 1.81 ms | 1.92 ms | 0.03 ms |
| After MaterialAssets_5000, before the fix | 1.63 ms | 10.17 ms | 14.76 ms | 13.1 ms |
| After MaterialAssets_5000, A5.1 | 1.59 ms | 1.90 ms | 2.16 ms | 0.01 ms |

MaterialAssets_5000 itself: p99 2.15 → 1.17–1.22 ms, max 2.7 → 1.43–1.45 ms; its median rises 0.66 → 0.80–0.86 ms because rechecking its 5,000 files now runs a bounded 0.25 ms in most frames instead of in one frame per half second (editor only; follow-up: file change notifications).

### 5.4 Memory

Peak VMA usage identical (326,156,288 B in both builds across the steady battery). Pipelines are driver allocations outside VMA; A5.1 creates at load the 15 sets A4.8 would create on first view, and no others.

## 6. Validation

| Check | Result |
|---|---|
| Release build | exit 0 |
| Debug build | exit 0 |
| Release `ctest` | 91/91 passed |
| Debug `ctest` | 91/91 passed |
| Release editor, graph validation (VVL) | capture identical to A4.8 (max 0); exit 0; VVL 0; verify 0 |
| Release editor, parameter edits, structural edits, shared library (VVL) | exit 0; VVL 0; verify 0 |
| Release editor parity (21 scenes, sweep, Play; VVL) | 92 identical to A4.8, 9 different: the Play captures, which differ per session (as in A4.8); exit 0; VVL 0; verify 0 |
| Release editor edits | 3/3 identical to A4.8 |
| Lifecycle (2 sessions) | exit 0; verify 0 |
| Undo | the known failure only (undo after duplicate leaves the copy, A4.5–A4.8), then the script's own crash killed the editor, as in A4.8 |
| Particles, Probe GI, ray tracing (VVL) | RT 6/6 identical; GI within 1 level; particles differ from A4.8 by 0.02–0.045% of pixels, and a second A5.1 session differs from the first by the same amount (0.02–0.047%): simulation timing; exit 0; VVL 0 |
| Debug editor: graph validation, parameter edits (VVL) | capture identical to A4.8's Debug capture; exit 0; VVL 0 |
| Debug editor: 5 scenes, Play, edits (VVL) | 42/42 captures identical to A4.8; then the known Debug `asset.trash` automation timeout (A4.6–A4.8), editor killed by the script (exit −1) |
| Packages, pkgproj-s4, fresh Development and Release | packaged exe matches the built one; 11 scenes × cache off/on × 2 configs = 44 runs: exit 0, VVL 0, verify 0, 0 draw-time builds |
| Packages, A4.5 graph project, fresh Development and Release | 45 sets prepared at scene load, 0 draw-time builds, 2 known compatibility reports, exit 0, VVL 0 |
| Package, library project, Release | as the graph package |

Covered: preparation, keys, reuse (shared programs), dependency changes (structural edit), invalidation, scene switching, dynamic material changes, late requirements (draw-time path exercised with preparation off), resource destruction (swapchain recreation path; lifecycle runs), graph rendering, materials, instancing, transparency and alpha test, animated characters, shadows, particles, Probe GI, ray tracing, clean shutdown. **Not covered:** custom shader overrides by an automated test (as in A4.8); swapchain recreation was not driven by automation in a measured run (the path rebuilds through the same preparation); diagnostic fallback for an unreadable cooked program was not exercised in a package (no test deletes a program); a cold driver cache; AMD and Intel.

## 7. Visual regression

No intended visual change. All non-Play Release and Debug captures are pixel-identical to A4.8; Play and particle differences match their session-to-session variation.

## 8. Remaining limitations

- Material loading during preparation is serial (36–56 ms of the 43–63 ms on the graph package).
- Skinned graph programs are not prepared (skinned parts draw with the standard surface; A4 limitation).
- Swapchain recreation still destroys and rebuilds every graph set (now prepared before the next frame instead of at draw time; keeping them needs render-pass compatibility work, A5.4).
- The editor still polls material files (bounded to 0.25 ms per frame); file change notifications are a follow-up.
- The persistent pipeline cache grows without bound across projects (45 MB here) and costs about 80 ms to load.
- Every editor edit still has one frame interval above 33 ms from the save path (A4.8 alike).
- A4 limitations tracked in the plan: AMD/Intel, skinned graph shaders, mesh attribute verification, custom shader tests, incremental packaging speed, intermittent editor exit, undo after duplicate, Debug `asset.trash` timeout.

## 9. A5.2 recommendation

I5 A: first explain the 8–25% sync increase measured between S4 and I1, then skip records whose source components did not change, with full polling selectable and `HEPHAESTUS_RENDER_SCENE_VERIFY` as the parity check. It is independent of A5.1, the largest CPU cost left at scale, and gives A5.3 the change tracking cached draw items need.
