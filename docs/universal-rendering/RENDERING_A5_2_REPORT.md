# A5.2 report: incremental render-scene synchronization

Status: implemented 2026-12-25, awaiting review. Baseline: A5.1 (commit 5c3e0c4, approved). Design: [INCREMENTAL_RENDER_SCENE_ARCHITECTURE.md](INCREMENTAL_RENDER_SCENE_ARCHITECTURE.md). Conditions: RTX 4090 (driver 621.47), i9-13900KF, Windows 11 Pro 26300, Release builds, no driver or clock setting changed. A5.1 binaries were built from 5c3e0c4 in a separate worktree; every comparison was run interleaved.

## 1. Confirmed bottlenecks

### What the sync spends its time on

Ablation of the A5.1 loop: one part removed at a time from a temporary build, Vis-like ladder scene, 50,000 objects, nothing changing, 3 runs each. The full loop took 4.30–4.39 ms.

| Removed | No-op sync | Saved |
|---|---|---|
| nothing | 4.30–4.39 ms | — |
| memory estimate (walked every slot) | 3.94–4.02 | ~0.4 |
| object flags (3 sparse lookups) | 4.21–4.31 | ~0.1 |
| tag compare | 4.22–4.25 | ~0.1 |
| material value compare only | 2.91–3.30 | ~1.3 |
| content and material compare | 2.28–2.41 | ~2.0 |
| flags, tag, content, material, memory estimate | 1.74–1.96 | ~2.5 |

The remaining ~1.8 ms is traversal, the transform compare, record and node touches, world resolution, the removal scan and the ordered list.

- **The cost is reading memory.** Each entity reads about 1.3 KB across its components, record, transform node, heap strings, mesh-part and material-path vectors and the record's material copy (about 280 B, compared field by field with the component). That is about 65 MB per frame at 50,000 objects.
- **Cost per object grows with scene size:** 56 ns at 10,000 objects, 80 ns at 50,000 (cache misses once the data exceeds the 36 MB L3).
- **Less arithmetic does not help.** A first implementation removed the memory estimate, the scans and every per-sync write (stamps, unchanged stores). It measured 4.0–4.4 ms against 4.0–4.6: within noise. Only reading the bytes faster (several cores at once) or not reading them changes the number.

### The 8–25% S4 → I1 increase

- **Same binary, large spread.** The same A5.1 microbenchmark binary on the same scene, in 12 separate processes, measured 3.95, 3.97, 4.04, 4.11, 4.30, 4.39, 4.44, 4.49, 4.69, 4.81, 4.82 and 4.86 ms. That is a 23% spread with identical code and data. The A4.1/4.2 report already found the editor sync bimodal (about 5.0 or 5.4–6.6 ms at Vis_50000), with A4.2 landing in the slow mode more often.
- **Heap placement tested, no effect.** Heap placement was tested directly. Fragmenting the heap before building the scene, and lengthening the mesh path past the small-string limit (as `builtin://sphere` is in the Vis scenes), moved results within the same 3.9–5.3 ms band, with no consistent direction.
- **Not renderer cache pressure.** S1, with a very different and heavier renderer, measured the same sync as S3 and S4. That rules out the earlier hypothesis that I1's 4 MB record cache crowds the sync's data.
- **No source to bisect.** I1 added one field (`contentSync`) and one compare. The S4 source does not exist separately in git (squashed into 1d192b9), so the two cannot be bisected.

**Confirmed:** a memory-bound sync whose time varies by about ±12% between processes depending on where its data lands. The S4 → I1 difference sits inside that variation. **Not confirmed:** any single code change from S4 to I1 as the cause. Nothing found suggests one. A5.2 removes the sensitivity's size rather than its cause: the editor's Vis_50000 sync p99 spread fell from 6.4–7.1 ms to 2.3–2.5 ms.

## 2. Architecture

See the design document. In short, each pass is split into two phases:

1. **Classify:** a read-only comparison of every entity with its record on worker threads (`ParallelFor`, chunks of at least 4,096 entities, at most 8 chunks).
2. **Apply:** runs in view order on the owning thread, and only for records that are new, changed, parented (world resolved in order) or unsure.

Also changed:
- The full path is the A5.1 code. Records whose content matched skip their content compare there and run only the transform, model and bounds work.
- No per-sync stamps. Removal scans run only when live counts exceed visits.
- The model matrix is recomputed only when its inputs can have changed.
- The memory estimate is refreshed only after changes.
- New per-sync `ChangedObjects()`, `DestroyedObjects()` and stats `entitiesVisited`, `recordsUpdated`, `removalScan`.

| File | Change |
|---|---|
| `engine/Render/RenderScene.h/.cpp` | `ParallelFor`, `contentMatches`, `SamePose`, classify and apply phases in `syncTransforms` and `syncObjects`; count-based removal; conditional writes; root nodes without memo; `TransformNode::world` last, `seenSync` removed; cached record heap estimate; change lists and stats; `HEPHAESTUS_RENDER_SCENE_FULL_SCAN`, `HEPHAESTUS_RENDER_SCENE_THREADS` |
| `engine/Tests/RenderSceneTests.cpp` | `UnchangedSceneWritesNothing`, `InPlaceWritesAreFound`, `BoundsSourceRevisionUpdatesEveryRecord`, `LargeRandomEditsMatchFreshExtraction`; benchmark lines for editor data and work counters |

No renderer, shader, scene format, material or editor code changed.

## 3. Change tracking and correctness guarantees

- **Detection is complete by construction.** Every render-relevant byte is compared every sync: transforms, flags (including Character, CharacterController and dynamic body), mesh fields and paths, applied materials, name, material copy, pose palette. Anything that changes them is seen: C++ systems, Lua, C++ scripts and plugins through the registry, animation, physics, the editor, undo and redo, Play transitions, hot reload (mesh bounds revision), scene activation and unload (identity and generation reset).
- **Write-signal tracking rejected.** The audit counted:
  - non-const access sites: TransformComponent 152 in 29 files, MeshRendererComponent 72 in 21, TagComponent 44 in 20, CharacterComponent 47 in 12, LightComponent 16 in 5, MaterialComponent 4 in 5;
  - 3 uses of `patch`/`replace`/`on_update`;
  - Lua writes such as `MeshRendererComponent::visible` through a reference (`LuaScriptEngine.cpp:4787`);
  - `ScriptBase::GetScene()`, which gives C++ scripts and plugins the whole registry.

  Skipping entities on notifications would miss real writes, so A5.2 does not do it.
- **Skipping is only for proven matches.** A record skips the apply step only when the comparison proved it equal. Structural removals use exact counts (each visit matches one live record or node) and check entity validity when they differ.
- **Fallback and verification:**
  - `HEPHAESTUS_RENDER_SCENE_FULL_SCAN=1` sends every record down the A5.1 path, with scans and recomputation every sync.
  - `HEPHAESTUS_RENDER_SCENE_VERIFY=N` compares with a fresh full extraction, independent of incremental state. Every validation session in section 6 ran with `N = 1`.
- **Tests:**
  - Unchanged scenes write nothing (`changedSync` stable over 3 syncs, empty change lists, no removal scan, 2N entities visited).
  - In-place writes are found, each sync compared against a fresh extraction: same-length edits of heap strings in the tag, mesh path, material path and texture path; material value set and set back; flag; authored bounds; scale; dynamic body added, then made static.
  - A mesh-bounds revision updates all 9,000 records.
  - 120 random steps, each with 1–24 edits of 14 kinds on 9,000 entities with characters, poses, runtime-generated meshes and hierarchy. Every step is compared against a fresh extraction, and every edited record must appear in `ChangedObjects`. Debug runs 12 steps.
  - The existing hierarchy, Play, scene switch, deletion and reuse, animation, preparation and random-edit tests.
  - **Mutation check:** making `contentMatches` ignore material values failed 170 checks; treating parented records as clean failed 168.

## 4. Before and after

### Microbenchmark (`RenderSceneTests` `LargeSceneScalability`, ladder scene, every 10th entity parented, 5 interleaved rounds, medians)

| Objects | No-op | No-op, editor data | 10% moving | All moving | Churn 100+100 | Extract | Memory |
|---|---|---|---|---|---|---|---|
| 100 | 0.005 → 0.004 ms | 0.006 → 0.005 | 0.006 → 0.006 | 0.015 → 0.016 | 0.040 → 0.038 | noise (0.04–0.17 both) | 102 → 100 KiB |
| 1,000 | 0.044 → 0.041 (−8%) | 0.053 → 0.049 | 0.058 → 0.054 | 0.147 → 0.156 (+6%) | 0.081 → 0.076 | 0.64 → 0.57 | 882 → 866 KiB |
| 5,000 | 0.244 → 0.210 (−14%) | 0.276 → 0.251 | 0.296 → 0.285 | 0.726 → 0.812 (+12%) | 0.282 → 0.277 | 2.77 → 2.46 | 4.3 → 4.3 MiB |
| 10,000 | 0.482 → 0.286 (−41%) | 0.573 → 0.365 | 0.619 → 0.446 (−28%) | 1.485 → 1.533 (+3%) | 0.550 → 0.396 (−28%) | 5.5 → 5.2 | 9.2 → 9.0 MiB |
| 25,000 | 1.753 → 0.765 (−56%) | 1.847 → 0.897 | 2.022 → 1.111 (−45%) | 4.220 → 3.905 (−7%) | 1.831 → 0.938 (−49%) | 13.4 → 13.6 | 21.8 → 21.4 MiB |
| 50,000 | 4.631 → 1.741 (−62%) | 4.585 → 1.900 (−59%) | 4.986 → 2.486 (−50%) | 9.280 → 8.295 (−11%) | 4.295 → 2.130 (−50%) | 29.1 → 30.2 | 46.4 → 45.5 MiB |

Churn includes the ECS edits. Extraction (first sync) is the same work as before plus the classify pass; its run-to-run variation (28.6–31.7 ms vs 29.1–30.8 ms at 50,000) covers the difference.

### Editor, steady state (2 interleaved rounds per build: A5.1, A5.2, A5.2, A5.1; 60 warm-up and 300 measured frames per view; means of the two rounds' medians)

| Scene / view | Sync median | Sync p99 | CPU frame (renderer) | Frame interval |
|---|---|---|---|---|
| Bench_Static 0 | 0.03 → 0.03 ms | 0.05 → 0.05 | 0.40 → 0.40 | 0.46 → 0.46 |
| Bench_Animated 0 | 0.03 → 0.03 | 0.05 → 0.05 | 0.76 → 0.76 | 0.82 → 0.82 |
| Bench_Materials_5000 | 0.31 → 0.28 | 0.47 → 0.40 | 0.61 → 0.58 | 0.96 → 0.89 |
| Bench_MaterialAssets_5000 all | 0.27 → 0.24 | 0.37 → 0.35 | 0.77 → 0.83 | 1.10 → 1.12 |
| Bench_ShadowLights_10000 overview | 0.79 → 0.46 | 1.19 → 0.70 | 1.60 → 1.61 | 2.45 → 2.11 |
| Bench_SharedMaterials_25000 all | 1.74 → 0.77 | 2.34 → 0.99 | 2.08 → 1.97 | 3.93 → 2.81 |
| Bench_Vis_25000 all | 2.42 → 0.91 | 3.07 → 1.17 | 2.21 → 2.08 | 4.76 → 3.06 |
| Bench_Vis_25000 none | 2.30 → 0.81 | 2.99 → 1.10 | 0.93 → 0.86 | 3.42 → 1.74 |
| Bench_Indoor_25000 overview | 2.59 → 0.99 | 3.38 → 1.22 | 2.26 → 2.16 | 5.04 → 3.23 |
| Bench_Vis_50000 all | 5.40 → 2.24 | 6.91 → 2.46 | 4.45 → 4.23 | 10.11 → 6.57 |
| Bench_Vis_50000 none | 5.37 → 1.98 | 6.57 → 2.26 | 1.92 → 1.81 | 7.59 → 3.90 |
| Bench_Outdoor_50000 edge | 5.69 → 2.30 | 7.09 → 2.55 | 6.46 → 5.75 | 12.38 → 8.18 |
| Bench_Animated, Play | 0.11 → 0.12 | 0.15 → 0.18 | 0.17 → 0.17 | 0.60 → 0.60 |
| Bench_Mixed_25000, Play | 3.15 → 2.09 | 3.96 → 2.42 | 1.58 → 1.55 | 7.99 → 6.66 |

The full table (32 views, plus GPU) is in `build/rendering-baseline/a52/steady/table.md` (not committed).

**Reading the table:**
- **Sync.** Sync falls 54–63% in every view with 25,000 or more objects, about 42% at 10,000, and 0–10% at 5,000 and below (single-threaded there).
- **Frame interval.** It falls by the sync saving or more, because the sync runs on the frame's critical path.
- **Renderer CPU frame time** (it excludes sync) is equal within noise, except MaterialAssets_5000: +0.03–0.06 ms in three views, in a scene of 5,000 objects where the sync takes the single-threaded path. The interval there moved 1.10 → 1.12 ms. It is not explained, and it is inside the 2-round spread of these runs.
- **GPU.** Lower GPU times at 50,000 objects come from clocks, not work: A5.1's Vis_50000 runs sampled a 2,085 MHz median against 2,805 MHz for A5.2, and GPU per-pass work did not change.
- **Memory.** Render-scene memory at Vis_50000 is 48.86 → 47.97 MB (no `seenSync`; scratch arrays of 9 bytes per entity added). VMA peak is identical.

## 5. Static versus dynamic

| Workload (50,000 objects unless noted) | A5.1 | A5.2 | Why |
|---|---|---|---|
| Static (no-op) | 4.63 ms | 1.74 ms | threaded comparison, nothing applied |
| 10% transforms changing | 4.99 | 2.49 | applied records only |
| All transforms changing | 9.28 | 8.30 | the work is the world matrices, bounds and spatial updates; content compares are not repeated |
| Create and destroy 100 per frame | 4.30 | 2.13 | removal scan only on frames with removals |
| Animated characters (Bench_Animated, Play) | 0.11 | 0.12 | 2 characters: within noise |
| Mixed gameplay (Bench_Mixed_25000, Play) | 3.15 | 2.09 | editor sync |
| All moving, 5,000 objects (single-threaded) | 0.73 | 0.81 | the classify pass is extra when everything goes to the full path anyway |

Cost now follows changed data for the apply step: records updated equals records changed, and static frames update nothing. Comparison remains linear, spread over cores. Section 8 covers making it proportional to changes.

## 6. Automated and runtime validation

| Check | Result |
|---|---|
| Release build (all targets) | exit 0, no new warnings |
| Debug build (all targets) | exit 0 |
| `ctest -C Release` | 91/91 passed |
| `ctest -C Debug` | 91/91 passed |
| `RenderSceneTests` Debug | passed (28 s) |
| Release editor, graph validation (VVL) | exit 0; VVL 0; verify 0 |
| Release editor, parameter edits, structural edits, shared library (VVL) | exit 0; VVL 0; verify 0 (4 sessions) |
| Release editor parity (21 scenes, sweep, 3 Play scenes; VVL) | 92 identical to A5.1, 9 different: the Play captures. Two A5.2 sessions differ from each other on the same 9 captures, as A4.6 → A4.8 did. VVL 0; verify 0 (twice) |
| Release editor edits | 3/3 identical to A5.1; VVL 0; verify 0 |
| Lifecycle (2 + 2 sessions) | verify 0 |
| Undo (Release) | as A4.5–A5.1: undo after duplicate leaves the copy (`Bench_Materials_2000` count 2004), then the known automation timeout; VVL 0; verify 0 |
| Particles, Probe GI, ray tracing (VVL, verify) | RT 6/6 identical to A5.1; GI within 1 level; particles 0.04–0.09% of pixels from A5.1, while two A5.2 sessions differ from each other by 0.05–0.11% (simulation timing); exit 0; VVL 0; verify 0 |
| Debug editor: graph validation, parameter edits (VVL) | capture identical to A5.1 (max 0); exit 0; VVL 0; verify 0 |
| Debug editor: 5 scenes, Play, edits (VVL) | 36 of 42 captures identical to A5.1. The 6 Bench_Animated Play captures differ, and a second and third A5.2 Debug session differ from the first by the same amount (14–19% of pixels), so the difference is per-session. Then the known Debug `asset.trash` automation timeout (A4.6–A5.1), editor killed by the script (exit −1); VVL 0; verify 0 |
| Packages, fresh Development and Release | packaged exes match the built ones. pkgproj-s4: 11 scenes × cache off and on × 2 configs; graph package: 2 configs; library package: Release. 50 runs: exit 0, VVL 0, verify 0, 0 draw-time builds, 0 cooked errors |
| A5.1 outstanding: packaged fallback for an unreadable cooked program | One `.hemprogram` deleted from a copy of the Release graph package. The game logs "Missing cooked material program … (repackage the game)" and draws `Node_Saturate` with the standard surface. With `"compatibility": {"fallback": "diagnostic"}` added to that material, it logs "drawing … with the diagnostic material (its fallback)". Both runs: exit 0, VVL 0, verify 0 |
| A5.1 outstanding: swapchain recreation driven by automation | Release editor, A45GraphOps (45 graph pipeline sets), 3 minimize/maximize cycles: 6 swapchain recreations, each re-prepared all 45 sets before drawing in 4.8–7.2 ms on 8 threads (application cache 180 hit / 0 miss), 0 draw-time builds, verify 0, exit 0. Recreation cost remains (A5.1 limitation) |

**Editor exit (resolved as an automation artifact).**
- **Symptom.** In the first Release battery, four consecutive sessions (parity, edits, two lifecycle) did not exit within 120 s after their window was closed. The window kept responding and the script killed the editor. A short Debug session later did the same.
- **Cause.** A screenshot of a stuck session shows the editor's modal **Recover Unsaved Work** dialog, offering snapshots left by sessions killed earlier (here Bench_SharedMaterials_25000 snapshots from the steady-state runs). Each killed session leaves new snapshots for the next one, which explains the run of four. The validation script used for these sessions does not dismiss that dialog; the fx and probe scripts do.
- **Confirmed fixed by clearing it.** After the dialog was discarded, every session exited 0: the rerun of the same four Release sessions, four probes, and the Debug Play session.
- **Not A5.2.** A5.2's worker threads exist only inside `Synchronize`.

Covered by these runs: unchanged static scenes, incremental transforms, hierarchy, component mutations, material and shader changes (parameter, structural and shared-library edits), animation (Bench_Animated, Mixed Play), create and destroy (lifecycle, churn), asset replacement and hot reload (graph edits, bounds revision test), scene switching, undo and redo, repeated Play, stale identities (tests), instancing, picking and outlines (parity scripts), Material Graphs, dynamic parameters, shadows, Probe GI, particles, RT, clean shutdown.

**Not covered:** AMD and Intel (outstanding), a packaged game with C++ script plugins writing components (covered by polling and the tests, not by a run).

## 7. Visual regression

Every non-Play capture is identical to A5.1: 92 parity captures, 3 edit captures, 6 RT captures; Debug: graph capture and 36 non-Play captures identical. Play captures, particles and probe GI settling vary between sessions of the same build by the same amounts as against A5.1.

## 8. Remaining limitations

- **Linear comparison.** The no-op sync is still linear in entities, about 35 ns per object across cores at 50,000. Making it proportional to changes needs write tracking that every writer honours: a `Scene` write API or EnTT `patch` throughout the engine, Lua bindings and the plugin API, with polling kept for unmigrated writers. That is a separate decision, and an independent optimization milestone in the revised plan.
- **Threads per sync.** `std::async` per chunk: pooled threads with MSVC, new threads on other standard libraries. Replace it with a shared job system when the engine has one.
- **Small fully-moving scenes.** Single-threaded scenes in which everything moves pay the classify pass on top of the full path: +6–12% at 1,000–5,000 objects (+0.01–0.09 ms).
- **Rebuilt every sync.** Editor icons, lights, environments, cameras, probe volumes and particles are still rebuilt every sync (icon pass about 0.05–0.15 ms at 50,000 objects).
- **No consumers of the change lists yet.** The renderer's batching, visibility and material cache keep their own per-slot checks.
- **S4 → I1 cause.** No code-level cause was found (section 1).
- **AMD and Intel validation.** Outstanding.
- **A5.1 limitations**, tracked separately in the [A5 plan](STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md#revised-order-after-a52): pipeline cache growth, material file polling, single-threaded material loading, pipeline recreation on resize.

## 9. Minimum A5.3 scope

Recorded in the [A5 plan](STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md#revised-order-after-a52) and the roadmap. A5.3 covers only what Multi-Renderer 1.0 needs before a second Standard renderer can exist:

1. **Renderer interface and registration record** (identity, A4.6 capability contract, settings). Standard Fidelity is the only implementation, and every host (editor viewport, game, previews, probe baking) goes through it instead of constructing `EngineFrameRenderer`.
2. **Shared services out of Standard:** mesh library and bounds source, texture and material registries, `MaterialStore`, pipeline cache and preparation, visibility, instancing and batching, shadow-caster queries.
3. **Per-instance resource ownership,** with no renderer state behind globals or editor singletons.
4. **Parity:** identical captures, no frame-time regression, VVL clean, clean shutdown.

Not in A5.3: Standard Performance, more than one registered renderer, selection, quality profiles, renderer-specific cooking (all A6 + A7, one initiative), the pass graph, and cached draw items. The cached items stay an independent milestone and will consume A5.2's `ChangedObjects`.
