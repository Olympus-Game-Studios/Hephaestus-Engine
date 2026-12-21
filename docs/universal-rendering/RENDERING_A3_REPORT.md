# Rendering A3 report: Shared Render Scene

Measured 2026-12-19 on the working tree based on `ea15a53` (A1 + A2 + A3, uncommitted). Same machine as [R0](RENDERING_BASELINE_R0.md) and [A2](RENDERING_A2_REPORT.md): RTX 4090, driver 621.47, i9-13900KF, Windows 11. Design: [SHARED_RENDER_SCENE_ARCHITECTURE.md](SHARED_RENDER_SCENE_ARCHITECTURE.md). Raw data in `build/rendering-baseline/` (not committed): `a3/a3-imm-{1,2,3}.json` (editor), `a3/post-imm-*.json` (A2 copies), `a3/load-ladder-editor-a3.json`, `a3/play-bench-a3.json`, `a3/unit-bench-{1,2,3}.txt`, `logs/package-a3/` (packaged Release runtime), `logs/a3-*` (validation runs).

## What changed

| Change | Where |
|---|---|
| `RenderScene`: renderer-independent records extracted from the ECS with stable generational ids, incremental sync, stats and a verify mode | `engine/Render/RenderScene.h/.cpp` (new, in `HephaestusRuntime`) |
| One sync point per frame in each host, before `RenderFrame`; reset on Play stop and runtime scene reload | `QtEditorEngine.cpp/.h`, `GameMain.cpp` |
| Every renderer consumer reads the render scene; `EngineFrameRenderer` no longer includes `Scene.h` | `EngineFrameRenderer.cpp/.h`, `ProbeGI.cpp/.h` |
| Bone palettes upload only when the pose version changes | `EngineFrameRenderer.cpp` |
| Renderer state moved out of the ECS: `MeshRendererComponent::texturesWarmed` removed | `Components.h`, `EngineFrameRenderer` |
| Material preview shader override keyed by entity, not by `MaterialComponent` address | `EngineFrameRenderer`, `MaterialGraphQtEditorDialog.cpp` |
| Profiling: per-frame sync time, created/destroyed/changed counts, render scene memory, CPU→GPU upload bytes; in `renderer.get_stats`, `renderer.profile` and `HEPHAESTUS_RENDER_STATS_LOG` | `RenderProfiling.h`, `RendererDiagnostics.cpp` |
| `RenderSceneTests` (GPU-free, 14 groups) | `engine/Tests/RenderSceneTests.cpp`, `CMakeLists.txt` |

## Tests

| Check | Result |
|---|---|
| Release build (`cmake --build build/windows-release --config Release`) | succeeds, no warnings in changed code |
| Debug build (`--config Debug`, same tree) | succeeds |
| `ctest -C Release` | **83/83 passed** (82 before A3 + `RenderScene`) |
| `ctest -C Debug` | **83/83 passed** |
| `RenderSceneTests` coverage | initial extraction parity (bit-identical world matrices against `Scene::GetWorldTransform`, view order); stable ids and no-op sync (all change counters 0, no world matrices evaluated, memory unchanged); delete and recreate with EnTT index reuse (old id and old entity handle stay invalid); component add/remove (material, character controller, mesh renderer, light); transform change and `previousWorld`; hierarchy (parent motion, `RemoveParent`, `SetParent` keep-world, parent destroyed); material slot paths, interning, entity material copy (stable address); mesh replacement, re-import, same-handle reload (no change), skinned parts; skinning (pose copy, version bump only on change, foot-lift model matrix, pose removal); visibility and eligibility flags; scene switch, reload from source, unload (`Clear`), `Reset`, memory release on switch; Play-mode serialize/clear/deserialize with and without host reset, repeated; particles and probe volumes; 300 deterministic random edits each checked against a fresh extraction; 1k–25k scalability |

## Editor and package validation

All runs use MCP automation. Validation runs use `VK_LAYER_KHRONOS_validation` (SDK 1.4.363.0, errors and warnings logged to file).

| Check | Result |
|---|---|
| Editor, 7 scenes: open, restore/maximize resize, real mouse pick, Play start/stop, graceful close, under validation | every scene opened; picks selected the entity under the cursor (Empty: none); Play ran; **0 validation messages** |
| Editor, 40 Play start/stop cycles (Animated, Lighting, MultiMaterial, Static) under validation and `HEPHAESTUS_RENDER_SCENE_VERIFY=1` (compare with a fresh extraction every frame) | **0 validation messages, 0 verify differences**; created − destroyed = live objects after every scene |
| Scene switching | covered by the runs above (7 and 4 scenes per session) and by the memory check (Geometry → Lighting → 25k → Static → Empty: memory follows the active scene) |
| Optional RT (ray-traced shadows on Static and Lighting copies) | TLAS built from render-scene instances (`accelerationStructureBuilds` 1); pixel-identical to the pre-A1 editor; 0 validation messages |
| Probe GI (hardware-traced probe volume added to Static and Lighting copies) | 256 probes traced per frame; 0 validation messages; see visual comparison |
| Development package (Debug runtime with runtime automation, `build-automation`), Static, Animated, Lighting, under validation and verify every frame | `renderer.get_stats` reports the render scene; manual stepping and `runtime.capture` work; **0 validation messages, 0 verify differences, exit code 0 on window close** |
| Packaged Release runtime (`HephaestusBuild --config Release`) | runs all 5 bench scenes (benchmarks below) |
| Material Graph preview | not exercised at runtime; the override re-keying is checked only by compilation and code review |
| Hot reload (Reimport Pack → `ReloadMeshFiles` + `RebuildSceneMeshes`) | not exercised at runtime in A3; covered by unit tests for handle replacement and same-handle reload. (Correction, S1: this is not UI-only. MCP `asset.reimport_pack` runs the same `applyReimportedPack` → `ReloadMeshFiles` + `RebuildSceneMeshes` path as the Content Browser command; S1 validated it at runtime, see [RENDERING_S1_REPORT.md](RENDERING_S1_REPORT.md).) |
| Editor shutdown | exits after "Window destroyed" with an access violation (`0xc0000005` at the same code offset every run). **Pre-existing**: the unmodified pre-A1 editor (`build/baseline-unmodified-release`) does the same, and A2's validation logs contain it. Not investigated further in A3 (no WER record; the crash handler swallows it). The packaged runtime exits with code 0. |

One defect was found and fixed during validation: with `HEPHAESTUS_RENDER_SCENE_VERIFY=1` the comparison's own extraction verified itself again and overflowed the stack. Full rebuilds are now skipped by the check (they are fresh extractions already).

## Visual comparison

`max` is the largest per-channel difference over the whole frame (0–255).

| Comparison | Views | Result |
|---|---|---|
| A3 editor vs A2 post-change captures | 10 (all bench cameras) | **max 0** on every view |
| A3 editor vs A1 `baseline-r0/` images | 5 | **max 0** |
| A3 vs pre-A1 editor, 3 entities selected (outlines, gizmo) | 5 scenes | **max 0** |
| A3 vs pre-A1 editor, stepped Play (30 frames at 1/60 s) | Static, Lighting, MultiMaterial, EnvironmentReflection | **max 0** |
| A3 vs pre-A1 editor, ray-traced shadows | 2 | **max 0** |
| A3 vs A2 packaged runtime (Development, stepped) | Static, Lighting, Geometry | **max 0** |
| Bench_Animated stepped Play | 1 | not comparable: differs between two runs of the same binary (max 127). The spinners rotate by wall-clock time until `play.set_realtime(false)` takes effect (23.18 rad in one run, 23.52 rad in another); the renderer draws each run's ECS state, which verify mode confirmed |
| Probe GI (hardware traced) | 2 editor, 2 runtime | max 3–6 (editor), 2–3 (runtime) between binaries, max 1 within a binary. **Explained:** traced probes use a new random ray rotation every rendered frame with 0.97 hysteresis, so the image depends on how many frames have rendered by capture time. A3 against itself at 4 s vs 7 s gives max 4–7 with the same mean (≈0.09), so the A2/A3 difference is frame count (A3 renders more frames per second), not data |

## Extraction and sync benchmarks

**Unit harness** (`HEPHAESTUS_RENDER_SCENE_BENCH=1 RenderSceneTests`, Release, ladder-shaped scene with every 10th entity parented and a material on every object, no editor data; medians of 3 runs, ms):

| Objects | Full extraction | No-op sync | 10% transforms change | All transforms change | 100 created + 100 destroyed per frame* |
|---|---|---|---|---|---|
| 1,000 | 0.58 (0.58 µs/object) | 0.044 | 0.057 | 0.147 | 0.081 |
| 5,000 | 2.55 (0.51 µs) | 0.236 | 0.293 | 0.719 | 0.283 |
| 10,000 | 5.22 (0.52 µs) | 0.508 | 0.599 | 1.494 | 0.578 |
| 25,000 | 13.4 (0.53 µs) | 1.65 | 2.19 | 4.22 | 1.67 |

\* includes the ECS create/destroy calls themselves.

Full extraction is linear (0.51–0.58 µs per object from 1k to 25k; the test fails above 4× growth). Render-scene memory is about 0.89 KiB per object (866 KiB at 1k, 21.9 MiB at 25k).

**Editor load ladder** (FIFO, same harness as A2; `fullExtraction` is the first sync after open; steady sync with nothing changing):

| Entities | scene.open A2 → A3 | Full extraction | Steady sync p50 / p99 | Steady record p50 A2 → A3 | Play start A2 → A3 | Play stop A2 → A3 | Render scene memory |
|---|---|---|---|---|---|---|---|
| 1,000 | 62.5 → 62.7 ms | 0.58 ms | 0.22 / 0.34 ms | — → 1.54 ms | | | 871 KiB |
| 5,000 | 242 → 264 ms | 2.96 ms | 0.46 / 0.77 ms | — → 3.82 ms | | | 4.3 MiB |
| 10,000 | 508 → 502 ms | 6.02 ms | 0.69 / 0.89 ms | 11.5 → 3.92 ms | 215 → 211 ms | 945 → 966 ms | 9.1 MiB |
| 25,000 | 1,154 → 1,190 ms | 15.0 ms | 2.02 / 2.23 ms | 28.6 → 9.93 ms | 521 → 519 ms | 2,215 → 2,280 ms | 21.5 MiB |

Scene open and Play start/stop are within run-to-run variation of A2 (the ladder is a single run in both milestones); extraction adds 6 ms at 10k and 15 ms at 25k to the first frame. The editor's steady sync is higher than the unit harness because it also builds editor icon records (one `EditorIconFor` per entity).

**Dynamic workloads in Play** (editor, uncapped, 3 repeats of 600 frames, p50):

| Scene | Changed per frame | Sync | CPU frame | Record | GPU | Uploads |
|---|---|---|---|---|---|---|
| Bench_Animated (256 Lua spinners, 16 skinned characters) | 256 transforms, 16 poses | 0.052 ms | 0.47–0.52 ms | 0.16 ms | 0.56–0.58 ms | 205.5 KiB |
| Bench_Lighting | 0 | 0.016 ms | 0.53–0.54 ms | 0.43 ms | 0.34 ms | 55.5 KiB |
| Bench_Geometry (10,001 objects) | 0 | 0.68–0.69 ms | 3.97–4.06 ms | 3.91–4.00 ms | 3.45 ms | 261 KiB |

## CPU, GPU and memory against A2

**Editor, uncapped** (IMMEDIATE, viewport 2907×1347, 3 runs each, medians of per-run medians, ms). `cpuFrame` is measured inside `RenderFrame` and does not include the sync, so the sync is added for the comparison.

| Scene · view | A2 CPU frame | A3 CPU frame + sync | Δ | A2 → A3 record | Sync p50 / p99 | A2 → A3 GPU | Draws |
|---|---|---|---|---|---|---|---|
| Empty | 0.307 | 0.302 | −2% | 0.017 → 0.016 | 0.001 / 0.003 | 0.065 → 0.065 | 9 |
| Static · 0 | 0.563 | 0.449 | −20% | 0.523 → 0.220 | 0.026 / 0.061 | 0.202 → 0.203 | 2,014 |
| Static · 1 | 0.564 | 0.440 | −22% | 0.523 → 0.220 | 0.026 / 0.062 | 0.197 → 0.198 | 2,014 |
| Geometry · 0 | 10.13 | 4.65 | −54% | 10.07 → 3.90 | 0.686 / 0.944 | 3.645 → 3.466 | 50,014 |
| Geometry · 1 | 10.05 | 4.68 | −53% | 9.99 → 3.93 | 0.692 / 0.955 | 3.593 → 3.443 | 50,014 |
| Lighting · 0 | 1.370 | 0.586 | −57% | 1.325 → 0.445 | 0.016 / 0.047 | 0.349 → 0.353 | 2,713 |
| Lighting · 1 | 1.358 | 0.672 | −51% | 1.312 → 0.440 | 0.016 / 0.045 | 0.421 → 0.424 | 2,713 |
| Animated | 0.821 | 0.812 | −1% | 0.376 → 0.151 | 0.024 / 0.043 | 0.580 → 0.582 | 1,454 |
| MultiMaterial | 0.383 | 0.389 | +2% | 0.029 → 0.021 | 0.002 / 0.007 | 0.144 → 0.144 | 29 |
| EnvironmentReflection | 0.383 | 0.390 | +2% | 0.029 → 0.021 | 0.002 / 0.007 | 0.141 → 0.141 | 34 |

- **CPU.** Record time falls 58–67% wherever there are many objects or many views. Before A3 every pass walked the registry and resolved world transforms (parent chain, matrix products) and component lookups per object: the main pass, the sun shadow pass, each local shadow view, and RT collection. Lighting has 12 shadow-casting local lights, each with its own shadow views, so the walk repeated many times per frame, which is why it gains most. The sync replaces all of that with one diff per frame. On the two smallest scenes, A3 is 6–7 µs (+2%) slower per frame. That is below the 20–32% timer noise A2 measured on views under 0.05 ms of record time.
- **GPU** is unchanged: within ±1.1% except Geometry, −4% to −5%, which is inside the 5.6–6.7% run-to-run spread A2 measured for that scene. Draw counts are identical.
- **Memory.** Render scene memory at 10k objects is 9.1 MiB of CPU memory. The VMA peak reads 257.5 MiB (Static, Geometry, Lighting) and 284.3 MiB (after Animated) in A3, against 289.5 / 316.3 MiB in A2's `post-imm` runs. A3 does not save that memory. The 32 MiB step is one first-size VMA block whose appearance depends on allocation order: A2's own `editor-repeat` and `editor-ts-off` runs show exactly A3's 257.5 / 284.3 MiB.
- **CPU→GPU uploads** are now counted (A2 did not count them): 5.5 KiB/frame (Empty) to 261 KiB/frame (Geometry) in the editor, from the camera, lighting and material UBOs and bone sets. Bone sets are uploaded only when a pose changes, so edit-mode Animated uploads 77.8 KiB against 205.5 KiB in Play.

**Packaged Release runtime** (1920×1080, scene camera, `vsync=false`, 2 runs each, A2 `package-a2post` vs A3 `package-a3`):

| Scene | CPU frame A2 → A3 | Record A2 → A3 | Sync | GPU p50 A2 → A3 | Interval p99 A2 → A3 | Draws |
|---|---|---|---|---|---|---|
| Empty | 0.24–0.27 → 0.25–0.26 | 0.01 → 0.01 | 0.001 | 0.03 → 0.03 | 0.45–0.53 → 0.60–0.66 | 2 |
| Static | 0.51–0.55 → 0.30–0.31 | 0.48–0.51 → 0.19 | 0.021 | 0.10 → 0.10 | 0.72–0.87 → 0.80 | 2,007 |
| Lighting | 1.30–1.32 → 0.48 | 1.26–1.28 → 0.44–0.45 | 0.013 | 0.19 → 0.12 | 1.49–1.56 → 0.59–0.62 | 2,674 |
| Animated | 0.41 → 0.26–0.48 | 0.35 → 0.16 | 0.046 | 0.49 → 0.49 | 1.31–1.33 → 1.06–1.08 | 1,447 |
| Geometry | 9.81 → 3.85–3.86 | 9.75–9.76 → 3.80 | 0.54 | 4.25 → 2.65–2.66 | 10.2–10.3 → 4.8 | 50,007 |

The runtime GPU drop on Geometry and Lighting (about −37%) is not a workload change. Every pass shrinks by the same factor, including tone map (0.019 → 0.010 ms on Geometry), a fullscreen pass that does not depend on the scene. Draw and triangle counts are identical, and the frames are pixel-identical. A2's runtime was CPU-bound at about 10 ms per frame (Geometry) and 1.3 ms (Lighting), which leaves the GPU idle between frames at lower clocks; A1/A2 already showed that GPU timings on this machine depend on clock state. The editor GPU numbers, where A2 and A3 are within noise, are the workload comparison.

## Remaining ECS dependencies

See [the architecture doc](SHARED_RENDER_SCENE_ARCHITECTURE.md#remaining-ecs-dependencies). No renderer pass reads the registry. What remains: the extraction itself (the measured sync above is the whole remaining ECS traversal cost in rendering), the editor gizmo reading one entity's world transform (R5), mesh registration writing mesh handles into the ECS (S1-B), and `CharacterRuntime` writing palettes that the render scene copies (S3).

## Limitations and trade-offs

- **Polling, not journaling.** Steady-state sync is O(entities): 0.69 ms at 10k and 2.0 ms at 25k in the editor with nothing changing. It replaced per-pass walks that cost far more, but it is not O(changes). Change journaling would need every writer (Lua, C++ plugins, physics, animation, editor, undo) to report writes; that was rejected as too invasive for A3. The verify mode exists so that a future journal can be checked against polling.
- **Small sets rebuilt every sync** (lights, environments, cameras, probes, particles, editor icons). Icons cost one lookup per entity in the editor.
- **Memory:** about 0.89 KiB per object. It holds the previous world matrix, the model matrix, bounds, and the transform-node cache that enables incremental world resolution. It could be cut later by moving cold fields into side arrays.
- **Pre-existing behaviours kept for pixel parity:** lights ignore parents, the lighting UBO takes the first environment while skybox and post take the "Environment" tag, the UBO takes the last directional light while shadows take the first shadow-casting one.
- **Single-threaded.** The records are a frame-stable snapshot but are not handed to workers yet.
- **No selectable legacy path.** The roadmap suggested keeping the old registry readers selectable during migration. They were removed instead, and parity is guarded by `CompareWithFreshExtraction`, verify mode, and the pixel comparisons above.
- **Not exercised at runtime:** the Material Graph preview override and the Reimport Pack hot-reload path (see validation table).

## Recommendations for S1–S4

1. **S1 (linear loading).** Extraction costs 15 ms at 25k, against 1.04 s for deserialize and 2.2 s for Play stop. Spend S1 on the parser data model and on Play snapshot/restore, not on extraction. Building records during mesh registration would save at most 15 ms.
2. **S2 (per-view CPU culling).** Build the spatial structure from record `worldBounds` and refit it from the moved-object list. Keep RT eligibility on its own never-culled list. Culling now operates on 3.9 ms of Geometry record time rather than 10 ms, so the gain per culled object is smaller than A2 predicted, but it still decides how much S3 has to submit.
3. **S3 (sorting and instancing).** Sort by the interned `meshAsset` + `materialPaths` ids and flags the records already carry, and use `RenderObjectId` slots with `changedSync`/`worldVersion` to fill the per-frame instance buffer by dirty range. The roadmap's "order of magnitude" record-time goal now starts from 3.9 ms at 50k draws. Use the new upload counter as part of its evidence.
4. **S4 (shadow caster culling).** The directional shadow pass is still the largest GPU cost (77% of Geometry's runtime GPU in A2); it should read `ShadowEligible()` records and world bounds per shadow view. S4 can start as soon as S2 provides the per-view list API.
5. If steady-state sync becomes significant after S2/S3 (it is 15% of Geometry's remaining CPU frame), consider dirty marking from the transform writers that dominate (physics, character runtime, gizmo) before a general journal.
