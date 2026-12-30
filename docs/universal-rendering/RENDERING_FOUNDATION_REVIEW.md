# Rendering foundation review (R0 → I1)

Recorded 2026-12-21, after I1 and before A4. The working tree is `ea15a53` plus the uncommitted A1–I1 work; no engine code changed during this review. This review consolidates milestones A1, A2, A3, S1, S2, S3, S4 and I1, establishes I1 as the performance and visual baseline for later rendering work, and judges readiness for A4.

Companion documents:
- [RENDERING_CUMULATIVE_BENCHMARKS.md](RENDERING_CUMULATIVE_BENCHMARKS.md): every number, with conditions.
- [UNIVERSAL_MATERIAL_READINESS_REVIEW.md](UNIVERSAL_MATERIAL_READINESS_REVIEW.md): the A4 question in detail.

## Summary

- **Performance.** On the same scenes and machine, the current editor needs 72–94% less renderer CPU than the earliest instrumented editor (S1, which renders like R0) from 5,000 objects up, and 56–88% less total frame time. At 50,000 objects with everything visible the frame interval went from 32.8 to 13.8 ms. In the packaged Release runtime, frame time fell 40–96% against A2 (R0's renderer). Small scenes are unchanged within ±5%.
- **Remaining costs at 50k objects.** The largest is now render-scene synchronization: 4.5–6.4 ms per frame, spent polling 50,000 unchanged entities. It sits outside the "CPU frame" figure every earlier report quoted. Shadow-caster collection is next, at 3.3 ms.
- **Stability.** Debug and Release build; all automated tests pass. Editor and packaged runs under Vulkan validation produce 0 messages, and the probe GI settle validation is complete. Details are in [Visual and runtime validation](#visual-and-runtime-validation).
- **Regressions found by this review.** Two, both I1, both small against I1's gains:
  - Bench_Geometry GPU is 0.19–0.35 ms slower than S4 (draw order, already known).
  - Render-scene sync is 8–25% slower at 25k–50k objects. This one was not caught in I1.
- **A4.** Ready to start. Two prerequisites, a single material asset reader and a material identity that is not a component pointer, must be A4's first steps. No scalability item blocks A4.

## Current architecture

~~~mermaid
flowchart LR
  ECS[Scene / EnTT registry] -->|Synchronize once per frame, polling| RS[RenderScene<br/>records, stable ids, bounds]
  RS --> IDX[Spatial index<br/>static BVH + moving list]
  IDX --> MV[Camera view set]
  IDX --> SV[Shadow view sets<br/>cascades, spot, point faces]
  RS --> MC[RenderMaterialCache<br/>per-record resolved materials]
  MC --> REG[RenderMaterialRegistry<br/>dedup ids, change log]
  MV & SV & MC --> BAT[DrawBatcher<br/>instance rows, streams, DrawMaterialOrder]
  REG -->|changed entries only| GPU1[Material UBO per image]
  BAT -->|rows + stream| GPU2[Instance SSBO per image]
  BAT --> REC[EngineFrameRenderer<br/>fixed pass order, recording]
  RS --> RT[Probe GI / RT instances<br/>never camera-culled]
~~~

| Milestone | What it established | Where | Design document | Status of its scope |
|---|---|---|---|---|
| A1 | Profiling: CPU phases, GPU timestamps per pass, counters, percentiles, device report, `renderer.profile` / `renderer.get_stats` | `Gfx/RenderProfiling`, `Gfx/RendererDiagnostics` | [baseline](RENDERING_BASELINE_R0.md) | Done |
| A2 | Linear scene loading, persistent pipeline cache, ID pass on demand, uncapped present for benchmarks, ownership map | `Scene/Json.cpp`, `VulkanDevice`, `EngineFrameRenderer` | [ownership](RENDERER_OWNERSHIP_A2.md) | Done; most ownership moves deliberately deferred (see below) |
| A3 | Shared render scene: renderer-independent records with generational ids; every renderer consumer reads it; verify mode | `Render/RenderScene` | [design](SHARED_RENDER_SCENE_ARCHITECTURE.md) | A done; B's dirty ranges replaced by polling |
| S1 | Flat in-place JSON parse, linear activation and Play transitions, lifecycle traces | `Scene/`, `Core/` | [design](SCENE_LIFECYCLE_ARCHITECTURE.md) | Done; L1–L7 follow-ups open |
| S2 | Per-view frustum culling over a static BVH and a moving list; conservative skinned bounds | `Render/RenderVisibility` | [design](RENDER_VISIBILITY_ARCHITECTURE.md) | Done for the camera; shadows were S4 |
| S3 | Automatic CPU instancing, persistent instance rows, growable deduplicated material table | `Render/RenderBatching`, renderer | [design](RENDER_INSTANCING_ARCHITECTURE.md) | A done; B (indirect submission) not started |
| S4 | Per-shadow-view caster culling with receiver-aware cascades | `Render/RenderVisibility`, renderer | [design](SHADOW_VISIBILITY_ARCHITECTURE.md) | A done; B (static shadow caching) not started |
| I1 | Persistent material registry and per-record material cache; incremental material upload; first-use draw order | `Render/RenderMaterialRegistry`, `Render/RenderBatching` | [design](PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md) | A and B done |

`engine/Render/` holds the renderer-independent part: render scene, visibility, batching, material registry, about 2,800 lines, all GPU-free and unit tested. `EngineFrameRenderer.cpp` is still one 8,672-line file that owns every pass, pipeline, GPU resource and the material asset cache.

### Do the architecture documents match the code?

Each design document was checked against the current source.

| Document | Finding | Action |
|---|---|---|
| RENDER_INSTANCING_ARCHITECTURE.md | "Known limits" still said material data is rebuilt every frame (true until I1) | Fixed: marked done in I1 |
| RENDER_VISIBILITY_ARCHITECTURE.md | "Known limits" still described the 1,024-slot material limit (removed in S3) and "one view consumes visibility" (shadow views query since S4) | Fixed |
| SHARED_RENDER_SCENE_ARCHITECTURE.md | Accurate: polling sync, single-threaded, lights rebuilt each sync | None |
| SCENE_LIFECYCLE_ARCHITECTURE.md | Accurate: append-only mesh library, serial unique-asset loads, whole-scene undo snapshots | None |
| SHADOW_VISIBILITY_ARCHITECTURE.md | Accurate, including the I1 note and the SF1/SF2 limits | None |
| PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md | Accurate. The cache's `MaterialComponent*` key is described; its consequence for A4 is now in the readiness review. | None |
| RENDERER_OWNERSHIP_A2.md | A historical snapshot. Its "Render scene data: None" row was resolved by A3, and the 1,024-slot note by S3. Its other rows (device, presentation, allocation, pass execution, post, editor rendering, RT ownership) are still current. | None; read it as of A2 |
| All reports S2–I1 | They call `cpuFrameMs` (the `RenderFrame` call) "CPU frame time". The host's render-scene sync and editor work are outside it, and at 50k that leaves out 5–6 ms. | Clarified in the cumulative benchmarks. From now on both are reported. |

### Partially implemented decisions, temporary layers and open dependencies

| Item | State | Consequence |
|---|---|---|
| **Incremental render-scene sync** (roadmap R2 B, decision 02) | `RenderScene::Synchronize` polls every entity every frame. The dirty-range design was replaced by polling in A3 and never revisited. | 4.5–6.4 ms per frame at 50k unchanged objects; the largest remaining CPU cost at scale. |
| **Comparison switches** | `renderer.set_visibility` / `HEPHAESTUS_VISIBILITY`, `set_instancing` / `HEPHAESTUS_INSTANCING`, `set_shadow_culling` / `HEPHAESTUS_SHADOW_CULLING`, `set_material_cache` / `HEPHAESTUS_MATERIAL_CACHE`, `HEPHAESTUS_RENDER_SCENE_VERIFY`. Each keeps the pre-milestone path alive for parity checks. | Five legacy paths stay compiled and must stay correct. They are what made every milestone's on/off parity provable. Keep them until A4's harness replaces their role, then retire the oldest (visibility, instancing) first. |
| Two `.hematerial` readers | Editor `MaterialAssetSerializer` (graph plus PBR) and the renderer's own parse in `loadMaterialFromPath` (PBR only) | A4 prerequisite P1 |
| Material identity is `MaterialComponent*` | Record cache, shared-material map, compiled-program map | A4 prerequisite P2 |
| Particle cap | 768 particle draws per frame (`shortcut:` at `EngineFrameRenderer.cpp:5120`), left from the old 1,024-slot table | Roadmap I3 |
| Legacy shadow uniform | The first cascade is still written to `dirLightViewProj` for vertex-shader compatibility (`EngineFrameRenderer.cpp:3651`) | Harmless; remove with the next shadow-shader change |
| Several shadowed suns | The shadow pass uses the first shadowed directional light, the lighting uniforms the last one | SF2 (pre-existing) |
| Renderer façade and pass extraction (R4/R5) | Not started. One monolithic renderer, fixed pass order, Standard-only. | Needed before a second renderer family. Not needed for A4. |
| Device features | First enumerated adapter. `VK_EXT_memory_budget`, descriptor indexing (bindless), `multiDrawIndirect` and `drawIndirectFirstInstance` are supported but not enabled. | VMA budgets are estimates; bindless is an A4 design decision; indirect submission (S3 B) needs the features. |
| Threading | Records are read-only during the frame but are not published as an immutable snapshot to other threads | Blocks parallel preparation, not correctness |

## Cumulative performance

The full tables, conditions and caveats are in [RENDERING_CUMULATIVE_BENCHMARKS.md](RENDERING_CUMULATIVE_BENCHMARKS.md). In brief, the editor (S1 → I1, all runs):

| | RenderFrame CPU | Frame interval | GPU |
|---|---|---|---|
| Small scenes (Empty, Vis_400, Static, Lighting, Animated) | ±5% | ±6% | ±5% |
| Repeated geometry (Geometry, Vis_10000 all) | −75% / −82% | −57% / −72% | −23% / −53% |
| Unique geometry (Unique_1000) | −40% | −36% | −4% |
| Large indoor (Indoor_25000) | −79 to −83% | −65 to −68% | −72 to −80%* |
| Large outdoor (Outdoor_50000) | −73 to −83% | −61 to −69% | −68 to −86%* |
| Shadow-heavy (ShadowLights_10000) | −91 to −92% | −87 to −88% | −81 to −87%* |
| Mixed gameplay in Play (Mixed_5000 / 25000) | −81% / −82% | −62% / −56% | −39% / −73%* |
| 50,000 entities (Vis_50000, all → none visible) | −72 to −91% | −58 to −76% | −62 to −90%* |

\* S1 ran at a reduced GPU clock on these views, so part of the GPU change is clock. Draw and triangle counts carry the workload comparison; for example, Vis_50000 went from 250,009 draws and 129.5 M triangles to 111 draws and 51.8 M triangles.

**Attribution.** Performance changes, clock effects, workload changes and correctness fixes are kept separate:

- **Performance:** S2 culling, S3 instancing, S4 shadow culling, I1 material caching, S1 loading. Each is measured with its own on/off switch in its milestone report.
- **Clock:** S1's GPU downclocks when CPU-bound. That inflates its GPU times on large views; clock-controlled comparisons are given wherever both builds reached full clock.
- **Workload:** S4 removes shadow casters that cannot affect the image, which cuts triangles with identical output. That is a real saving, not a different scene.
- **Correctness:** S1 and A2 draw grey past 1,024 materials per frame (SharedMaterials, Materials_2000/5000, Vis_25000, ShadowLights_10000), so their images there are wrong. The workload measured is the same draw count.

## Visual and runtime validation

All runs used the RTX 4090 with driver 621.47; no driver or clock settings were changed. Evidence is under `build/rendering-baseline/review/`.

**Builds and tests (run in this review, same working tree)**

| Check | Result |
|---|---|
| Release build | Exit 0 |
| `ctest` Release | 86 / 86 passed |
| Debug build | Exit 0 |
| `ctest` Debug | 86 / 86 passed |

The log is in `build_test.log`.

**Probe GI settle (run in this review; this completes the validation left open in I1)**

Static_GI and Lighting_GI were each captured from 2 views after a 10 s settle. A channel difference of 1 or 2 levels is the expected settle noise between sessions.

| Pair | Max channel difference | Pixels differing by more than 2 |
|---|---|---|
| I1 vs I1 (two sessions) | 1 | 0% |
| I1 vs I1 with the material cache off | 3 | 0% |
| I1 vs S4 | 2 | 0% |
| I1 vs S1 | 3 | 0.0005% |
| S4 vs S1, for reference | 4 | 0.0013% |

GI converges to the same image as before the milestones. The I1 session ran with Vulkan validation and logged 0 messages.

**R0 vs I1 captures, benchmark project (run in this review)**

There are 21 camera views. R0 has no Geometry capture, because `scene.open` on Bench_Geometry times out on R0's quadratic loader.

- 17 views are pixel-identical.
- **Lighting**, both views: 12 of 246 pixels differ, by at most 1 level. The step-by-step checks localize this to S3 → S4.
- **ShadowTowers courtyard:** 8 pixels at the left edge (x 0–2) differ, by at most 5 levels. This is localized to S1 → S3 and is shadow-filter sampling at the screen border.
- **Materials_2000:** different, as expected. R0 renders grey for every material past 1,024 (12,028 grey samples against 727 in I1). This is the R0 rendering error described above, not a regression.

Step-by-step checks:

| Pair | Result |
|---|---|
| R0 vs R0, two sessions | 4 / 4 identical |
| R0 vs S1 | 4 / 4 identical |
| S4 vs I1 | 4 / 4 identical |
| I1 vs I1 in a second session with Vulkan validation | 23 / 23 identical, Geometry included |

The validation session logged 0 messages, with no FATAL or verify-mode messages.

**Real project (run in this review)**

The project's scenes were FPSVerification, EnvironmentReflectionTest, MultiMaterialRuntimeTest, Bench_Static and Bench_Animated (6 captures).

| Pair | Result |
|---|---|
| R0 vs I1 | 6 / 6 identical |
| S1 vs I1 | 6 / 6 identical |
| I1 vs I1 with the material cache off | 6 / 6 identical |

The I1 run under Vulkan validation logged 0 messages. R0's editor logged a FATAL access violation (SEH 0xc0000005) at shutdown. This is R0's own shutdown crash, already recorded in A3. No I1 session logged a FATAL.

**Process exits.** Every I1, GI and real-project editor session exited with code 0. So did all 111 packaged Release runs (A2, S4 and I1: 99 standard runs plus 12 longer reruns), and all 66 Development runs recorded in `pkg_dev.log`. Some editor sessions were first recorded as killed at close. The cause was a modal "Recover Unsaved Work" dialog, triggered by stale recovery data left in the benchmark project by an earlier unclean session; it is not a rendering problem. With that data moved aside, the retest exited with code 0.

**Lifecycle (run in this review).** S1 and I1 were each run twice, cycling scenes and Play mode. At 25k–50k objects, scene open, Play start and Play stop are within ±10% of S1. I1's peak private memory is 60–95 MiB lower on mixed and unique scenes. Registry ids stop growing after the first cycle.

**Cited from I1 validation, run earlier on 2026-12-21 against the same binaries and not repeated here**

| Check | Result |
|---|---|
| Picking and selection outlines, including instanced objects | 12 / 12 |
| Material edits, hot reload and Material Graph previews | 7 / 7 |
| Debug editor: captures | 21 / 21 identical |
| Debug editor: repeated Play | 30 Play cycles |
| Packaged Development and Release under Vulkan validation, 11 scenes with the cache off and on | 44 / 44, 0 messages |
| Directional, point and spot shadows, plus ray-tracing parity, with the cache off vs on | 96 / 96 identical |

Animated characters (Bench_Animated, YBot) are covered by the captures and runtime runs above.

**Not performed**

- **Another GPU vendor.** None is available: this machine has one RTX 4090, and its CPU (a KF model) has no integrated graphics.
- **R0 Geometry capture**, for the loader reason above.
- **A2 Development data for Geometry, Mixed_5000, Outdoor_10000, ShadowLights_10000 and Vis_25000.** That runtime is a Debug build and never reached a 60-frame window in 45 s.
- **Long soak runs** beyond the 30-cycle Play and 5-cycle scene tests.

## Memory and scalability

- **CPU frame cost scales linearly with object count** in I1, as in S1 but with much smaller constants. Vis everything visible, 5k → 50k: frame interval 0.85 → 13.81 ms in I1 against 3.11 → 32.82 ms in S1. When nothing is visible, I1's cost is mostly sync: 8.1 ms at 50k, of which 5.4 ms is sync.
- **GPU memory** rose from 257.5 MiB (S1, every scene) to 270.9–324.4 MiB (I1): instance rows and streams (11.8 MiB at Vis_50000, 27.3 MiB at Outdoor_50000) plus allocator blocks kept after the largest scene. Render targets (202 MiB at 2907×1347) still dominate.
- **Render-scene records** take about 0.95 KiB per object (46.1 MiB at 50k). The I1 material cache adds 3.8 MiB at 50k and the registry 0.03 MiB.
- **No unbounded growth in steady state.** Over the I1 lifecycle run (5 scene cycles, 30 Play cycles) registry ids stopped growing after the first cycle. The mesh library is append-only (L2), so a session that visits many distinct assets keeps them all.
- Scene loading and Play transitions stay linear; see [the lifecycle section of the benchmarks](RENDERING_CUMULATIVE_BENCHMARKS.md#scene-loading-play-mode-and-pipelines).

## Remaining technical debt

Ordered by measured impact. "Blocks A4" means A4 cannot be designed or validated correctly without it.

| Priority | Item | Measured impact | Blocks A4? | Recommendation |
|---|---|---|---|---|
| 1 | **Incremental render-scene sync** (R2 B; new roadmap item I5) | 4.5–6.4 ms per frame at 50k unchanged objects (35–45% of the frame interval); 2.0–3.0 ms at 25k. I1 added 8–25% to it, cause unconfirmed. | No | Do next among the independent items. Dirty tracking from component writes, or at least skipping transform evaluation for unchanged static records; investigate the I1 increase first. |
| 2 | **I4: cached shadow-caster items** | Shadow collection 3.3 ms of 7.3 ms preparation at Vis_50000 all | No | Pair with I4 B. Build caster items from the record cache and `contentSync`; filter per frame by the S4 view sets. |
| 2 | **I4 B: front-to-back opaque order** | Bench_Geometry GPU +0.19–0.35 ms against S4 (deterministic overdraw from first-use order) | No | Order by record bounds within pipeline and material; also removes the order's dependence on allocation history. |
| 2 | **Cross-vendor GPU validation** | Unknown. Only one GPU, NVIDIA RTX 4090 with driver 621.47, is available on this machine (the CPU is a KF model with no integrated graphics). | Not for starting A4; **yes for completing it** | A4 changes shader interfaces and layouts, where vendor differences appear. Validate A4 on AMD and Intel before it ships. |
| 3 | **SF1: tall shadow casters** | Correctness: casters beyond `radius + max(radius, 10 m)` toward the light do not cast (pre-existing, with or without S4) | No | Small and independent. Depth clamp or extended cascade range, behind a switch. |
| 3 | **L1: mesh handle generations** | Latent: a recycled dynamic-mesh slot can match a stale `size_t` handle. No failure observed. | No | Before any residency or streaming work (L2). |
| 4 | **Static shadow caching (S4 B)** | Directional shadow GPU at 50k is 2.6–3.3 ms. All shadows are redrawn every frame. | No | After I4. Needs a static/dynamic caster split, which the render scene's moving list already provides. |
| 4 | **SF2: several shadowed suns** | Correctness, only for scenes with more than one shadowed directional light (none in the tested projects) | No | Until fixed, limit to one shadowed sun and report it. |
| 5 | **L2: mesh residency** | Memory only: meshes stay resident until shutdown | No | Needs L1. Schedule when a real project's session memory demands it. |

Not debt, but a measurement caveat for every later milestone: the GPU downclocks on CPU-bound frames (S1 at 585–1,000 MHz, I1 at 50k at 900–1,155 MHz). Always log clocks and report clock-controlled results beside all runs, as this review does.

## A4 implementation prerequisites

From [the readiness review](UNIVERSAL_MATERIAL_READINESS_REVIEW.md):

1. **P1, a single renderer-independent material asset model and reader** in the runtime library. The editor, every renderer and packaging use it. It replaces the renderer's private `.hematerial` parse.
2. **P2, a material identity that is not a `MaterialComponent*`.** `RenderMaterialCache::Slot` is split into a shared half (material handle and revision) and a per-renderer half (registry entry and program).

These are A4's first steps, not separate milestones. A4's design should also settle:
- where graph lowering lives (out of `engine/UI/MaterialEditor`);
- shader reflection before a second GPU layout exists;
- hot reload through frame retirement instead of `vkDeviceWaitIdle`;
- the texture binding model (bindless or slots).

The registry itself needs no change: one instance per GPU layout, with Standard and Spectra sharing meaning, identity and resolution but not entry layouts.

## Recommended roadmap adjustments

1. **A4 next**, starting with P1 and P2. Every A4 step that does not intend to change shading must be pixel-identical to the I1 captures, with 0 material upload bytes on unchanged frames.
2. **Add I5: incremental render-scene sync** (R2 B). It is the largest remaining CPU cost at scale and is independent of A4. It can run in parallel with A4 or straight after P1/P2.
3. **Merge I4 and I4 B into one milestone.** Both are about the shadow and opaque lists; one parity harness covers both.
4. **Schedule SF1 as a small standalone fix.** It is a correctness issue and does not depend on caching.
5. **Make cross-vendor validation an exit gate for A4** rather than a separate milestone. It needs hardware this machine does not have.
6. **Report frame interval beside RenderFrame CPU** in every benchmark from now on, and keep logging GPU clocks.
7. **Defer S3 B (indirect submission) and GPU-driven culling.** At 50k objects recording costs 0.24 ms; the CPU cost is in preparation and sync, which indirect submission does not reduce.
8. **Keep L1–L3 behind real need**, with L1 before any streaming work.
9. **The I1 baseline is the reference.** The editor runs in `build/rendering-baseline/review/editor/i1-r*` and the captures listed under validation are what later milestones compare against. Keep `build/rendering-baseline/i1-editor` and the `package-*-i1` packages unchanged until A4 is accepted.
