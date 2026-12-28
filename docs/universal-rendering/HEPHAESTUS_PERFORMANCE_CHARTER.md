# Hephaestus performance charter

Adopted with A5 (2026-12-24). It applies to every renderer, runtime and tooling change that can affect frame time, loading, memory or what a game pays for. It turns three engine objectives into checkable engineering rules:

1. Games can reach high-end fidelity and polish comparable to established AAA engines.
2. Rendering is fast and frame times are consistent without needlessly lowering internal resolution.
3. Optimization is a continuous, accessible part of development, not a costly final stage.

These are objectives to demonstrate with controlled benchmarks, not claims. Nothing in this charter is evidence that they are met; the milestone reports are.

## Principles and what each requires

| Principle | Requirement | How it is checked |
|---|---|---|
| **Pay only for what a project uses** | A capability a project does not use costs no per-frame CPU or GPU time, no memory beyond a fixed small amount, and no package bytes. Optional services are created on first need or by project settings, not unconditionally. | Package inspection; `renderer.get_stats` memory and passes on a project without the feature; per-frame counters stay at zero. |
| **Eliminate unnecessary work automatically** | Unchanged data is not rebuilt, re-uploaded or re-resolved each frame (persistent registries, change stamps, caches). Developers should not have to opt in to avoid waste. | Steady-state counters: material upload 0 bytes, records rebuilt 0, pipelines created 0 on unchanged frames. |
| **Native-resolution first** | Performance is measured and reported at native resolution. Upscaling stays a supported feature, but a benchmark result obtained with it never stands in for, or hides, an engine-side inefficiency. | Benchmarks state the internal resolution; every result has a native-resolution row. |
| **Frame-time consistency, not only averages** | Reports give median, p95, p99 and maximum frame time, the frame interval beside RenderFrame CPU, and the frame numbers of spikes. A change that improves the mean but adds spikes is a regression. | `renderer.profile` summaries (`spikes`, `pipelineFrames`), `[RenderStats]` logs, `first frames` summary. |
| **No avoidable synchronous work during gameplay** | Work that can be known before a frame (pipelines, resource loads, uploads) is done at load, at explicit preparation points or in controlled background work. What cannot be known in advance is done at a defined point, measured and reported, never silently. | Gameplay-frame counters for pipeline creation (`pipelinesLateTotal`, `pipelinesDrawTimeTotal`), texture loads and uploads; logs name the asset and frame. |
| **No avoidable shader compilation during gameplay** | Packaged games compile no shader source (A4.8: no compiler linked). Driver pipeline creation happens before the first draw that needs it (A5.1). The device pipeline cache is persistent but never treated as a portable cooked asset. | `pipelinesDrawTimeTotal` = 0 in validation runs; pipeline cache status and creation feedback in `costs`. |
| **Preserve artistic intent** | Optimizations do not change what an author made: equivalent captures are pixel-identical (or within a documented tolerance for noisy effects) to the previous baseline. Quality reductions are explicit settings, never side effects. | Parity captures against the previous milestone and I1. |
| **Explicit diagnostics** | When the engine cannot honour something (an unsupported material requirement, a missing cooked program, a pipeline built late) it says what, where, what it did instead and how to fix it. | Logs, compatibility reports, project validation, editor overlay, MCP. |
| **Continuous regression testing** | Every rendering milestone reruns the established benchmark and parity battery against the previous baseline, interleaved and with GPU clocks logged. Regressions are explained or fixed before acceptance. | Milestone reports; `RENDERING_VALIDATION_AND_BENCHMARKS.md`. |
| **No claim without measurement** | No performance improvement is stated without a controlled, repeated measurement on named hardware, with the conditions (cache state, clocks, resolution, build) recorded, and untested conditions named as such. | Review of each report. |

## Measurement rules

- Compare interleaved runs (A, B, B, A) against a snapshot of the previous baseline build, never against old numbers alone. One run is not evidence; run order noise of several percent has been measured (A4.8).
- Log GPU clocks. The RTX 4090 downclocks on CPU-bound frames, so GPU times compare only at matching clocks.
- State the cache conditions measured: application pipeline cache warm, application cache disabled (`HEPHAESTUS_PIPELINE_CACHE=0`; `HEPHAESTUS_PIPELINE_CACHE_DIR=<folder>` keeps test runs out of your own caches), driver shader cache warm or cold. Do not change driver settings to obtain a cold driver cache without approval; when it cannot be measured, say so.
- Separate the costs that look alike: shader source compilation, shader binary loading, shader module creation, driver pipeline creation, pipeline cache loading, pipeline binding.
- Report startup and scene load as well as gameplay frames: moving work to load is a trade-off, not a free win, and its load cost is part of the result.
- Distinguish verification levels (compilation, unit and integration tests, Editor Play, packaged Development and Release) as `.agents/testing.md` requires.

## Upscaling

Upscaling and dynamic resolution are legitimate features. They are evaluated as features (quality, latency, cost) on top of a native-resolution baseline that is itself acceptable. A milestone may not justify an avoidable native-resolution cost by pointing at an upscaled result.

## Where the charter is applied

- `.agents/rendering.md`: renderer changes follow this charter.
- [RENDERING_VALIDATION_AND_BENCHMARKS.md](RENDERING_VALIDATION_AND_BENCHMARKS.md): gates and the benchmark battery.
- [STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md](STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md): each A5 milestone names the charter rule it serves and its measured exit criteria.
