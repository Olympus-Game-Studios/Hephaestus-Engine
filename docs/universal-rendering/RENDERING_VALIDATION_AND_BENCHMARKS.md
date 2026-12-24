# Evidence plan and release gates

**No measurements collected.** Every number below is a proposed decision threshold or test parameter, subject to baseline review. No hardware inventory, benchmark result, build, Play session or packaged run is implied.

## Reproducible matrix

|Lane|Suggested hardware class|Primary question|
|---|---|---|
|Integrated|Intel Xe integrated and AMD integrated with shared memory|Canvas, bounded forward, shared-memory pressure and power|
|Entry discrete|Low-VRAM discrete adapter|Texture residency, startup and fallback|
|Legacy|Non-query device such as GTX 1060 or equivalent with RT explicitly unavailable in the test configuration|Safe raster startup, missing extensions and bake-only operation|
|Mid RT|GeForce RTX 3060 class and Radeon RX 6700 class|AS construction, hybrid versus raster and reduced resolution|
|Intel RT|Arc A-series or newer|Driver, subgroup, shader compile and reconstruction correctness|
|High AMD|RX 7900 class or newer|Bandwidth, divergence and heavy dynamic geometry|
|High NVIDIA|RTX 4080 class or newer|Reference throughput and equal-time reconstruction comparisons|

Record actual feature queries rather than infer from names. Test Windows Qt native surface, GLFW Development and Release independently. Include supported non-Windows hosts where available. Never extrapolate Windows portability to them.

|Workload|Availability and capture plan|
|---|---|
|Lightweight and packaging|engine/Tests/Fixtures/PackagePortabilityProject/assets/scenes/Portability.hpscene plus empty scene and generated sprite stress fixture. Check startup, UI and missing assets.|
|Material and environment|assets/scenes/MultiMaterialRuntimeTest.hpscene and EnvironmentReflectionTest.hpscene. Hold camera fixed, rotate light and environment, inspect slot and reflection consistency.|
|FPS Shooter and Elite Force Remaster|Plugins/HephaestusFPS/Content/Maps/FPSVerification.hpscene is a tracked proxy. Full named project checkouts were not established. Obtain versioned project captures before claiming representative performance. Run identical door, camera turn, weapon and smoke sequences.|
|Character animation|Use SkinnedMeshTests and CharacterEditorTests as correctness seeds. Build a crowd clip with shared meshes and distinct poses. Sweep count and teleports.|
|Large interior and reflective science fiction|Proposed fixtures with dark doorway, emissive cues, thin railings, glass, mirrors and moving lights. Sweep geometry, lights, transparent layers and streaming pressure independently.|
|Cinematic|Proposed locked shot with cut, focus change, moving character, camera arc and fixed shutter. Compare raw linear stills, playback stability and resumed output.|

## Protocol

Pin commit, build flags, scene hash, profile and effective fallback, OS, driver, adapter, clocks/power, display and internal resolution, present mode, seed and camera tick. Start at 1080p and one lower scale, add 4K where relevant. Separate cold process/empty cache, warm process, first scene, streaming traversal and steady state. Alternate baseline and candidate order. Proposed minimum five paired runs, 300 warmup frames and 2,000 measured frames each. Repeat on thermal drift or confidence intervals spanning the decision threshold. Keep raw traces and failed frames. Do not average FPS across hardware.

Capture CPU simulation, extraction, submission, wait and UI latency, GPU timestamps per pass and critical path, median/p95/p99 time, stalls over twice budget, requested versus resident GPU bytes, VMA allocation peaks, system working set, attachment traffic estimates versus hardware counters, draw and descriptor counts, AS build/update time, shader variants, cold compile and PSO stalls, load time, startup, streaming misses and package bytes. Poll timestamp results after completion. Record timestamp support and period. Separate validation-enabled correctness runs from performance runs.

## Gameplay pipeline creation and frame pacing (A5.1)

The [performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md) adds standing checks to every validation run from A5.1 on:

- `pipelinesDrawTimeTotal` is 0 (no graph pipeline set built at draw time); `pipelinesLateTotal` is reported, and in packaged runs is 0 before any spawn or edit.
- Startup and scene load report the `renderPrepare` stage and the `Prepared N material pipeline sets` line beside first-frame CPU (`[RenderStats] first frames`), with the application pipeline cache warm and disabled (`HEPHAESTUS_PIPELINE_CACHE=0`), and A5.1's behaviour against preparation off (`HEPHAESTUS_PIPELINE_PREPARE=0`). A cold driver shader cache is stated as untested unless measured with approval.
- Steady-state results give p99 and maximum with the frame numbers of spikes (`renderer.profile` `spikes`), and scene-switch sequences (a heavy scene, then a light one) are measured as well as each scene alone.

## Proposed gates referenced by roadmap

- **G0 — Evidence.** Repeat captures and logs identify all inputs. Flag unstable baselines above 3% median run spread for investigation before accepting a regression claim.
- **G1 — Preservation.** Same adapter and scene, no validation errors, lost picks, missing HUI, stale handles or new steady-state waits. Proposed upper bounds of 3% median and 5% p99 CPU and GPU regression, 5% peak memory growth. Investigate differences beyond measured noise. Require matched deterministic output within one display code per channel except documented nondeterminism with reviewed masks.
- **G2 — Savings.** At matched extent and scene, target at least 20% lower renderer-owned peak GPU memory or measured attachment bandwidth and 10% lower GPU p95 on two constrained lanes, with no CPU p99 regression beyond G1. Require absent allocations to explain savings. Canvas-only must initialize zero 3D services.
- **G3 — Intent.** Lock exposure and compare named regions. Proposed median neutral-patch luminance within 0.5 stop, key target/background contrast at least 80% of approved baseline with polarity preserved, no missing silhouette, navigation cue or interactive highlight. Require artist review for glass, emissives and shadow placement. Check dark and bright transitions in motion.
- **G4 — Transport.** For independent seeds test analytic radiance against confidence intervals and agreed numerical tolerance. Track error against high-sample references, nonfinite pixels, temporal residual after subtracting true motion, disocclusion recovery and bias. Require zero nonfinite values. Gate a filter on lower equal-time error and flicker without visible persistent trails. Set scene-specific time limits after baseline. Evaluate real-time against project GPU budget at p95 and full frame at p99.
- **G5 — Distribution and lifecycle.** Identical normalized clean/incremental manifests, zero forbidden products and unresolved required references. Stress 100 resize, minimize, switch, recovery and close cycles with no unbounded retained memory. Verify missing plugin, disabled RT, missing bake, invalid cache, aborted cook and rollback.
- **G6 — Tooling.** Record variant count, compiler wall time, startup and editor interaction p95. Provisional ceiling 10% growth at unchanged target coverage. Require bounded cancellation and no synchronous compile during steady gameplay.

Run relevant CTest targets listed in the [audit](CURRENT_RENDERING_AUDIT.md), add resolver/graph/ABI fixtures and inspect validation-layer output. Then separately run Qt editing, Editor Play/stop, packaged Development with automation and packaged Release from a relocated folder. Run capture comparisons with and without overlays. Record skipped matrix cells and reasons. A passing CPU test never certifies a GPU or packaged path.
