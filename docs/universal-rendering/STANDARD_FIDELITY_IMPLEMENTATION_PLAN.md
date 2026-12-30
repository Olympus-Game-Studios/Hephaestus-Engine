# Standard Fidelity modernization: A5 implementation plan

Status: A5.1 and A5.2 approved. A5.3 approved ([design](RENDERER_INTERFACE_ARCHITECTURE.md), [report](RENDERING_A5_3_REPORT.md)). Multi-Renderer 1.0 (A6 and A7) implemented 2026-12-25, awaiting review ([architecture](MULTI_RENDERER_ARCHITECTURE.md), [report](MULTI_RENDERER_1_0_REPORT.md)). **Revised 2026-12-25 (A5.2 brief):** after A5.2, A5 does only the renderer-architecture work Multi-Renderer 1.0 needs (A5.3), then A6 and A7 run as one initiative; the other A5 optimizations become independent milestones (see [revised order](#revised-order-after-a52)). Baseline: A4.8 (commit 3151844), the approved material architecture. Every milestone follows the [performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md): it names the rule it serves, measures against the previous milestone with interleaved runs, and keeps captures identical unless a correctness fix changes them on purpose.

A5 makes the existing Standard renderer (Standard Fidelity) faster, more consistent and more correct. It does not add Standard Performance, Spectra, Canvas, renderer switching, a shader-language migration, a new backend or GPU-driven rendering, and it does not change the material architecture (A4).

## Milestones

| Milestone | Scope | Roadmap items | Depends on | Charter rule | Exit evidence |
|---|---|---|---|---|---|
| **A5.1 Pipeline preparation and frame pacing** (approved) | Pipeline audit; graph pipelines prepared at scene load, scene open and before the frame that first needs them, in parallel; defined late-requirement behaviour; preparation and pipeline-cache instrumentation; material file recheck spikes removed | new | A4.8 | no avoidable synchronous work or shader compilation during gameplay; frame-time consistency | 0 draw-time pipeline builds in validation; first-use stall gone; startup and scene-load cost measured ([report](RENDERING_A5_1_REPORT.md)) |
| **A5.2 Incremental render-scene sync** (approved) | Explain the 8–25% sync increase between S4 and I1; skip records whose source components did not change (dirty tracking from component writes, or no transform evaluation for unchanged static records); keep full polling behind a switch and `HEPHAESTUS_RENDER_SCENE_VERIFY` | I5 A (B, the immutable snapshot, only if A needs it) | none (independent of A5.1) | eliminate unnecessary work automatically | Vis_50000 sync with nothing changing below the 4.5–6.4 ms baseline; verify mode clean across edits, Play and scene switches; captures identical |
| **A5.3 Renderer architecture for Multi-Renderer 1.0 (minimum)** (approved) | See [revised order](#revised-order-after-a52) | R4 subset | A5.2 | explicit, replaceable renderers | Standard Fidelity behind the renderer interface in every host; captures identical; no frame-time regression |
| *Deferred: cached draw items and opaque order (was A5.3)* | Per-record cached shadow caster items (record cache and `contentSync`, filtered per frame by the S4 view sets); occlusion-aware front-to-back opaque order within pipeline and material | I4 A and B (one parity harness) | A5.2 preferred (shares change tracking), I1 | eliminate unnecessary work; GPU overdraw | Vis_50000 shadow collection below 3.3 ms; Bench_Geometry GPU at or below S4; captures identical |
| *Deferred: render-pass extraction, contained (was A5.4)* | Extract Standard's existing passes behind explicit pass descriptions one at a time (shadow, main opaque, translucent, post, overlays) with declared inputs and outputs; validate barriers; no aliasing, no queue split, no graph compiler | R5 A subset | A5.1 (pipelines keyed by pass), A5.3 (draw items per pass) | explicit, measurable passes | Each pass switchable back to legacy recording; captures identical; per-pass GPU timings unchanged or better; keeps graph pipelines across swapchain recreation where render passes stay compatible |
| *Deferred: GPU resource lifecycle and residency (was A5.5)* | Generational mesh handles; reference-counted mesh residency per scene with deferred release; batched static uploads; texture residency accounting; renderer-owned runtime mesh handles | L1, L2, L5, then L3 | none for L1/L5; L2 needs L1; L3 needs L1/L2 | pay only for what a project uses | Library size returns to baseline after Unique_1000 and back; upload time per mesh at 1,000 unique meshes below 0.5 ms; VVL clean |
| *Deferred: Standard correctness (was A5.6)* | Tall shadow casters (cascade depth range); several shadowed directional lights; skinned graph shaders; mesh attribute validation for graph inputs (UV1, vertex colour, tangents) | SF1, SF2, A4 limitations | A5.4 helps SF2 (per-light passes) but is not required | preserve artistic intent; explicit diagnostics | ShadowTowers raised past the range matches an unbounded reference; two suns match references; skinned graph material drawn with its graph; missing attributes reported |
| *Deferred: performance diagnostics and workflows (was A5.7)* | Editor performance panel built on the A5.1 counters (spikes, late pipelines, material loads, uploads); file change notifications instead of polling material files; project validation for performance hazards (unbounded transparency, unique materials that could share a program); documented optimization workflow | new; L7 if undo cost shows up in measurements | A5.1 instrumentation | optimization is continuous and accessible | Panel and MCP report the same numbers as the logs; editor recheck cost 0 with notifications |
| *Deferred: load-time and lifecycle follow-ups (was A5.8)* | Parallel material loading during preparation; parallel unique asset import; spread first-Play physics body creation | L4, L6, A5.1 follow-up | A5.1 | no avoidable synchronous work | Graph package preparation below the A5.1 material-load share; Unique_1000 registration time reduced |
| **A5 final validation** (at the production checkpoint) | Full battery against A4.8 and A5.1; AMD and Intel validation (A4 release gate) | cross-vendor gate | all | continuous regression testing | All gates in [validation and benchmarks](RENDERING_VALIDATION_AND_BENCHMARKS.md) on at least two vendors |

## Prerequisites, independent work and later work

Numbers A5.4–A5.8 below and in the next table name the deferred milestones by their old numbers (the "was" labels above).

- **Prerequisites.** A5.1 for A5.4 (pass-keyed pipeline sets) and A5.7 (the counters the panel shows). L1 before L2 before L3. I4 shares change tracking with I5, so A5.2 before A5.3 avoids building it twice.
- **Independent.** A5.2 (I5) needs nothing from A5.1 and is the largest measured CPU cost at scale. L1 and L5 are independent of everything. SF1 is independent of the pass work.
- **Later (not A5).** S3 B indirect submission and GPU-driven culling; I2 skinned instancing across palettes; I3 the particle draw cap; S4 B cached static shadow maps; R3 typed lowering beyond A4; R4 renderer factory and switching; R6 Standard Performance; R8–R12 ray tracing services, Spectra and baking; R13 Canvas. These follow the [roadmap](RENDERING_IMPLEMENTATION_ROADMAP.md) gates.

## A4 limitations tracked in A5

| Limitation (A4 report) | Where it lands |
|---|---|
| AMD and Intel validation (A4 release gate) | Production checkpoint; earlier if hardware is available |
| Skinned meshes draw graph materials with the standard surface (logged once per material); no skinned graph permutation | A5.6 |
| Mesh compatibility stays Unverified until mesh cooking records attribute presence | A5.6 (with mesh cooking in A5.5) |
| Custom shader overrides are editor-only, never packaged, and have no automated test | A5.6: add an automated test; packaging them stays out of scope unless decided |
| Incremental packaging is slower than clean for large projects (`CopyOne` compares every file byte for byte with the previous package) | A5.7 workflow item: size plus timestamp, or a hash cache |
| Intermittent editor session not exiting within 60 s (seen once in A4.7) | A5.2 found one cause: the modal Recover Unsaved Work dialog, shown after earlier sessions were killed, blocks the close. `i1_validation_run.ps1` should discard it at start, as the fx scripts do (validation scripts are not in the repository). Exit codes stay recorded in every validation |
| Undo after duplicate leaves the copy (A4.5–A4.8) | A5.7 (with L7 if undo is reworked) |
| Debug editor `asset.trash` automation times out (A4.6–A4.8), so the script kills the session | A5.7 workflow item |

## Revised order after A5.2

The A5.2 brief asks for a stable production checkpoint as early as reasonable. Optimizations that block nothing no longer gate it.

1. **A5.2 incremental render-scene sync** (approved).
2. **A5.3 renderer architecture for Multi-Renderer 1.0, minimum scope.** (approved; [design](RENDERER_INTERFACE_ARCHITECTURE.md), [report](RENDERING_A5_3_REPORT.md)). The A5.3 brief narrowed the shared-services item: only the mesh library moved out of Standard (as `GpuMeshLibrary`); texture and material registries, `MaterialStore`, the pipeline cache, visibility, instancing and shadow-caster queries stay inside Standard until Standard Performance shows which of them it actually shares. Planned scope was: only what a second Standard renderer needs to exist beside the first:
   - **Renderer interface and identity.** One interface that hosts (editor viewport, game runtime, material and asset previews, probe baking) use to create, size, draw and destroy a renderer that consumes `RenderScene`. Its identity, capability contract (the A4.6 descriptor) and settings come from a registration record. Standard Fidelity is its first and only implementation, and hosts stop constructing `EngineFrameRenderer` directly.
   - **Shared services out of Standard.** Mesh library and bounds source, texture and material registries, `MaterialStore`, pipeline cache and preparation, visibility, instancing and batching, and the shadow-caster queries move behind renderer-independent owners. A second Standard renderer then reuses them instead of copying them.
   - **Per-instance resource ownership.** Nothing renderer-specific is reachable through globals or editor singletons, so a renderer chosen at startup owns everything it creates and releases it cleanly.
   - **Parity.** Captures identical, no frame-time regression, VVL clean, clean shutdown.
   - **Not in A5.3:** Standard Performance, registration of more than one renderer, project or startup selection, quality profiles, renderer-specific cooking, the pass graph, cached draw items.
3. **A6 + A7 Multi-Renderer 1.0 (one initiative)** (done, awaiting review; [report](MULTI_RENDERER_1_0_REPORT.md)). Standard Fidelity and Standard Performance on the A5.3 infrastructure, renderer registration, project-level renderer selection, quality profiles, hardware capability validation, startup selection, explicit compatibility and fallback (A4.6 contract), and renderer-specific material and shader cooking (A4.8 per renderer). Fidelity and Performance share infrastructure and differ in passes, features and defaults.
4. **Production checkpoint** ([assessment](PRODUCTION_RENDERING_CHECKPOINT.md); AMD and Intel still open). Full validation against A5.2, including AMD and Intel (the A4 release gate).
5. **Independent optimization milestones** (any order once their prerequisites hold, none blocking the checkpoint):
   - cached draw items and opaque order (I4; consumes A5.2's change lists);
   - contained render-pass extraction (R5 subset);
   - GPU resource lifecycle and residency (L1, L2, L5, L3);
   - Standard correctness (SF1, SF2, skinned graphs, attribute validation);
   - performance diagnostics and workflows;
   - load-time and lifecycle follow-ups (L4, L6);
   - write-tracked render-scene sync, only if a project needs sync cost proportional to changes (see the A5.2 report).

**A5.1 limitations, tracked separately:**

| Limitation | Where it lands |
|---|---|
| Pipeline cache file grows without pruning | Diagnostics and workflows milestone |
| Material files are polled (0.25 ms budget) rather than watched | Diagnostics and workflows milestone (file change notifications) |
| Materials load on one thread during preparation | Load-time follow-ups (parallel material loading) |
| Graph pipelines are recreated after a swapchain resize | Render-pass extraction (pipelines kept where render passes stay compatible) |
