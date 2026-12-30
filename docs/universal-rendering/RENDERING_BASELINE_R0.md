# Rendering baseline R0 (milestone A1)

Measured 2026-12-18 on the code at `ea15a53` plus the A1 instrumentation. Every number below comes from a run recorded in this document; nothing is estimated. Raw results are in `build/rendering-baseline/` (not committed): `editor-release-final.json`, `editor-play-release.json`, `editor-repeat.json`, `editor-ts-off.json`, `logs/package/*.log`, `logs/validation/`.

> **Update (A2, 2026-12-19):** see [RENDERING_A2_REPORT.md](RENDERING_A2_REPORT.md). The ~1 ms final-pass step is explained: FIFO clock state (P8) plus the swapchain wait landing in the first color pass. The 100.5 s load was a quadratic JSON number parse, now 0.46 s. The editor ID pass is on demand, a pipeline cache exists, and Debug, Development package and editor validation runs are done. GPU costs are now benchmarked uncapped; the FIFO GPU numbers below overstate light scenes.

## What A1 added

| Capability | Where |
|---|---|
| CPU frame phases: wait (fences, acquire, pick readback), prepare, record, submit/present, frame interval | `EngineFrameRenderer::RenderFrame`, `FrameSample` in `Gfx/RenderProfiling.h` |
| GPU frame and per-pass time from Vulkan timestamps. Each swapchain image has its own query range, read when that image's fence has already been waited, without `VK_QUERY_RESULT_WAIT_BIT`. No idle waits. | `GpuPassTimer` |
| Draws, dispatches, acceleration-structure builds, indexed triangles per frame | `Count*` calls at every draw/dispatch site |
| Pipeline creation count and time (all 26 create calls), texture loads, mesh uploads | `CreateGraphicsPipelinesCounted`, `ScopedRenderCost` |
| GPU memory: per-heap VMA usage and budget, allocations by resource type | `DescribeRendererState` |
| Scene deserialize time | `[SceneSerializer] Deserialized <file> in X ms` log |
| Device report: adapters, queue families, extensions (available, enabled, notable), core/1.2/1.3 features (supported and enabled), ray tracing, bindless, compute, timestamps, limits, memory heaps and types | `Gfx/RendererDiagnostics.cpp`, logged at startup as `[RenderDiagnostics]` |
| 4096-frame history with nearest-rank percentiles (min, p50, p95, p99, max, mean) | `FrameSampleHistory`, `SummarizeTimes` |
| MCP tools `renderer.get_stats {detailed}` and `renderer.profile {frames, warmupFrames}` in the editor and the Development runtime | `ViewportAutomation.cpp` |
| Editor status bar shows `fps · ms · GPU x ms`; the viewport overlay draw count now includes every pass | `EditorMainWindow.cpp` |
| Release runtime logging: `HEPHAESTUS_RENDER_STATS_LOG=N` prints a percentile summary every N frames; `HEPHAESTUS_GPU_TIMESTAMPS=0` turns the timer off | `EngineFrameRenderer::Init` |

## Procedure

Release build (`cmake --build --preset windows-release`). All runs on one machine, display at 60 Hz, FIFO present (vsync on), nothing else running.

1. Generate the workloads (stdlib Python only):
   `python tools/rendering_baseline.py generate --project build/rendering-baseline/project`
   Then, with the editor open on that project, `prepare --project ...` imports the YBot character and its walk clip and regenerates the scenes with 16 characters.
2. Editor: `HephaestusEngine.exe --project <project>/project.heproject --mcp --mcp-port 8765`, maximized, then
   `python tools/rendering_baseline.py run --capture --label <label> --out <file>.json`.
   For each scene it opens the scene, records the costs of activating it, then for each camera waypoint profiles 120 warmup frames plus 600 measured frames and captures the viewport.
3. Editor Play: enter Play, then `run --play --scenes Bench_Static,Bench_Animated,Bench_Lighting --capture`. The scene camera is used.
4. Packaged Release: package with `HephaestusBuild --project <copy> --config Release`. The copy has `defaultScene` set and `MultiMaterialRuntimeTest` removed, because that test scene deliberately references a missing material and fails validation. For each scene, edit `game.ini` (`scene`, 1920×1080, `vsync`) and run with `HEPHAESTUS_RENDER_STATS_LOG=600` for 45 s (200 s for Bench_Geometry). Use the last summary line.
5. Validation: run the package with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`, `VK_KHRONOS_VALIDATION_REPORT_FLAGS=error,warn` and `VK_KHRONOS_VALIDATION_LOG_FILENAME=<file>`.

Camera waypoints are in `tools/rendering_baseline.py` (`CAMERAS`, copied to `baseline-r0/rendering_baseline_cameras.json`). In `viewport.set_camera`, yaw 0 looks along +X and -90 along -Z. Each scene's first waypoint sits 1.5 m in front of the scene camera, so the editor's camera gizmo stays out of view.

## Workloads

| Scene | Content |
|---|---|
| Bench_Empty | Floor, sun, camera |
| Bench_Static | 400 cubes and spheres with varied materials, shadowed sun |
| Bench_Geometry | 10,000 spheres (geometry and draw-count stress) |
| Bench_Lighting | 200 props, 16 point lights (4 shadowed), 16 spot lights (8 shadowed), shadowed sun |
| Bench_Animated | 256 Lua-spun cubes, 16 skinned YBot characters playing Walk. Animation runs only in Play or the runtime. |
| MultiMaterialRuntimeTest, EnvironmentReflectionTest | Existing repository scenes (multi-material, HDRI reflection) |

## Hardware

| | |
|---|---|
| GPU | NVIDIA GeForce RTX 4090, driver 621.47, Vulkan 1.4.357. The only adapter enumerated. Selection policy: first enumerated adapter. |
| CPU / OS | Intel i9-13900KF, Windows 11 Pro 26300 |
| Memory heaps | 23.6 GiB device-local; 47.8 GiB host; 214 MiB device-local host-visible (BAR) |
| Queues | Family 0: graphics + compute + transfer ×16 (used for graphics and present). Family 2: compute ×8 (unused, no async compute). Family 1: transfer ×2 (unused). |
| Timestamps | 64 valid bits on the graphics queue, period 1.0 ns |
| Ray tracing | Acceleration structures and ray query supported and enabled. RT pipeline supported, not enabled. Max recursion 31. |
| Bindless | Descriptor indexing supported (1,048,576 sampled images per stage) but **not enabled** |
| Compute | Max workgroup 1024 invocations, 48 KiB shared memory, subgroup 32 |
| Enabled device extensions | Only `VK_KHR_swapchain`, `VK_KHR_acceleration_structure`, `VK_KHR_ray_query`, `VK_KHR_deferred_host_operations` (292 available) |
| Available, not enabled | `VK_EXT_memory_budget`, `VK_EXT_mesh_shader`, `VK_EXT_descriptor_buffer`, `VK_EXT_graphics_pipeline_library`, `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2`, `VK_EXT_pipeline_creation_feedback`, `VK_EXT_calibrated_timestamps`, `VK_KHR_fragment_shading_rate` |
| Core features | `multiDrawIndirect`, `drawIndirectFirstInstance`, `pipelineStatisticsQuery`, `textureCompressionBC` and `shaderInt64` are supported but not enabled |

The full report is printed at startup and returned by `renderer.get_stats` (`device`).

## Results

CPU frame time is vsync-bound at about 16.4 ms (p50) in every case, so the useful CPU figure is record time. GPU numbers are p50 / p95 / p99 in ms over 600 frames.

### Editor (Release, viewport 2907×1347, FIFO)

| Scene · view | CPU record p50 / p99 | GPU | Main passes (p50) | Draws | Indexed tris |
|---|---|---|---|---|---|
| Empty | 0.18 / 0.29 | 0.69 / 0.76 / 0.78 | main 0.36 | 12 | 688 |
| Static · 0 | 1.93 / 2.70 | 2.19 / 2.31 / 2.90 | main 1.80, shadow 0.15 | 2,418 | 1.24 M |
| Static · 1 | 2.17 / 3.15 | 2.15 / 2.29 / 2.89 | main 0.84, toneMap 1.01* | 2,418 | 1.24 M |
| Geometry · 0 | 11.51 / 12.13 | 7.54 / 8.19 / 8.36 | **sun shadow 5.05**, main 1.40, ID 0.96 | 60,018 | 61.4 M |
| Geometry · 1 | 11.52 / 12.34 | 7.15 / 7.80 / 7.89 | sun shadow 4.86, main 1.25, ID 0.95 | 60,018 | 61.4 M |
| Lighting · 0 | 3.11 / 4.83 | 3.13 / 3.29 / 3.87 | **main 2.61**, local shadows 0.19 | 2,949 | 35 K |
| Lighting · 1 | 3.06 / 4.77 | 3.44 / 3.91 / 4.17 | main 2.95 | 2,949 | 35 K |
| Animated (static pose) | 1.59 / 2.34 | 3.97 / 4.44 / 4.79 | shadow 1.79, main 1.20, ID 0.81 | 1,746 | 5.33 M |
| MultiMaterial | 0.24 / 0.49 | 1.05 / 2.17 / 2.75 | main 0.73 | 36 | 976 |
| EnvironmentReflection | 0.24 / 0.45 | 2.22 / 2.33 / 2.90 | main 1.09, toneMap 0.97* | 42 | 25 K |

\* See the ~1 ms final-pass step under Limitations.

### Editor Play (scene camera, Lua and animation running)

| Scene | CPU record | GPU | Main passes | Draws |
|---|---|---|---|---|
| Static | 2.09 / 3.12 | 2.03 / 2.11 / 3.16 | main 0.80, toneMap 0.99* | 2,408 |
| Animated (16 skinned walking characters, 256 spinners) | 1.45 / 2.19 | 3.90 / 4.15 / 4.70 | shadow 1.72, main 1.29, ID 0.79 | 1,736 |
| Lighting | 2.88 / 4.46 | 3.24 / 3.41 / 3.89 | main 2.85 | 2,875 |

### Packaged Release runtime (1920×1080, vsync on, scene camera)

| Scene | Deserialize | CPU record | GPU | Main passes | Draws | Indexed tris | Interval p99 |
|---|---|---|---|---|---|---|---|
| Empty | 0.7 ms | 0.13 / 0.28 | 0.15 / 0.19 / 0.20 | main 0.09 | 2 | 0 | 17.7 |
| Static | 36 ms | 1.98 / 2.68 | 0.33 / 0.43 / 0.45 | main 0.15, shadow 0.14 | 2,007 | 1.04 M | 17.7 |
| Geometry | **100.5 s** | 9.64 / 10.18 | 7.07 / 7.77 / 8.08 | **sun shadow 5.63**, main 1.40 | 50,007 | 51.2 M | 17.9 |
| Lighting | 19 ms | 2.75 / 3.93 | 0.66 / 0.74 / 0.77 | main 0.45, local shadows 0.10 | 2,674 | 32 K | 18.0 |
| Animated | 23 ms | 1.21 / 1.89 | 2.52 / 3.04 / 3.42 | shadow 1.84, main 0.62 | 1,447 | 4.44 M | 18.6 |

The runtime has no ID-picking pass, no editor overlays and fewer pixels than the editor viewport.

### Memory

- VMA block usage is 205 MiB in the runtime (1080p) and 290–316 MiB in the editor. Render targets dominate: 21 `IMAGE_OPTIMAL` allocations totalling 202 MiB at 2907×1347, so the size scales with resolution. Buffers total 0.8 MiB, or 12.4 MiB with skinned characters.
- No scene grows memory measurably, because primitives are shared. `VK_EXT_memory_budget` is not enabled, so heap budgets are VMA estimates.

### Startup and asset costs

- Editor cold start, the first launch after a build: 60 graphics pipelines in 845 ms (slowest 176 ms) and 4 compute pipelines in 168 ms.
- Warm start (driver shader cache populated): 89 graphics pipelines in 7.2 ms and 5 compute in 0.55 ms. The engine has no `VkPipelineCache`, so cold starts depend entirely on the driver cache.
- Pipelines are recreated when the swapchain is resized.
- Texture loads: 27 at startup in 10–17 ms. The EnvironmentReflection HDRI takes 20 ms when its scene opens.
- Editor scene open (scene.open round trip): Empty 23 ms, Static 249 ms (of which 35 ms is deserialization), Lighting 161 ms, Animated 270 ms, **Geometry 106.9 s**.

### Overhead and correctness

- **Timestamps off vs on** (editor, same views): CPU record and submit times are within run-to-run noise. For example, Lighting record p50 is 3.15–3.21 ms with the timer off and 3.00–3.25 ms with it on. Static submit p50 is 0.17–0.21 ms off and 0.15–0.18 ms on. No overhead could be measured.
- **Counter cost** (micro-benchmark): about 1.4 ns per counted draw, about 0.09 ms at 60 K draws.
- **Image parity:** captures of Bench_Static and Bench_Lighting from the unmodified `ea15a53` editor and the instrumented editor, at the same camera, are pixel-identical (every 3rd pixel compared, max channel difference 0).
- **Validation layers** (SDK 1.4.363, errors and warnings): no messages on Bench_Static, Bench_Lighting and Bench_Animated in the packaged runtime. The editor was not run under validation.
- **Tests:** CTest 81/81 pass, including the new `RenderProfiling` test (percentiles, history, counters, cost timers, and the `renderer.*` tools against a fake backend).

### Run-to-run spread (G0)

- Two editor runs on the same build and views, before the waypoint correction (both runs used the same views).
- GPU p50 moved by 4% on Static (2.07 vs 2.16 ms) and by 3.4–4% on Lighting. CPU record p50 moved by up to 12% (Static view 1: 1.93 vs 2.17 ms).
- Under the 3% G0 rule these lanes are flagged as unstable. They are usable as a baseline only with repeats and with the medians of medians compared.

## Known bottlenecks (in order of measured impact)

1. **Scene loading scales super-linearly.** Deserializing 10,003 entities takes 100.5 s (runtime and editor alike), compared with 35 ms for about 400 entities. That is about 2,800× the time for 25× the entities, or about 110× the cost per entity. It is the largest cost measured and blocks large scenes outright.
2. **No culling and no instancing.** Every mesh draws in every pass. Bench_Geometry issues 60,018 draws: 50,000 in the runtime, the rest editor ID picking. That costs 11.5 ms of CPU record time (70% of a 60 Hz frame) and 61 M triangles per frame.
3. **The directional shadow pass renders the whole scene.** It is the dominant GPU pass in the geometry-heavy and animated scenes: 4.9–5.6 ms of a 7–7.5 ms frame on Geometry, and 1.8 ms of 2.5–4 ms on Animated.
4. **Main-pass shading cost grows with light count.** Bench_Lighting spends 2.6–2.95 ms in the main pass for only 35 K triangles at editor resolution, which suggests the per-pixel cost of evaluating every light. The runtime at 1080p spends 0.45 ms on a smaller view.
5. **The editor ID-picking pass runs every frame, including in Play:** about 0.8–1.0 ms on Animated and Geometry.
6. **Cold-start pipeline creation has no pipeline cache:** about 1 s cold, with single pipelines up to 176 ms. All pipelines are also rebuilt on resize.
7. **Single graphics queue.** The async compute queue (family 2) and the transfer queues are unused.

## Limitations

- **A ~1 ms step lands in the final pass.** It appears in pass medians as about 1.0 ms in `toneMap` or `overlays` and makes some GPU distributions bimodal, for example MultiMaterial at p50 1.05 vs p95 2.17 ms. It shows up on trivial scenes and switches between views and runs, so it is not scene work.
  - The likely cause is the swapchain-image acquire wait: the submit waits at color-attachment output, and the editor has 2 images in FIFO. GPU frame time therefore includes present pacing.
  - This is not verified yet. Until then, treat `gpuFrameMs` as an upper bound and compare passes before tonemapping.
- Pass boundaries inside one render pass are approximate. Totals are exact.
- All runs are vsync-locked and GPU clocks were not pinned. Light loads let the GPU downclock, which inflates small timings.
- Only one GPU vendor was tested. No AMD, Intel or integrated GPU numbers.
- Packaged numbers come from the Release runtime logs. The Development runtime, which has MCP automation, was not packaged or measured. Packaged runs use the scene camera, so their views differ from the editor waypoints.
- Debug build not compiled. The editor was not run under validation layers.
- The repeat and timestamps-off runs used the earlier, mis-aimed waypoints. They are self-consistent but not comparable with the final editor table.

## Visual baselines (`baseline-r0/`)

`editor-static.png`, `editor-geometry.png`, `editor-geometry-inside.png`, `editor-lighting.png`, `editor-animated.png` (first waypoint each), plus `play-animated.png` and `play-lighting.png` (Editor Play, scene camera).

## Recommended adjustments to later milestones

- **Roadmap scope:** as briefed, A1 delivered roadmap R0 plus the read-only telemetry planned for R1 (device report, phase timings, nonblocking GPU timestamps). R1 can shrink to selection and ordering work.
- **Before R1 closes:** resolve the final-pass acquire-wait attribution. Options: a timestamp before and after the swapchain-writing pass, or measuring with `MAILBOX`/`IMMEDIATE`. Also add a clock-stable protocol: unlocked present plus several repeats, compared as medians of medians.
- **Add a scene-load item to the plan** (asset pipeline or R2): fix the super-linear deserializer before large-scene benchmarks mean anything.
- **Make culling and instancing an early renderer milestone,** ahead of new effects. They are the dominant CPU and shadow costs. `multiDrawIndirect` and `drawIndirectFirstInstance` are available but not enabled.
- **Add a `VkPipelineCache`** (persisted) when pipelines are next touched. Consider avoiding pipeline recreation on resize.
- **Skip the editor ID pass** when no pick is pending, or render it on demand.
- **Enable `VK_EXT_memory_budget`** so budgets come from the driver.
- **Plan descriptor indexing (bindless) as an explicit enablement step.** It is supported but off.
- **Extend the matrix** to a second vendor, the Development package with MCP, editor validation runs and a Debug build.
