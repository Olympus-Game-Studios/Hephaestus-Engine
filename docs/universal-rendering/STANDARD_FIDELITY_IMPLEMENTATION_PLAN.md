# Standard Fidelity modernization: A5 implementation plan

Status: A5.1 implemented (2026-12-24), awaiting review. A5.2 has not started. Baseline: A4.8 (commit 3151844), the approved material architecture. Every milestone follows the [performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md): it names the rule it serves, measures against the previous milestone with interleaved runs, and keeps captures identical unless a correctness fix changes them on purpose.

A5 makes the existing Standard renderer (Standard Fidelity) faster, more consistent and more correct. It does not add Standard Performance, Spectra, Canvas, renderer switching, a shader-language migration, a new backend or GPU-driven rendering, and it does not change the material architecture (A4).

## Milestones

| Milestone | Scope | Roadmap items | Depends on | Charter rule | Exit evidence |
|---|---|---|---|---|---|
| **A5.1 Pipeline preparation and frame pacing** (done, awaiting review) | Pipeline audit; graph pipelines prepared at scene load, scene open and before the frame that first needs them, in parallel; defined late-requirement behaviour; preparation and pipeline-cache instrumentation; material file recheck spikes removed | new | A4.8 | no avoidable synchronous work or shader compilation during gameplay; frame-time consistency | 0 draw-time pipeline builds in validation; first-use stall gone; startup and scene-load cost measured ([report](RENDERING_A5_1_REPORT.md)) |
| **A5.2 Incremental render-scene sync** | Explain the 8–25% sync increase between S4 and I1; skip records whose source components did not change (dirty tracking from component writes, or no transform evaluation for unchanged static records); keep full polling behind a switch and `HEPHAESTUS_RENDER_SCENE_VERIFY` | I5 A (B, the immutable snapshot, only if A needs it) | none (independent of A5.1) | eliminate unnecessary work automatically | Vis_50000 sync with nothing changing below the 4.5–6.4 ms baseline; verify mode clean across edits, Play and scene switches; captures identical |
| **A5.3 Cached draw items and opaque order** | Per-record cached shadow caster items (record cache and `contentSync`, filtered per frame by the S4 view sets); occlusion-aware front-to-back opaque order within pipeline and material | I4 A and B (one parity harness) | A5.2 preferred (shares change tracking), I1 | eliminate unnecessary work; GPU overdraw | Vis_50000 shadow collection below 3.3 ms; Bench_Geometry GPU at or below S4; captures identical |
| **A5.4 Render-pass extraction (contained)** | Extract Standard's existing passes behind explicit pass descriptions one at a time (shadow, main opaque, translucent, post, overlays) with declared inputs and outputs; validate barriers; no aliasing, no queue split, no graph compiler | R5 A subset | A5.1 (pipelines keyed by pass), A5.3 (draw items per pass) | explicit, measurable passes | Each pass switchable back to legacy recording; captures identical; per-pass GPU timings unchanged or better; keeps graph pipelines across swapchain recreation where render passes stay compatible |
| **A5.5 GPU resource lifecycle and residency** | Generational mesh handles; reference-counted mesh residency per scene with deferred release; batched static uploads; texture residency accounting; renderer-owned runtime mesh handles | L1, L2, L5, then L3 | none for L1/L5; L2 needs L1; L3 needs L1/L2 | pay only for what a project uses | Library size returns to baseline after Unique_1000 and back; upload time per mesh at 1,000 unique meshes below 0.5 ms; VVL clean |
| **A5.6 Standard correctness** | Tall shadow casters (cascade depth range); several shadowed directional lights; skinned graph shaders; mesh attribute validation for graph inputs (UV1, vertex colour, tangents) | SF1, SF2, A4 limitations | A5.4 helps SF2 (per-light passes) but is not required | preserve artistic intent; explicit diagnostics | ShadowTowers raised past the range matches an unbounded reference; two suns match references; skinned graph material drawn with its graph; missing attributes reported |
| **A5.7 Performance diagnostics and workflows** | Editor performance panel built on the A5.1 counters (spikes, late pipelines, material loads, uploads); file change notifications instead of polling material files; project validation for performance hazards (unbounded transparency, unique materials that could share a program); documented optimization workflow | new; L7 if undo cost shows up in measurements | A5.1 instrumentation | optimization is continuous and accessible | Panel and MCP report the same numbers as the logs; editor recheck cost 0 with notifications |
| **A5.8 Load-time and lifecycle follow-ups** | Parallel material loading during preparation; parallel unique asset import; spread first-Play physics body creation | L4, L6, A5.1 follow-up | A5.1 | no avoidable synchronous work | Graph package preparation below the A5.1 material-load share; Unique_1000 registration time reduced |
| **A5.9 Final A5 validation** | Full battery against A4.8 and A5.1; AMD and Intel validation (A4 release gate) | cross-vendor gate | all | continuous regression testing | All gates in [validation and benchmarks](RENDERING_VALIDATION_AND_BENCHMARKS.md) on at least two vendors |

## Prerequisites, independent work and later work

- **Prerequisites.** A5.1 for A5.4 (pass-keyed pipeline sets) and A5.7 (the counters the panel shows). L1 before L2 before L3. I4 shares change tracking with I5, so A5.2 before A5.3 avoids building it twice.
- **Independent.** A5.2 (I5) needs nothing from A5.1 and is the largest measured CPU cost at scale. L1 and L5 are independent of everything. SF1 is independent of the pass work.
- **Later (not A5).** S3 B indirect submission and GPU-driven culling; I2 skinned instancing across palettes; I3 the particle draw cap; S4 B cached static shadow maps; R3 typed lowering beyond A4; R4 renderer factory and switching; R6 Standard Performance; R8–R12 ray tracing services, Spectra and baking; R13 Canvas. These follow the [roadmap](RENDERING_IMPLEMENTATION_ROADMAP.md) gates.

## A4 limitations tracked in A5

| Limitation (A4 report) | Where it lands |
|---|---|
| AMD and Intel validation (A4 release gate) | A5.9; earlier if hardware is available |
| Skinned meshes draw graph materials with the standard surface (logged once per material); no skinned graph permutation | A5.6 |
| Mesh compatibility stays Unverified until mesh cooking records attribute presence | A5.6 (with mesh cooking in A5.5) |
| Custom shader overrides are editor-only, never packaged, and have no automated test | A5.6: add an automated test; packaging them stays out of scope unless decided |
| Incremental packaging is slower than clean for large projects (`CopyOne` compares every file byte for byte with the previous package) | A5.7 workflow item: size plus timestamp, or a hash cache |
| Intermittent editor session not exiting within 60 s (seen once in A4.7, not reproduced since) | Tracked by recorded exit codes in every validation; investigated when reproduced |
| Undo after duplicate leaves the copy (A4.5–A4.8) | A5.7 (with L7 if undo is reworked) |
| Debug editor `asset.trash` automation times out (A4.6–A4.8), so the script kills the session | A5.7 workflow item |

## A5.2 recommendation

Start A5.2 with I5 A: first explain the sync increase measured between S4 and I1 (profile the sync per component type at Vis_50000 with nothing changing), then skip unchanged records. It is independent of A5.1, it is the largest CPU cost left at scale, and it gives A5.3 the change tracking cached draw items need. Keep full polling selectable and the verify mode as the parity check.
