# Cumulative rendering benchmarks, R0 → I1

Measured 2026-12-21 for the [rendering foundation review](RENDERING_FOUNDATION_REVIEW.md). **The I1 numbers below are the performance baseline for A4 and later rendering milestones.** Raw data is in `build/rendering-baseline/review/` (not committed): `editor/{s1,s3,s4,i1}-r{1,2,3}-1.json`, `editor_compare.md` (every metric, every view), `runtime-rel/`, `runtime-dev/`, `runtime-dev-large/`, `lifecycle/`, plus the logs in `build/rendering-baseline/logs/review-*`.

## What was compared, and what could not be

| Build | Snapshot | Used for | Why this one |
|---|---|---|---|
| **R0** (`ea15a53`, unmodified) | `build/baseline-unmodified-release` | Visual comparison only | Has no profiler, renders only with FIFO (vsync), and loads scenes quadratically (10k entities: 107 s). It cannot produce comparable timings. Its timings appear only as **historical** data below. |
| **A2** packaged runtime | `build/rendering-baseline/package-release` (Release), `package-dev` (Development) | Runtime comparison | Earliest runtime with the profiler, uncapped present and the linear scene loader. Its renderer is R0's: A2 changed loading, logging, the pipeline cache and editor-only ID picking, none of which the runtime frame uses. A2's Geometry record time in the runtime (9.73 ms) matches R0's (9.64 ms). |
| **S1** editor | `build/s2-baseline-bin` | Editor baseline | Earliest editor kept with the profiler and uncapped present. Its renderer is R0's plus A3's render scene: no culling, no instancing, no shadow culling, a fixed 1,024-slot material table. |
| **S3**, **S4**, **I1** editors | `build/rendering-baseline/{s3,s4,i1}-editor` | Milestone steps | Final Release editors of each milestone. I1 is the current tree (no code has changed since). |

No A1-instrumented R0 editor and no A2 or S2 editor binary were kept, so those steps are not reproduced.

**Conditions (all reproduced runs):** one machine (RTX 4090, driver 621.47, i9-13900KF, Windows 11 Pro 26300; only adapter enumerated), Release builds, `IMMEDIATE` present (`HEPHAESTUS_PRESENT_MODE`), editor viewport maximized (2907×1347), runtime window 1920×1080 with vsync off. The scenes are byte-identical across builds: the editor builds all opened the same generated project (`build/rendering-baseline/project`, regenerated before the runs), and the A2, S4 and I1 packages contain identical scene files (the newer scenes were copied into a copy of the A2 package). Editor: per view, 60 warmup frames then 300 measured frames; 3 rounds, each round S1 → S3 → S4 → I1 in fresh editors, so drift hits all builds alike; GPU clocks sampled every 200 ms during each window. Runtime: last 300-frame summary after 16 s, 3 rounds interleaved A2 → S4 → I1. A2 needed more than 16 s to reach 300 frames on Vis_25000 and ShadowLights_10000, so those two scenes were rerun for 60 s in 2 more rounds for every build (A2 has 2 samples there, S4 and I1 have 3). No driver or clock setting was changed.

**Reported statistic:** the median over runs of each run's per-view median (p95/p99 likewise). "All runs" includes every run. The **clock-controlled** variant keeps only runs whose median graphics clock is within 5% of the highest median any build reached on that view.

### Two definitions of CPU frame time

- **RenderFrame CPU** (`cpuFrameMs`) is the renderer's `RenderFrame` call: wait, prepare, record and submit. Every report from A1 to I1 quoted this figure as "CPU frame".
- **Frame interval** (`frameIntervalMs`) is the time between consecutive frames' pacing points. It adds everything the host does outside the renderer: render-scene synchronization, the editor UI, scripts and physics in Play.

At small scale the two agree within 0.1 ms. At 50k objects they differ by 5–6 ms, mostly render-scene sync (see [the foundation review](RENDERING_FOUNDATION_REVIEW.md#remaining-technical-debt)). This document reports both. **The frame interval is the number a user feels.**

### How to read the GPU numbers

The GPU drops its clock when it has little to do. S1 is so CPU-bound at 25k–50k objects (12–29 ms of recording against a few ms of GPU work) that its GPU ran at 585–1,000 MHz on those views, against 2,805 MHz at full clock. So:

- S1's GPU times on large views are inflated by clock, not just by workload, and those views have no clock-controlled S1 sample.
- I1 at 50k is now partly CPU-bound for the same reason (median 900–1,155 MHz on Vis_50000 and Outdoor_50000).

Workload reductions are shown independently of clock by draws and triangles, and by per-pass times on views where both builds ran at full clock.

## Headline: S1 → I1, editor, Release

All runs. The full per-view table is in [Appendix A](#appendix-a-every-editor-view-s1-s3-s4-i1).

| Workload | View | RenderFrame CPU (ms) | Frame interval (ms) | GPU (ms) | Draws | Triangles |
|---|---|---|---|---|---|---|
| Small | Empty | 0.30 → 0.30 (0%) | 0.32 → 0.32 (0%) | 0.07 → 0.07 | — | — |
| Small | Vis_400, everything visible | 0.34 → 0.35 (+2%) | 0.40 → 0.40 (−1%) | 0.15 → 0.14 | — | — |
| Static geometry | Static · 0 | 0.45 → 0.41 (−9%) | 0.50 → 0.46 (−6%) | 0.21 → 0.20 | 2,014 → 118 | 1.04 M → 0.99 M |
| Repeated geometry | Geometry · 0 (10k spheres) | 4.47 → 1.13 (−75%) | 5.19 → 2.24 (−57%) | 3.13 → 2.42 (−23%)† | 50,014 → 118 | 51.2 M → 32.6 M |
| Repeated geometry | Vis_10000 · all | 5.08 → 0.91 (−82%) | 5.80 → 1.60 (−72%) | 1.97 → 0.93 (−53%) | 50,009 → 113 | 25.9 M → 14.2 M |
| Unique geometry | Unique_1000 (1,000 distinct meshes) | 0.75 → 0.45 (−40%) | 0.84 → 0.54 (−36%) | 0.21 → 0.20† | 5,009 → 4,679 | 0.06 M → 0.06 M |
| Large indoor | Indoor_25000 · room | 12.80 → 2.22 (−83%) | 15.07 → 4.80 (−68%) | 6.23 → 1.28 (−80%)* | 128,009 → 219 | 27.4 M → 10.9 M |
| Large outdoor | Outdoor_50000 · overview | 27.66 → 5.77 (−79%) | 32.65 → 11.46 (−65%) | 13.95 → 2.86 (−79%)* | 250,009 → 18,687 | 97.7 M → 19.5 M |
| Large outdoor | Outdoor_50000 · eye level | 27.92 → 4.76 (−83%) | 33.31 → 10.41 (−69%) | 14.13 → 1.98 (−86%)* | 250,009 → 5,718 | 97.7 M → 14.5 M |
| Lighting-heavy | Lighting · 0 (32 local lights, 12 shadowed) | 0.57 → 0.59 (+2%) | 0.62 → 0.62 (0%) | 0.35 → 0.35† | 2,713 → 174 | 0.03 M → 0.02 M |
| Shadow-heavy | ShadowLights_10000 · street | 18.90 → 1.60 (−92%) | 19.77 → 2.39 (−88%) | 5.45 → 0.72 (−87%)* | — | — |
| Shadow-heavy | ShadowTowers · courtyard | 0.50 → 0.45 (−9%) | 0.56 → 0.51 (−9%) | 0.27 → 0.24 (−11%) | — | — |
| Animated characters | Animated · 0 (static pose) | 0.79 → 0.76 (−4%) | 0.85 → 0.82 (−4%) | 0.58 → 0.55† | 1,454 → 266 | 4.44 M → 4.22 M |
| Animated characters | Play Animated (16 skinned, walking) | 0.47 → 0.44 (−5%) | 0.81 → 0.81 (0%) | 0.55 → 0.54 | 1,447 → 267 | 4.44 M → 4.44 M |
| Mixed gameplay | Play Mixed_5000 | 2.96 → 0.56 (−81%) | 3.87 → 1.45 (−62%) | 1.12 → 0.68 (−39%)† | 24,802 → 159 | 14.1 M → 8.5 M |
| Mixed gameplay | Play Mixed_25000 | 13.45 → 2.48 (−82%) | 20.50 → 8.95 (−56%) | 9.85 → 2.69 (−73%)* | 124,002 → 359 | 70.4 M → 28.1 M |
| 50,000 entities | Vis_50000 · everything visible | 27.88 → 7.72 (−72%) | 32.82 → 13.81 (−58%) | 15.34 → 5.85 (−62%)* | 250,009 → 111 | 129.5 M → 51.8 M |
| 50,000 entities | Vis_50000 · nothing visible | 28.00 → 2.40 (−91%) | 33.18 → 8.12 (−76%) | 15.22 → 1.49 (−90%)* | 250,009 → 16 | 129.5 M → 8.1 M |
| Per-entity materials | SharedMaterials_25000 · all‡ | 27.41 → 2.03 (−93%) | 29.30 → 4.00 (−86%) | 11.66 → 1.78 (−85%)* | 125,009 → 23 | 64.8 M → 27.0 M |
| Per-entity materials | Materials_5000‡ | 2.47 → 0.15 (−94%) | 2.82 → 0.51 (−82%) | 0.31 → 0.06 (−82%)† | 25,009 → 10 | 0.30 M → 0.00 M |

\* S1 ran this view at a reduced GPU clock (585–1,000 MHz; I1 at 840–2,805 MHz), so part of the GPU change is clock. The draw and triangle reductions are not.
† Both builds at full clock on every run (clock-controlled = all runs).
‡ S1 renders this scene incorrectly. Past 1,024 material draws per frame, every further draw used the default grey material (fixed in S3). Its workload is the same draw count, but its image is wrong.

**Where the CPU savings come from**, Vis_50000 everything visible (RenderFrame, S1 → I1):

| | S1 | I1 |
|---|---|---|
| Command recording | 27.75 ms | 0.24 ms |
| Draw-list preparation, materials included | ≈ 0 (no lists) | 7.29 ms |
| Render-scene sync (outside RenderFrame) | 4.52 ms | 5.74 ms |
| Frame interval | 32.82 ms | 13.81 ms |

S3 replaced 250,009 recorded draws with 111 instanced draws. That moved the cost into list preparation (13.1 ms in S3). I1 halved it by caching materials. S4 removed shadow casters that cannot reach the view.

**Clock-controlled check.** Views with clock-controlled samples in both S1 and I1 agree with the all-run CPU change within 1 percentage point. These include Lighting, Animated, Geometry, Materials_5000, Unique_1000, Play Mixed_5000 and the Vis_400–Vis_5000 views. GPU changes on those views come from pass time at equal clock: for example, the Geometry · 1 directional shadow went 2.39 → 0.81 ms and the Vis_5000 directional shadow 0.69 → 0.37 ms, both at 2,805 MHz.

## Milestone ladder (editor, all runs)

| View | S1 | S3 | S4 | I1 | Main contributor |
|---|---|---|---|---|---|
| Vis_50000 all, RenderFrame CPU | 27.88 | 13.49 | 14.35 | 7.72 | S3 instancing; I1 materials |
| Vis_50000 all, frame interval | 32.82 | 18.38 | 19.15 | 13.81 | as above |
| Vis_50000 none, RenderFrame CPU | 28.00 | 5.82 | 2.35 | 2.40 | S2 culling + S3; S4 shadow culling |
| Outdoor_50000 overview, RenderFrame CPU | 27.66 | 18.02 | 16.29 | 5.77 | I1 (each object has its own material) |
| Geometry · 0, GPU | 3.13 | 3.47 | 2.07 | 2.42 | S4 shadow culling; I1 draw order +0.35 (see below) |
| ShadowLights_10000 overview, RenderFrame CPU | 18.49 | — | — | 1.67 | S3 + S4 |
| SharedMaterials_25000 all, RenderFrame CPU | 27.41 | 3.88 | 4.27 | 2.03 | S3; I1 |
| Play Mixed_25000, frame interval | 20.50 | 9.95 | 10.20 | 8.95 | S3; the rest is scripts and physics |

### Regressions and non-improvements found

| Item | Measured | Cause | Disposition |
|---|---|---|---|
| Bench_Geometry GPU, I1 vs S4 | View 0: 2.07 → 2.42 ms (directional shadow 1.42 → 1.61). View 1: 1.13 → 1.32 ms (main pass 0.28 → 0.47). Identical on every run. | I1 orders batches by first use, which is deterministic. S4's order followed buffer handle values. The image is identical, but the order has more overdraw in this scene. | Known from I1. Fix with front-to-back opaque order (I4 B). Still 23% / 57% faster than S1. |
| Render-scene sync, I1 vs S4 | Vis_25000: 2.0 → 2.2–2.8 ms. Vis_50000: 4.6 → 5.0–6.4 ms. Indoor_25000: 2.2 → 2.3–3.0 ms. All 3 runs. | **Not found by I1.** I1 added one field (`contentSync`) and one compare to the sync loop. The most likely cause is cache pressure: the sync walks about 48 MB of records per frame, and I1 adds a 4 MB record cache that is touched every frame. Not confirmed. | Net frame interval is still 5.3 ms better than S4 at Vis_50000. Listed under incremental sync in the review. |
| Small scenes | Within ±5% (CPU and GPU) on Empty, Vis_400, Static, Lighting, Animated, Transparent, ShadowTowers | Nothing to gain: few objects, little CPU work. | As intended. No small-scene regression. |
| Unique geometry | 4,679 draws remain (each mesh is distinct) | Instancing cannot merge distinct meshes. | As designed. CPU is still 40% lower. |
| GPU memory | Peak VMA usage 257.5 MiB → 270.9 MiB (Vis_50000) and 297.7 MiB (Outdoor_50000). Buffers 0.8 → 11.8 / 27.3 MiB. | Persistent instance rows (80 bytes per record per swapchain image) and per-pass streams since S3. | Bounded by scene size and held until the next larger scene. Render targets (202 MiB) still dominate. |

## Submission, materials and upload (editor, I1)

| View | Draws | Triangles | Recording | Material work | Material upload | Total upload per frame |
|---|---|---|---|---|---|---|
| Vis_50000 all | 111 | 51.8 M | 0.24 ms | 0.001 ms | 0 bytes | 0.39 MiB (instance stream) |
| Outdoor_50000 overview | 18,687 | 19.5 M | 0.75 ms | 0.001 ms | 0 bytes | 0.20 MiB (S4: 4.76 MiB) |
| SharedMaterials_25000 all | 23 | 27.0 M | 0.11 ms | 0.001 ms | 0 bytes | 0.20 MiB |
| Static · 0 | 118 | 0.99 M | 0.03 ms | ≈ 0 | 0 bytes | 0.01 MiB |

S1 had no material table: it wrote one `MaterialUBO` slot per draw, up to 1,024 per frame, and every draw past that used the default material. Its 0.25 MiB of uploads per frame at 50k (`editor_compare.md`) is consistent with that capped table (1,024 × 208 bytes plus other uploads).

## Memory and scalability

| | S1 | I1 |
|---|---|---|
| Render-scene records at 50k objects | 45.7 MiB | 46.1 MiB (+8 bytes per record) |
| Material registry / record cache at 50k | — | 0.03 MiB / 3.8 MiB (Vis_50000) |
| Peak VMA usage (editor, 2907×1347) | 257.5 MiB (every scene) | 270.9 MiB (Vis_50000) to 324.4 MiB (after the animated and 50k scenes); retained, not shrunk |
| Scaling of RenderFrame CPU, 5k → 50k (Vis, everything visible) | 2.76 → 27.88 ms (10.1×) | 0.52 → 7.72 ms (14.8×; preparation grows faster than objects at full visibility) |
| Scaling of frame interval, 5k → 50k | 3.11 → 32.82 ms | 0.85 → 13.81 ms |

Process memory and per-scene lifecycle memory are in [scene lifecycle](#scene-loading-play-mode-and-pipelines).

## Packaged runtime, A2 → S4 → I1

### Release runtime (1920×1080, vsync off, scene camera, 3 rounds)

| Scene | RenderFrame CPU (ms) A2 / S4 / I1 | Frame interval (ms) A2 / S4 / I1 | Interval p99 A2 / S4 / I1 | GPU (ms) A2 / S4 / I1 | Draws A2 → I1 | Triangles A2 → I1 | Deserialize (ms) A2 / I1 | Interval A2 → I1 |
|---|---|---|---|---|---|---|---|---|
| Static | 0.51 / 0.28 / 0.29 | 0.52 / 0.31 / 0.31 | 0.63 / 0.45 / 0.48 | 0.10 / 0.06 / 0.06 | 2,007 → 36 | 1.04 M → 0.19 M | 12.7 / 2.7 | −0.21 ms (−40%) |
| Lighting | 1.32 / 0.35 / 0.35 | 1.32 / 0.37 / 0.37 | 1.48 / 0.51 / 0.52 | 0.18 / 0.12 / 0.12 | 2,674 → 53 | 0.03 M → 0.01 M | 9.5 / 1.5 | −0.95 ms (−72%) |
| Animated (16 walking characters) | 0.51 / 0.10 / 0.10 | 0.74 / 0.44 / 0.44 | 1.17 / 0.66 / 0.66 | 0.49 / 0.11 / 0.11 | 1,447 → 35 | 4.44 M → 0.66 M | 9.2 / 2.1 | −0.30 ms (−40%) |
| Geometry (10k) | 9.73 / 0.64 / 0.44 | 9.74 / 1.17 / 0.94 | 10.33 / 1.53 / 1.24 | 4.20 / 0.54 / 0.54 | 50,007 → 41 | 51.2 M → 9.3 M | 464 / 60 | −8.80 ms (−90%) |
| Transparent | 0.67 / 0.30 / 0.31 | 0.68 / 0.35 / 0.35 | 0.80 / 0.49 / 0.49 | 0.11 / 0.10 / 0.10 | 2,202 → 101 | 0.03 M → 0.00 M | 22.5 / 3.8 | −0.33 ms (−48%) |
| ShadowTowers | 2.21 / 0.38 / 0.38 | 2.22 / 0.41 / 0.41 | 2.40 / 0.56 / 0.55 | 0.44 / 0.16 / 0.16 | 2,307 → 107 | 0.03 M → 0.00 M | 13.4 / 3.2 | −1.81 ms (−82%) |
| Mixed_5000 | 10.05 / 0.38 / 0.31 | 10.66 / 1.16 / 1.09 | 11.98 / 1.89 / 1.62 | 2.55 / 0.15 / 0.15 | 24,802 → 98 | 14.1 M → 1.75 M | 222 / 32 | −9.56 ms (−90%) |
| Outdoor_10000 | 11.18 / 0.95 / 0.63 | 11.20 / 1.50 / 1.23 | 11.60 / 1.82 / 1.60 | 3.10 / 0.32 / 0.28 | 50,002 → 966 | 19.5 M → 2.95 M | 473 / 65 | −9.97 ms (−89%) |
| Materials_5000‡ | 5.12 / 0.30 / 0.24 | 5.13 / 0.57 / 0.49 | 6.10 / 0.72 / 0.68 | 0.80 / 0.06 / 0.06 | 25,002 → 205 | 0.30 M → 0.05 M | 208 / 31 | −4.64 ms (−90%) |
| Vis_25000‡ (60 s runs) | 28.14 / 2.03 / 1.31 | 28.17 / 3.82 / 3.21 | 29.73 / 5.89 / 3.91 | 10.26 / 1.27 / 0.88 | 125,002 → 110 | 64.8 M → 12.4 M | 1,098 / 158 | −24.96 ms (−89%) |
| ShadowLights_10000‡ (60 s runs) | 59.62 / 1.83 / 1.54 | 59.65 / 2.40 / 2.13 | 63.12 / 2.79 / 2.54 | 4.75 / 0.69 / 0.64 | 59,543 → 137 | 20.7 M → 7.6 M | 475 / 61 | −57.52 ms (−96%) |

‡ The A2 runtime draws the excess past 1,024 materials in grey ("Material UBO capacity exceeded (1024)" in its log), so its image is wrong; the workload is the same draw count.

- **A2's GPU times are inflated by clock.** A2 ran Mixed_5000, Outdoor_10000 and Materials_5000 at 495–705 MHz, Lighting at 1,950 MHz and Geometry at 1,688 MHz. S4 and I1 ran at 2,220–2,805 MHz. The triangle counts carry the workload comparison: Geometry 51.2 M → 9.3 M.
- **Small scenes gain more in the runtime than in the editor** (Static −40%, Lighting −72% frame interval). Draws fall further (Static 2,007 → 36 against 2,014 → 118 in the editor): the runtime scene camera sees less of each scene than the editor waypoints, and the runtime has no editor passes.
- **Deserialization:** about 7× faster, from S1's in-place JSON parser. A2 had already made loading linear.

### Development runtime

The Development package runs the Debug-built player (`package-dev*`, matching `Debug/HephaestusGame.exe`), so its absolute numbers measure a Debug build. It is CPU-bound with the GPU at 210–650 MHz.

| Scene | RenderFrame CPU (ms) A2 / S4 / I1 | Frame interval (ms) A2 / S4 / I1 | GPU (ms) A2 / S4 / I1 | Deserialize (ms) A2 / S4 / I1 | Interval A2 → I1 |
|---|---|---|---|---|---|
| Static (2 rounds) | 23.14 / 0.99 / 0.88 | 23.24 / 2.72 / 2.62 | 0.34 / 0.22 / 0.22 | 138 / 74 / 75 | −20.6 ms (−89%) |
| Transparent (2 rounds) | 29.03 / 2.17 / 1.86 | 29.13 / 4.71 / 4.38 | 0.48 / 0.38 / 0.38 | 210 / 109 / 110 | −24.7 ms (−85%) |
| Animated (2 rounds) | 15.16 / 0.72 / 0.69 | 18.38 / 6.04 / 6.02 | 1.73 / 0.39 / 0.39 | 103 / 57 / 56 | −12.4 ms (−67%) |
| Lighting (1 round, 60-frame window) | 47.19 / 1.37 / 1.31 | 47.31 / 2.36 / 2.34 | 0.63 / 0.40 / 0.39 | 82 / 38 / 39 | −45.0 ms (−95%) |
| ShadowTowers (1 round, 60-frame window) | 34.14 / 2.47 / 1.93 | 34.31 / 4.42 / 3.89 | 1.14 / 0.69 / 0.70 | 149 / 86 / 86 | −30.4 ms (−89%) |
| Materials_5000‡ (1 round, 60-frame window) | 248.6 / 4.85 / 4.28 | 248.8 / 23.49 / 22.96 | 1.52 / 0.24 / 0.24 | 1,678 / 846 / 847 | −225.8 ms (−91%) |
| Geometry (1 round, 60-frame window) | — / 4.78 / 3.36 | — / 42.07 / 41.09 | — / 1.70 / 1.71 | — / 1,678 / 1,666 | — |
| Mixed_5000 | — / 4.30 / 3.53 | — / 67.50 / 66.22 | — / 0.42 / 0.42 | — / 900 / 877 | — |
| Outdoor_10000 | — / 20.01 / 16.26 | — / 57.35 / 53.94 | — / 1.30 / 1.28 | — / 1,669 / 1,727 | — |
| ShadowLights_10000 | — / 14.05 / 10.78 | — / 51.40 / 48.30 | — / 2.28 / 2.20 | — / 1,663 / 1,662 | — |
| Vis_25000 | — / 14.75 / 8.27 | — / 109.11 / 102.44 | — / 2.15 / 2.15 | — / 4,128 / 4,132 | — |

- **A2 is missing on five scenes.** The Debug-built A2 player did not complete one 60-frame window within 45 s on any scene of 5,000 or more objects, so those rows have no A2 data.
- **I1 against S4 in Debug.** Renderer CPU is 4–44% lower (Vis_25000 14.75 → 8.27 ms), but the frame interval improves only 1–6%. In a Debug build the host (render-scene sync, physics, scripts, editor-free runtime systems) dominates the frame: Vis_25000 spends 8 ms in the renderer of a 102 ms frame.
- Development numbers are Debug-build numbers and should not be used as performance targets. Use them only to check that the Development runtime runs every scene.

## Scene loading, Play Mode and pipelines

Editor, Release, `scene.open` and Play round trips over MCP (milliseconds of wall-clock time). Median of 2 fresh-editor runs per build, interleaved S1, I1, S1, I1. The first I1 run failed at its first MCP call and was rerun. Peak private bytes were sampled every 5 ms.

| Scene | Open cold S1 → I1 | Open warm | Play start | Play stop | Unload | Peak private MiB (cold open) S1 → I1 | VMA MiB after open S1 → I1 |
|---|---|---|---|---|---|---|---|
| Load_100 | 23 → 26 | 16 → 32 | 173 → 182 | 58 → 43 | 20 → 29 | 902 → 903 | 258 → 258 |
| Load_400 | 42 → 25 | 30 → 29 | 51 → 59 | 48 → 55 | 31 → 20 | 931 → 930 | 258 → 258 |
| Load_1000 | 14 → 50 | 22 → 24 | 58 → 35 | 50 → 44 | 6 → 33 | 935 → 932 | 258 → 258 |
| Load_5000 | 52 → 64 | 62 → 58 | 48 → 82 | 106 → 107 | 28 → 19 | 952 → 949 | 258 → 258 |
| Load_10000 | 102 → 101 | 94 → 107 | 100 → 88 | 189 → 171 | 14 → 24 | 991 → 985 | 258 → 264 |
| Load_25000 | 221 → 204 | 229 → 220 | 156 → 177 | 389 → 394 | 38 → 28 | 1,097 → 1,089 | 258 → 278 |
| Load_50000 | 428 → 421 | 426 → 420 | 342 → 305 | 776 → 753 | 52 → 40 | 1,301 → 1,282 | 258 → 271 |
| Mixed_100 | 18 → 33 | 33 → 12 | 44 → 46 | 80 → 50 | 13 → 15 | 1,141 → 1,077 | 258 → 271 |
| Mixed_400 | 16 → 29 | 33 → 22 | 68 → 50 | 59 → 52 | 18 → 8 | 1,067 → 1,004 | 258 → 271 |
| Mixed_1000 | 88 → 97 | 46 → 34 | 42 → 60 | 65 → 85 | 19 → 36 | 1,131 → 1,066 | 284 → 298 |
| Mixed_5000 | 78 → 81 | 82 → 82 | 207 → 162 | 201 → 185 | 12 → 27 | 1,136 → 1,070 | 284 → 298 |
| Mixed_10000 | 137 → 125 | 130 → 131 | 340 → 300 | 332 → 339 | 36 → 32 | 1,167 → 1,098 | 284 → 298 |
| Mixed_25000 | 296 → 297 | 316 → 320 | 695 → 722 | 759 → 770 | 42 → 22 | 1,253 → 1,186 | 284 → 298 |
| Mixed_50000 | 597 → 575 | 601 → 587 | 1341 → 1283 | 1468 → 1426 | 58 → 35 | 1,427 → 1,360 | 284 → 298 |
| Unique_10 | 65 → 69 | 14 → 21 | 51 → 50 | 39 → 47 | 30 → 18 | 1,241 → 1,146 | 284 → 298 |
| Unique_100 | 213 → 204 | 25 → 20 | 28 → 61 | 66 → 64 | 16 → 34 | 1,160 → 1,066 | 284 → 298 |
| Unique_1000 | 1369 → 1202 | 31 → 31 | 32 → 42 | 57 → 46 | 8 → 34 | 1,164 → 1,071 | 284 → 298 |

- **Unchanged since S1, as expected.** No milestone after S1 touched loading or Play transitions. Differences under about 30 ms are run-to-run noise on these sub-100 ms operations: S1's own two runs differ by that much. At 25k–50k objects, open, Play start and Play stop agree within ±10%.
- **Unique_1000 cold open** (1,000 distinct meshes) shows 1,369 → 1,202 ms. That is within the spread of the four runs (1,182–1,523 ms); unique-asset loading (import plus one upload with a wait per mesh, roadmap L4/L5) has not changed since S1.
- **Process memory:** I1's peak private bytes are 60–95 MiB lower on the mixed and unique scenes and equal on the load ladder. GPU (VMA) usage is 14–20 MiB higher once instance buffers exist. Both are retained after a large scene (allocator blocks are not shrunk).
- **Historical, not reproduced:**
  - R0 opened Bench_Geometry (10k objects) in 106.9 s in the editor; I1 opens it in 90 ms (`scene.open` in the editor benchmark runs).
  - S1's report measured the A3 baseline at 1,190 ms open, 525 ms Play start and 2,321 ms Play stop at 25k; I1 takes 204 / 177 / 394 ms.
  - The original R0 editor still cannot open Bench_Geometry before its own automation request times out (quadratic number parsing), so this review's R0 visual run has no Geometry capture.

**Pipeline creation** (editor startup, warm driver cache and the A2 `VkPipelineCache` present): S1 created 31 graphics pipelines in 2.86 ms and 3 compute pipelines in 0.45 ms. I1 created the same 31 + 3 in 2.76 ms + 0.44 ms. No milestone since A2 added a pipeline or changed creation cost. Historical: R0 needed 845 ms cold and 7.2 ms warm (89 pipelines, no pipeline cache). A2 measured 31 pipelines at 18.5 ms with an empty cache and 2.6 ms with it loaded.

## Historical results (not reproduced here)

These come from the milestone reports. They were measured under each report's own conditions and are **not** directly comparable with the tables above.

| Source | Condition | Figure |
|---|---|---|
| [R0](RENDERING_BASELINE_R0.md) | FIFO (vsync), A1 instrumentation | Editor Geometry: CPU record 11.5 ms, GPU 7.5 ms, 60,018 draws, 61.4 M triangles. Runtime Geometry: deserialize 100.5 s, record 9.64 ms. Editor scene open: Geometry 106.9 s. Cold start: 845 ms of pipeline creation. |
| [A2](RENDERING_A2_REPORT.md) | Uncapped | 10k-entity load 100.5 s → 0.46 s. ID pass only on demand. Pipeline cache: 18.5 → 2.6 ms. |
| [A3](RENDERING_A3_REPORT.md) | Uncapped | Shared render scene; pixel-identical to A2 and R0; no performance target. |
| [S1](RENDERING_S1_REPORT.md) | Editor, 25k | Scene open 1,190 → 242 ms. Play start 525 → 190 ms. Play stop 2,321 → 388 ms. Runtime deserialize 1,116 → 153 ms. |
| [S2](RENDERING_S2_REPORT.md) | Editor, 25k, nothing visible | Record 12.4 → 9.5 ms with the sun shadow; 3.84 → 0.24 ms without it. Queries ≤ 0.1 ms at 50k. |
| [S3](RENDERING_S3_REPORT.md) | Editor, Vis_50000 all | CPU 28.81 → 14.04 ms. GPU 16.18 → 7.36 ms. Draws 250,009 → 117. |
| [S4](RENDERING_S4_REPORT.md) | Editor, Geometry | Sun shadow GPU 2.83 → 1.41 / 0.81 ms (views 0 / 1). |
| [I1](RENDERING_I1_REPORT.md) | Editor, Vis_50000 all | CPU 14.85 → 7.67 ms. Material upload 0 bytes on unchanged frames. |

**Cross-check:** this review's reruns agree with the recorded milestone numbers. S3 Vis_50000 all: 13.49 now, 14.04 recorded. S4: 14.35 now, 14.85 in I1's runs. I1: 7.72 now, 7.67 in I1's runs.

## Appendix A: every editor view, S1 / S3 / S4 / I1

All runs; ms; medians of 3 runs. S1's GPU clock matters on the large views (see [How to read the GPU numbers](#how-to-read-the-gpu-numbers)).

| View | RenderFrame CPU S1 / S3 / S4 / I1 | S1→I1 | Frame interval S1 → I1 | S1→I1 | GPU S1 / S3 / S4 / I1 | S1→I1 | GPU clock S1 / I1 (MHz) |
|---|---|---|---|---|---|---|---|
| Empty · 0 | 0.30 / 0.31 / 0.30 / 0.30 | +0% | 0.32 → 0.32 | -0% | 0.07 / 0.07 / 0.07 / 0.07 | -0% | 2,805 / 2,805 |
| Vis_400 · all | 0.34 / 0.36 / 0.36 / 0.35 | +2% | 0.40 → 0.40 | -1% | 0.15 / 0.14 / 0.14 / 0.14 | -4% | 2,805 / 2,805 |
| Vis_400 · half | 0.32 / 0.34 / 0.34 / 0.33 | +3% | 0.39 → 0.38 | -4% | 0.13 / 0.13 / 0.12 / 0.12 | -13% | 2,805 / 2,805 |
| Vis_400 · tenth | 0.35 / 0.36 / 0.33 / 0.34 | -4% | 0.41 → 0.39 | -6% | 0.15 / 0.14 / 0.13 / 0.13 | -16% | 2,805 / 2,805 |
| Vis_400 · none | 0.31 / 0.32 / 0.27 / 0.27 | -14% | 0.37 → 0.31 | -16% | 0.11 / 0.10 / 0.05 / 0.05 | -51% | 2,805 / 2,805 |
| Vis_1000 · all | 0.57 / 0.41 / 0.39 / 0.40 | -30% | 0.66 → 0.47 | -28% | 0.25 / 0.23 / 0.21 / 0.21 | -13% | 2,805 / 2,805 |
| Vis_1000 · half | 0.56 / 0.39 / 0.35 / 0.36 | -36% | 0.65 → 0.43 | -33% | 0.24 / 0.21 / 0.17 / 0.17 | -27% | 2,805 / 2,805 |
| Vis_1000 · tenth | 0.56 / 0.41 / 0.37 / 0.37 | -35% | 0.66 → 0.45 | -32% | 0.25 / 0.23 / 0.18 / 0.19 | -26% | 2,805 / 2,805 |
| Vis_1000 · none | 0.57 / 0.36 / 0.23 / 0.23 | -60% | 0.65 → 0.31 | -52% | 0.21 / 0.18 / 0.05 / 0.05 | -75% | 2,805 / 2,805 |
| Vis_5000 · all | 2.76 / 0.98 / 1.05 / 0.52 | -81% | 3.11 → 0.85 | -73% | 0.90 / 0.86 / 0.58 / 0.58 | -35% | 2,805 / 2,805 |
| Vis_5000 · half | 2.74 / 0.75 / 0.78 / 0.44 | -84% | 3.10 → 0.77 | -75% | 0.95 / 0.79 / 0.43 / 0.44 | -54% | 2,805 / 2,805 |
| Vis_5000 · tenth | 2.74 / 0.74 / 0.54 / 0.42 | -85% | 3.10 → 0.75 | -76% | 0.98 / 0.80 / 0.48 / 0.49 | -50% | 2,685 / 2,805 |
| Vis_5000 · none | 2.73 / 0.63 / 0.17 / 0.16 | -94% | 3.09 → 0.49 | -84% | 0.91 / 0.70 / 0.06 / 0.06 | -93% | 2,715 / 2,805 |
| Vis_10000 · all | 5.08 / 1.95 / 2.06 / 0.91 | -82% | 5.80 → 1.60 | -72% | 1.97 / 1.66 / 0.92 / 0.93 | -53% | 2,430 / 2,805 |
| Vis_10000 · half | 5.09 / 1.45 / 1.46 / 0.74 | -86% | 5.82 → 1.42 | -76% | 1.98 / 1.53 / 0.71 / 0.71 | -64% | 2,430 / 2,805 |
| Vis_10000 · tenth | 5.11 / 0.94 / 0.93 / 0.68 | -87% | 5.82 → 1.34 | -77% | 1.94 / 1.64 / 0.72 / 0.73 | -63% | 2,520 / 2,805 |
| Vis_10000 · none | 5.10 / 0.75 / 0.31 / 0.30 | -94% | 5.81 → 0.99 | -83% | 1.94 / 1.55 / 0.09 / 0.09 | -95% | 2,460 / 2,805 |
| Vis_25000 · all | 12.42 / 5.28 / 5.66 / 2.49 | -80% | 14.63 → 4.82 | -67% | 4.89 / 4.09 / 2.00 / 1.71 | -65% | 2,400 / 2,805 |
| Vis_25000 · half | 12.59 / 3.91 / 3.93 / 2.01 | -84% | 14.84 → 4.53 | -69% | 4.92 / 3.75 / 1.68 / 1.17 | -76% | 2,385 / 2,805 |
| Vis_25000 · tenth | 12.45 / 2.51 / 2.31 / 1.79 | -86% | 14.56 → 4.27 | -71% | 4.88 / 3.50 / 1.35 / 1.35 | -72% | 2,460 / 2,790 |
| Vis_25000 · none | 12.39 / 2.04 / 0.92 / 0.90 | -93% | 14.54 → 3.18 | -78% | 4.79 / 3.33 / 0.32 / 0.33 | -93% | 2,490 / 2,805 |
| Vis_50000 · all | 27.88 / 13.49 / 14.35 / 7.72 | -72% | 32.82 → 13.81 | -58% | 15.34 / 8.16 / 7.74 / 5.85 | -62% | 885 / 1,110 |
| Vis_50000 · half | 27.86 / 10.04 / 9.66 / 5.43 | -81% | 32.59 → 10.68 | -67% | 15.33 / 7.47 / 5.47 / 4.45 | -71% | 870 / 930 |
| Vis_50000 · tenth | 27.70 / 6.90 / 5.99 / 4.57 | -84% | 32.48 → 9.82 | -70% | 14.91 / 6.85 / 4.41 / 3.83 | -74% | 915 / 1,155 |
| Vis_50000 · none | 28.00 / 5.82 / 2.35 / 2.40 | -91% | 33.18 → 8.12 | -76% | 15.22 / 6.61 / 1.36 / 1.49 | -90% | 900 / 915 |
| VisNoShadow_25000 · all | 4.04 / 3.97 / 4.31 / 1.37 | -66% | 6.09 → 3.78 | -38% | 1.98 / 0.83 / 1.55 / 1.23 | -38% | 810 / 2,100 |
| VisNoShadow_25000 · half | 4.05 / 2.52 / 2.58 / 0.97 | -76% | 6.09 → 3.21 | -47% | 1.97 / 0.75 / 1.09 / 0.69 | -65% | 810 / 2,040 |
| VisNoShadow_25000 · tenth | 4.08 / 0.93 / 1.07 / 0.60 | -85% | 6.14 → 2.84 | -54% | 2.03 / 0.41 / 0.46 / 0.32 | -84% | 795 / 1,860 |
| VisNoShadow_25000 · none | 4.10 / 0.40 / 0.40 / 0.43 | -90% | 6.16 → 2.64 | -57% | 1.99 / 0.19 / 0.21 / 0.14 | -93% | 780 / 1,860 |
| Outdoor_10000 · eye | 5.56 / 1.36 / 1.22 / 0.71 | -87% | 6.32 → 1.51 | -76% | 2.16 / 1.24 / 0.44 / 0.40 | -82% | 1,935 / 1,980 |
| Outdoor_10000 · edge | 5.54 / 2.54 / 2.76 / 1.25 | -77% | 6.27 → 2.00 | -68% | 2.13 / 1.37 / 0.73 / 0.66 | -69% | 1,890 / 2,805 |
| Outdoor_10000 · overview | 5.54 / 2.51 / 2.66 / 1.16 | -79% | 6.28 → 1.92 | -69% | 2.14 / 1.36 / 0.69 / 0.59 | -72% | 1,785 / 2,805 |
| Outdoor_50000 · eye | 27.92 / 9.76 / 7.98 / 4.76 | -83% | 33.31 → 10.41 | -69% | 14.13 / 5.66 / 3.09 / 1.98 | -86% | 735 / 1,155 |
| Outdoor_50000 · edge | 27.60 / 18.34 / 17.88 / 7.53 | -73% | 32.71 → 12.91 | -61% | 12.54 / 7.78 / 5.16 / 4.02 | -68% | 765 / 840 |
| Outdoor_50000 · overview | 27.66 / 18.02 / 16.29 / 5.77 | -79% | 32.65 → 11.46 | -65% | 13.95 / 10.31 / 3.91 / 2.86 | -79% | 735 / 900 |
| Indoor_5000 · room | 3.07 / 0.91 / 0.98 / 0.57 | -81% | 3.49 → 0.99 | -72% | 1.04 / 0.85 / 0.68 / 0.70 | -33% | 2,625 / 1,080 |
| Indoor_5000 · corner | 3.06 / 1.17 / 1.31 / 0.68 | -78% | 3.48 → 1.09 | -69% | 1.09 / 0.91 / 0.83 / 0.83 | -24% | 2,625 / 2,805 |
| Indoor_5000 · overview | 3.08 / 1.16 / 1.29 / 0.57 | -81% | 3.50 → 0.97 | -72% | 0.77 / 0.57 / 0.42 / 0.42 | -46% | 2,430 / 2,805 |
| Indoor_25000 · room | 12.80 / 4.29 / 4.36 / 2.22 | -83% | 15.07 → 4.80 | -68% | 6.23 / 2.36 / 1.63 / 1.28 | -80% | 870 / 2,805 |
| Indoor_25000 · corner | 12.79 / 5.53 / 6.30 / 2.63 | -79% | 15.13 → 5.06 | -67% | 6.45 / 2.69 / 2.91 / 1.77 | -72% | 825 / 2,730 |
| Indoor_25000 · overview | 12.84 / 5.45 / 6.06 / 2.58 | -80% | 15.12 → 5.34 | -65% | 4.55 / 2.42 / 2.06 / 0.97 | -79% | 870 / 2,805 |
| Static · 0 | 0.45 / 0.42 / 0.43 / 0.41 | -9% | 0.50 → 0.46 | -6% | 0.21 / 0.20 / 0.20 / 0.20 | -7% | 1,140 / 1,860 |
| Static · 1 | 0.42 / 0.41 / 0.41 / 0.40 | -4% | 0.46 → 0.45 | -2% | 0.20 / 0.19 / 0.19 / 0.19 | -6% | 2,535 / 2,805 |
| Lighting · 0 | 0.57 / 0.56 / 0.59 / 0.59 | +2% | 0.62 → 0.62 | +0% | 0.35 / 0.36 / 0.35 / 0.35 | +0% | 2,805 / 2,805 |
| Lighting · 1 | 0.65 / 0.65 / 0.64 / 0.64 | -1% | 0.69 → 0.68 | -1% | 0.42 / 0.42 / 0.41 / 0.41 | -3% | 2,790 / 2,790 |
| Animated · 0 | 0.79 / 0.79 / 0.77 / 0.76 | -4% | 0.85 → 0.82 | -4% | 0.58 / 0.57 / 0.55 / 0.55 | -5% | 2,790 / 2,805 |
| ShadowLights_10000 · overview | 18.49 / 14.11 / 2.02 / 1.67 | -91% | 19.42 → 2.50 | -87% | 4.65 / 3.07 / 0.88 / 0.88 | -81% | 780 / 2,805 |
| ShadowLights_10000 · street | 18.90 / 14.27 / 2.18 / 1.60 | -92% | 19.77 → 2.39 | -88% | 5.45 / 4.30 / 0.72 / 0.72 | -87% | 585 / 2,805 |
| ShadowTowers · courtyard | 0.50 / 0.51 / 0.46 / 0.45 | -9% | 0.56 → 0.51 | -9% | 0.27 / 0.27 / 0.24 / 0.24 | -11% | 2,535 / 2,805 |
| ShadowTowers · ground | 0.51 / 0.52 / 0.49 / 0.48 | -6% | 0.56 → 0.54 | -5% | 0.30 / 0.30 / 0.27 / 0.27 | -10% | 2,805 / 2,790 |
| SharedMaterials_25000 · all | 27.41 / 3.88 / 4.27 / 2.03 | -93% | 29.30 → 4.00 | -86% | 11.66 / 4.15 / 1.79 / 1.78 | -85% | 750 / 2,805 |
| SharedMaterials_25000 · half | 27.36 / 3.13 / 3.03 / 1.55 | -94% | 29.23 → 3.37 | -88% | 11.83 / 3.78 / 1.41 / 1.21 | -90% | 660 / 2,805 |
| SharedMaterials_25000 · tenth | 27.32 / 2.38 / 2.16 / 1.51 | -94% | 29.24 → 3.33 | -89% | 11.97 / 3.49 / 1.35 / 1.35 | -89% | 675 / 2,805 |
| SharedMaterials_25000 · none | 27.38 / 2.13 / 0.99 / 0.79 | -97% | 29.32 → 2.51 | -91% | 11.78 / 3.60 / 0.28 / 0.28 | -98% | 660 / 2,805 |
| Materials_2000 · 0 | 1.23 / 0.20 / 0.19 / 0.19 | -84% | 1.38 → 0.33 | -76% | 0.16 / 0.11 / 0.05 / 0.05 | -66% | 705 / 2,805 |
| Materials_5000 · 0 | 2.47 / 0.38 / 0.17 / 0.15 | -94% | 2.82 → 0.51 | -82% | 0.31 / 0.17 / 0.06 / 0.06 | -82% | 2,535 / 2,805 |
| Geometry · 0 | 4.47 / 2.79 / 2.03 / 1.13 | -75% | 5.19 → 2.24 | -57% | 3.13 / 3.47 / 2.07 / 2.42 | -23% | 2,805 / 2,805 |
| Geometry · 1 | 4.46 / 2.44 / 1.00 / 0.64 | -86% | 5.17 → 1.42 | -72% | 3.09 / 3.13 / 1.13 / 1.32 | -57% | 2,805 / 2,805 |
| Transparent · inside | 0.42 / 0.43 / 0.42 / 0.42 | -0% | 0.49 → 0.48 | -2% | 0.23 / 0.22 / 0.22 / 0.21 | -5% | 2,805 / 2,805 |
| Transparent · edge | 0.34 / 0.36 / 0.36 / 0.36 | +6% | 0.43 → 0.42 | -1% | 0.17 / 0.16 / 0.16 / 0.16 | -3% | 2,805 / 2,790 |
| Unique_1000 · 0 | 0.75 / 0.53 / 0.61 / 0.45 | -40% | 0.84 → 0.54 | -36% | 0.21 / 0.20 / 0.20 / 0.20 | -4% | 2,805 / 2,805 |
| Play Mixed_5000 | 2.96 / 0.73 / 0.87 / 0.56 | -81% | 3.87 → 1.45 | -62% | 1.12 / 0.94 / 0.68 / 0.68 | -39% | 2,805 / 2,805 |
| Play Mixed_25000 | 13.45 / 3.53 / 3.69 / 2.48 | -82% | 20.50 → 8.95 | -56% | 9.85 / 4.21 / 3.05 / 2.69 | -73% | 990 / 1,980 |
| Play Animated | 0.47 / 0.44 / 0.41 / 0.44 | -5% | 0.81 → 0.81 | +0% | 0.55 / 0.54 / 0.54 / 0.54 | -2% | 2,235 / 2,805 |
