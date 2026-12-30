# A1 closeout and A2 report

Measured 2026-12-19 on the working tree based on `ea15a53` (A1 instrumentation plus A2 changes, uncommitted). Same machine as [the R0 baseline](RENDERING_BASELINE_R0.md): RTX 4090, driver 621.47, i9-13900KF, Windows 11. Raw data is in `build/rendering-baseline/` (not committed): `a2/*.json` (editor runs), `load-ladder-editor.json`, `logs/package-a2/` (runtime load ladder), `logs/package-a2post/` (runtime benchmarks), `logs/validation-editor.vvl.log`, `logs/vvl-devpkg-*.txt`. Ownership decisions are in [RENDERER_OWNERSHIP_A2.md](RENDERER_OWNERSHIP_A2.md).

## What changed

| Change | Files | Effect (measured below) |
|---|---|---|
| JSON number parsing copied only the token instead of the rest of the document | `Scene/Json.cpp` | Scene load is linear: 10k entities 100.5 s → 0.46 s (runtime) |
| Removed per-entity flushed log lines during scene activation | `QtEditorEngine.cpp`, `GameMain.cpp` | Editor mesh rebuild at 10k entities 5.0 s → 4.9 ms |
| Scene activation timing: deserialize, listeners, outliner, mesh rebuild, runtime stages | `EditorContext.cpp`, `EditorMainWindow.cpp`, `QtEditorEngine.cpp`, `RuntimeBootstrap.cpp`, `GameMain.cpp` | `[SceneActivation]` log lines, stage times |
| Persistent `VkPipelineCache` with validation and recovery | `VulkanDevice.*`, `RenderProfiling.*`, `RendererDiagnostics.cpp` | 31 pipelines: 18.5 ms (empty cache) → 2.6 ms (loaded) |
| ID picking pass only on frames with a pending pick | `EngineFrameRenderer.cpp` | 0 ID-pass frames while idle or in Play; picking unchanged |
| Editor icon textures retained across resize | `EngineFrameRenderer.cpp` | 54 → 0 texture reloads over 6 resizes |
| Debug-overlay pipeline, layout and buffers destroyed at shutdown (pre-existing editor leak) | `EngineFrameRenderer.*` | Validation error at `vkDestroyDevice` gone |
| `HEPHAESTUS_PRESENT_MODE=fifo\|mailbox\|immediate` benchmark override | `VulkanSwapchain.cpp` | Uncapped editor measurement |
| `SceneLoadScaling` test; load ladder scenes in the benchmark generator | `Tests/SceneLoadScalingTests.cpp`, `CMakeLists.txt`, `tools/rendering_baseline.py` | Regression guard for linear load |

No rendering technique, pass order, shader or asset format changed.

## Part 1: A1 validation closeout

| Check | Result |
|---|---|
| Release build + CTest | Builds; **82/82** pass |
| Debug build + CTest | Builds; **82/82** pass |
| Development package with runtime automation (`build.package`, `enableRuntimeAutomation`) | Packaged (Debug runtime from `build-automation`). `renderer.get_stats` and `renderer.profile` answer over the runtime MCP port (pipeline cache `loaded 826095 bytes`; Bench_Static 300 frames GPU p50 0.245 ms) |
| Editor under validation layers (SDK 1.4.363, errors + warnings): all 7 benchmark scenes, each opened, resized, clicked (pick) and run in Play, then a normal close | First run: 1 error, 4 objects leaked at `vkDestroyDevice`. Traced to the debug overlay, never destroyed in `destroyAllResources` (same code at `ea15a53`, so pre-existing, editor-only). After the fix: **0 messages** |
| Development package under validation: Bench_Static, Bench_Animated, Bench_Lighting, normal close | **0 messages** each |
| Visual parity | Post-change captures vs pre-change captures (10 views) and vs the A1 `baseline-r0/` images (5): **max channel difference 0** everywhere. Pre-change runs were also identical to each other, so the renderer is deterministic at these views. |

### The ~1 ms final-pass step

Where the timestamps sit:

- `vkWaitForFences` (frame slot) → `vkAcquireNextImageKHR` (CPU, not timed on GPU) → record → `vkQueueSubmit` waiting on `imageAvailable` at `COLOR_ATTACHMENT_OUTPUT` → `vkQueuePresentKHR`.
- `GpuPassTimer::Begin` writes `TOP_OF_PIPE` after resetting its range, so it executes before the semaphore wait takes effect. Marks write `BOTTOM_OF_PIPE` after each pass. Results are read when that swapchain image's fence has already been waited, without `WAIT_BIT`.
- Consequence: the wait for the swapchain image lands inside the first pass that reaches the color-attachment-output stage (the ID pass when it runs, else the main scene subpass; the depth-only shadow pass is not blocked). Under FIFO the GPU frame time therefore contains presentation wait, and which pass absorbs it depends on how far the GPU got before the semaphore signalled.

Evidence, two runs each mode, same views (`a2/present-*.json`):

| Scene | FIFO GPU p50 / p99 | IMMEDIATE GPU p50 / p99 | FIFO main / overlays / toneMap | IMMEDIATE main |
|---|---|---|---|---|
| Static · 0 | 2.18–2.25 / 2.91 | 0.220–0.222 / 0.227–0.233 | 1.78–1.86 / 0.07 / 0.09 | 0.10 |
| MultiMaterial | 2.01–2.10 / 2.70–2.74 | 0.157–0.158 / 0.161–0.162 | 0.73–0.78 / 1.03–1.12 / 0.11 | 0.10 |
| EnvironmentReflection | 2.15–2.24 / 2.82–2.88 | 0.155–0.156 / 0.164–0.185 | 1.10–1.12 / 0.07 / 0.87–0.98 | 0.10 |

- `nvidia-smi` during the runs: under FIFO the GPU sits in P8 (about 400 MHz core, 405 MHz memory). Under IMMEDIATE it runs in P0 (2790 MHz core, 10501 MHz memory).
- So two effects inflate FIFO timings for light scenes: the low clock state (roughly 7× slower core) and the swapchain wait inside the first color pass. They cannot be fully separated on this machine without locking clocks, which needs administrator rights. Nothing was subtracted.
- Under IMMEDIATE the step disappears, p99 sits within about 5% of p50, and pass times are stable to 0.01 ms.

Protocol adopted: **GPU workload is benchmarked uncapped** (`HEPHAESTUS_PRESENT_MODE=immediate` in the editor, `vsync=false` in the runtime, which selects MAILBOX, then IMMEDIATE) with 3 repeats compared as medians of medians. FIFO runs are kept for pacing and user experience (frame interval p99), not for GPU cost.

### Run-to-run spread (uncapped, 3 runs)

- GPU p50 spread is ≤1.2% on every view except Bench_Geometry (5.6–6.7%, in both pre and post runs).
- CPU record spread is 1–11% on views above 0.3 ms. On views below 0.05 ms record time (Empty, MultiMaterial, EnvironmentReflection) it is 20–32%, which is timer noise at microsecond scale.
- G0's 3% rule is met by GPU timings except Geometry and by CPU record on Geometry, Lighting and Animated. Small-scene CPU lanes stay flagged.

## Part 2: Scene loading

### Root causes (measured)

1. **Quadratic JSON number parsing (owner: `Scene/Json.cpp`, shared by editor, runtime, prefabs and every JSON asset).** `ParseNumber` copied the entire remaining document into a `std::string` for each number so it could call `strtod`. Scene files are mostly numbers, so cost was O(numbers × file size). The new `SceneLoadScaling` test reproduced it: per-entity cost grew 34.4× from 400 to 5,000 entities (5,000 took 6.1 s) on the old parser. On the fixed parser it is flat.
2. **Per-entity flushed logging (owner: editor mesh registration `QtEditorEngine::RebuildSceneMeshes`, runtime `loadSceneMeshes`).** `EngineLog` makes `std::cout` unit-buffered and tees it to a file, so every line is a flush. Three or more lines per entity cost 5.0 s at 10k entities in the editor (2.7 s of it in registration). Warnings, errors and per-unique-mesh lines are kept.

No entity limits were introduced. Physics (about 1–2 ms) and scripting stages were never significant.

### Load ladder after the fixes

Generated by `tools/rendering_baseline.py` (`Bench_Load_<N>`, sphere grid with every 10th entity parented).

**Unit test** (`SceneLoadScaling`, parser + `SceneSerializer::Deserialize`, Release): 100: 4.0 ms · 400: 8.3 ms · 1,000: 23 ms · 5,000: 138 ms · 10,000: 300 ms · 25,000: 687 ms (25–28 µs per entity).

**Editor** (`scene.open` round trip; deserialize is part of it):

| Entities | scene.open | Deserialize | Play start | Play stop | Steady record p50 |
|---|---|---|---|---|---|
| 100 | 27.7 ms | | | | |
| 400 | 40.3 ms | | | | |
| 1,000 | 62.5 ms | | | | |
| 5,000 | 242 ms | | | | |
| 10,003 | 508 ms (was 106.9 s) | 435 ms | 215 ms | 945 ms | 11.5 ms |
| 25,000 | 1,154 ms | 1,040 ms | 521 ms | 2,215 ms | 28.6 ms (150 K draws) |

At 10k: outliner rebuild 16.6 ms, scene-changed listeners 35 ms, mesh rebuild 4.9 ms (25k: 8.4 ms).

**Packaged Release runtime**:

| Entities | SceneLoad stage | Mesh loading | Launch → Ready |
|---|---|---|---|
| 100 | 8.6 ms | 0.018 ms | 0.39 s |
| 1,000 | 39.7 ms | 0.093 ms | 0.36 s |
| 5,000 | 207 ms | 0.45 ms | 0.54 s |
| 10,003 | 456 ms (was 100.5 s) | 0.87 ms | 0.78 s |
| 25,000 | 1,072 ms | 2.24 ms | 1.40 s |

### What remains (documented, not fixed)

- Deserialize stays linear at about 43 µs per entity in the editor. That time goes to DOM building: one `unordered_map` per JSON object, and `vector<JsonValue>` growth deep-copies elements because MSVC's `unordered_map` move constructor is not `noexcept`. Fixing it means replacing the parser's data model, which is scheduled as roadmap milestone S1, not a contained fix.
- Play stop costs 2.2 s at 25k entities, more than twice Play start. Owner: Play-mode scene restore. Also S1.
- Steady-state frame cost at 25k (28.6 ms record, 150 K draws) is submission, not loading. Milestones S2 and S3 address it.

## Part 4: Targeted improvements

### Pipelines on resize

- The classification is in the ownership doc. Only skybox and billboards bake the extent; every pipeline is recreated because the render passes are recreated with the swapchain.
- Full retention is deferred to R5 (it needs ~14 mixed cleanup groups split).
- Measured on Bench_Animated over 3 restore/maximize cycles (6 resizes):

| | Before A2 | After A2 |
|---|---|---|
| Graphics pipelines recreated | 174 (29 per resize), 13.4 ms, driver cache warm | 174, 2.1 ms total from the pipeline cache |
| Compute pipelines | 6 | 6 |
| Texture loads | 54 (9 icons per resize, about 9 ms each) | 0 |

### Pipeline cache

| Run | Result |
|---|---|
| Cache disabled, driver cache warm | 89 pipelines (including 2 resizes) in 7.5 ms |
| First run, empty cache | 31 graphics in 18.5 ms (slowest 3.0 ms), 3 compute in 5.6 ms |
| Cache loaded (803,575 bytes) | 31 graphics in 2.6 ms, compute 0.46 ms |
| One byte corrupted | `empty: cache file is truncated or corrupt`, editor starts normally, next run reloads |
| File truncated | Same message and recovery; no `.tmp` left behind |

- The NVIDIA Windows driver keeps its own disk cache, and `__GL_SHADER_DISK_CACHE=0` does not disable it for Vulkan.
- A truly cold start (both caches empty) was therefore not reproduced. The empty-cache run above still had the driver cache available.

### Demand-driven picking

- Over 120 idle frames, the ID pass ran 0 times. Before A2 it ran every frame: 0.59 ms GPU median on Geometry and 0.09 ms on Animated in the uncapped runs, and 0.8–1.0 ms under FIFO in A1.
- Real mouse clicks on the viewport, in all 7 scenes under validation, selected the entity under the cursor. Clicking the sky cleared the selection. No validation messages.
- Gizmo hover uses ray tests (`CheckGizmoHover`), and object hover is not implemented in the renderer. Neither depended on the ID pass.
- Draw counts drop by the ID-pass draws: Geometry 60,018 → 50,014.

### Editor benchmark, before vs after A2

Uncapped (IMMEDIATE), viewport 2907×1347, 3 runs each, medians of per-run medians in ms. "Before" is the same tree with the load fixes but before the picking, texture and cache changes.

| Scene · view | CPU frame before → after | Record before → after | GPU before → after | Draws |
|---|---|---|---|---|
| Empty | 0.308 → 0.307 | 0.024 → 0.017 | 0.072 → 0.065 | 12 → 9 |
| Static · 0 | 0.616 → 0.563 | 0.573 → 0.523 | 0.220 → 0.202 (−8%) | 2,418 → 2,014 |
| Static · 1 | 0.619 → 0.564 | 0.575 → 0.523 | 0.214 → 0.197 (−8%) | 2,418 → 2,014 |
| Geometry · 0 | 11.56 → 10.13 | 11.50 → 10.07 | 3.83 → 3.65 (−5%) | 60,018 → 50,014 |
| Geometry · 1 | 11.48 → 10.05 | 11.42 → 9.99 | 3.75 → 3.59 (−4%) | 60,018 → 50,014 |
| Lighting · 0 | 1.388 → 1.370 | 1.338 → 1.325 | 0.362 → 0.349 (−4%) | 2,949 → 2,713 |
| Lighting · 1 | 1.390 → 1.358 | 1.345 → 1.312 | 0.434 → 0.421 (−3%) | 2,949 → 2,713 |
| Animated | 0.914 → 0.821 | 0.415 → 0.376 | 0.674 → 0.580 (−14%) | 1,746 → 1,454 |
| MultiMaterial | 0.396 → 0.383 | 0.033 → 0.029 | 0.157 → 0.144 (−8%) | 36 → 29 |
| EnvironmentReflection | 0.397 → 0.383 | 0.034 → 0.029 | 0.155 → 0.141 (−9%) | 42 → 34 |

No view regressed. All gains come from skipping the idle ID pass. Under FIFO, A1's Geometry GPU frame was 7.5 ms and A1's light scenes were dominated by clock state; those numbers are not comparable with this table.

### Packaged Release runtime (1920×1080, scene camera, 2 runs each)

| Scene | Uncapped GPU p50 | Uncapped CPU frame / record p50 | FIFO GPU p50 | FIFO interval p99 | Draws |
|---|---|---|---|---|---|
| Empty | 0.03 | 0.24–0.27 / 0.01 | 0.16–0.17 | 17.6 | 2 |
| Static | 0.10 | 0.51–0.55 / 0.48–0.51 | 0.33–0.34 | 17.8–17.9 | 2,007 |
| Lighting | 0.19 | 1.30–1.32 / 1.26–1.28 | 0.65–0.66 | 18.1–19.0 | 2,674 |
| Animated | 0.49 (shadow 0.34) | 0.41 / 0.35 | 2.96–2.99 (shadow 2.3) | 19.1–19.3 | 1,447 |
| Geometry | 4.25 (sun shadow 3.27–3.29) | 9.81 / 9.75–9.76 | 7.02 (sun shadow 5.6) | 17.9–18.0 | 50,007 |

- The FIFO runtime numbers match A1 for Static (0.33 ms) and Geometry (7.02 vs 7.07 ms).
- Animated reads 2.96–2.99 ms under FIFO against 2.52 ms in A1, but 0.49 ms uncapped with a 0.0% spread across runs. The runtime renderer path did not change apart from the pipeline cache; the ID pass and icon textures are editor-only. The FIFO difference is clock-state variance of the kind described above, which is why FIFO GPU numbers are not used for comparisons.
- Uncapped, Bench_Geometry spends 77% of GPU time in the full-scene sun shadow pass and is CPU-bound at 9.8 ms of record time for 50,007 draws. This confirms the priority of S2–S4.

## Visibility and submission

Requirements and ownership, with nothing built: see [RENDERER_OWNERSHIP_A2.md](RENDERER_OWNERSHIP_A2.md#visibility-and-submission-requirements-for-a3-and-the-scalability-milestones). The roadmap now has S1–S4 directly after R2.

## Unresolved issues and limitations

- **One vendor only.** No AMD, Intel or integrated GPU was tested. This remains a required gate before ship decisions and was not treated as blocking.
- **GPU clocks not locked.** Uncapped runs hold P0, but absolute numbers still depend on boost behaviour.
- **Truly cold pipeline creation was not measured**, because the NVIDIA driver cache cannot be disabled from the environment.
- **Pipelines are still recreated on resize** (now cheap). Retaining them needs render passes owned outside the swapchain (R5).
- **The Development package was exercised only on Bench_Static, Bench_Animated and Bench_Lighting** (MCP and validation). Its numbers come from a Debug runtime and are not performance data.
- **Deserialize and Play stop remain linear but heavy** at 25k entities (1.0 s and 2.2 s). See S1.
- **The load-scaling test uses wall-clock time.** It compares per-entity cost growth (more than 4× fails) rather than absolute times, so it tolerates slow machines. A heavily loaded CI agent could still make it flaky.
- **Small-scene CPU timings are noisy** (20–32% spread below 0.05 ms).
- **Picking was verified by real clicks, not by an automated test.** There is no MCP click tool, and no unit test covers the on-demand ID pass.

## Recommendations for A3 (R2: shared render scene)

1. Build extraction to cover every consumer that walks the ECS today: main, ID, each shadow view, outlines, probe sun pass, RT instance collection. Retire those walks one at a time behind a comparison mode (G1 draw-list parity).
2. Put world AABBs, eligibility flags (camera, shadow, editor, view model, trace) and stable keys on records from the start. S2 culling and S3 instancing depend on them.
3. Make activation build records in one linear pass, and include it in the `SceneLoadScaling` ladder so S1 has a regression guard from day one.
4. Keep pass order and output identical during A3. The captures in this report are bit-exact, so any drift is detectable.
5. When R5 starts, move the three render passes out of `VulkanSwapchain` first. That one change removes all render-pass-only pipeline recreation on resize.
6. Before claiming any GPU win, enable `VK_EXT_memory_budget` and keep the uncapped 3-run protocol.
