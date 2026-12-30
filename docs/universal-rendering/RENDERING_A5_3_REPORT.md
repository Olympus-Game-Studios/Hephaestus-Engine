# A5.3 report: essential renderer separation

Implemented 2026-12-25 on top of A5.2 (`f8291fb`). Design: [RENDERER_INTERFACE_ARCHITECTURE.md](RENDERER_INTERFACE_ARCHITECTURE.md). Baseline for every comparison: the A5.2 build from a separate worktree at `f8291fb`, same machine, same driver and clock settings, runs interleaved.

## 1. Interface and ownership

Hosts now render through `Renderer` (`engine/Render/Renderer.h`) and create it with `CreateRenderer(id)` from a registration record (`RendererRegistration`: the A4.6 `RendererProfile` plus a factory). Standard Fidelity (`EngineFrameRenderer`, profile id `standard`) is the only registration. No host constructs or names `EngineFrameRenderer` any more. Outside `engine/Gfx` the name appears only in comments and in unit tests that exercise Standard directly.

| Concern | Interface |
|---|---|
| Identity and capabilities | `Profile()`: the A4.6 profile, the same object material compatibility is evaluated against |
| Initialization and shutdown | `Init(RendererCreateInfo{device, target, editorOverlays, assetChangeChecks})`, `Shutdown()`, `IsInitialized()`, `HasDeviceLost()` |
| Scene activation and unloading | `SetProjectRoot`, `PrepareScene(scene, playing)`. Unloading is release-on-last-use (A4.7, A5.1) plus `Meshes().InvalidateMesh`, unchanged |
| Common inputs | `Meshes()`, `Materials()`, `SceneSyncOptions(editorData)` |
| Frame rendering, view and camera | `RenderFrame(scene, RenderCamera, FrameRenderConfig, dt)`, `SubmitHUICommands`, `PacedFrameSeconds`, `SetScopeLens` |
| Render target changes | `OnResize(w, h)` after the host recreates the swapchain |
| Readback | `RequestFrameCapture` / `PollFrameCapture` / `CancelFrameCapture` |
| Diagnostics | `GetLastFrameStats`, `RenderedFrameCount`, `LatestGpuSample`, `DescribeState` (adds `renderer.id`, `renderer.name`), `SummarizeProfile` |
| Comparison switches | `GetOptimizations` / `SetOptimizations` |
| Editor composition (optional) | `EditorFeatures()` returns `RendererEditorFeatures*` or null: picking, gizmo, wireframe availability, the Material Editor's graph override, probe-bake geometry |

Ownership: the host owns the device, the presentation target and the render scene. The renderer borrows the device and target and owns its mesh library, `MaterialStore` (shared with the render scene), frame and target resources and everything Standard-specific. Destruction order: the host waits for the device, then `Renderer::Shutdown` releases renderer resources (meshes last among GPU buffers) without touching the device or target; then the host destroys the renderer, then the target, then the device. Both hosts already followed this order. A5.3 states it and keeps it (diagram in the design doc).

## 2. Shared services and renderer-specific responsibilities

| Shared (renderer-independent) | Renderer-specific (Standard) |
|---|---|
| `VulkanDevice`: queues, VMA, pipeline cache (A2) | Passes, shadow maps, probe GI, sky, bloom, tone map, scope, HUI overlay |
| `VulkanSwapchain` (host) | Material texture slots, Standard material registry, `MaterialUBO`, parameter blocks |
| `RenderScene` and its sync (A3, A5.2) | Graph programs and pipelines, pipeline building |
| **`GpuMeshLibrary`: moved out of Standard in A5.3.** Upload, lookup, aliases, invalidation, frame-delayed release, bounds (`RenderMeshBoundsSource`) | Per-mesh extras through library hooks: skinned bone descriptor sets, probe acceleration structures |
| `MaterialStore`, `UniversalMaterial`, compatibility (A4) | Draw lists, instancing buffers, record caches |
| Visibility, spatial index, batching, preparation tracking (`engine/Render`) | Editor overlays: outlines, gizmo, grid, billboards, picking |

Moving the mesh library cut every non-renderer dependency on `EngineFrameRenderer`: character binding, built-in meshes, Lua, construction shapes, the Character Editor and editor mesh loading now take a `GpuMeshLibrary`. The other candidates in the plan stayed put on purpose. The brief says not to rewrite resource management. Their layouts are Standard's, and Standard Performance is a Standard variant that will share Standard's implementation rather than reimplement it.

## 3. Host coverage

| Host | Status |
|---|---|
| Editor viewport | `CreateRenderer()` with editor overlays. Picking, selection outlines, transform gizmo (hover, drag, size), grid, billboards and debug lines go through `RendererEditorFeatures` and `FrameRenderConfig`, with null guards |
| Packaged runtime (`GameMain`) | `CreateRenderer()`, overlays and asset change checks off. Packaged automation goes through the interface |
| Material Editor preview | Own `QtEditorEngine` and renderer. Graph override through `RendererEditorFeatures` |
| Character Editor ("Animation Mode", skinned preview) | Own engine and renderer. Skinned uploads through `Meshes()` |
| Prefab Editor | Own engine and renderer, the same path as the viewport |
| Offscreen consumers | `viewport.capture` readback and probe baking (CPU, over `CollectProbeBakeGeometry`) through the interface |
| Asset thumbnails | **Separate path, documented:** a CPU software rasterizer with no device. It reads mesh files and is not a renderer |

## 4. Performance (A5.2 vs A5.3, Release, editor, no validation layers)

The interface adds one virtual call per host call (one `RenderFrame` per frame, a few per sync) and none per record or draw. Mesh lookups go to the same vector through an inline accessor. Hooks run only when meshes are added or destroyed.

Steady state, all scenes: 2 interleaved rounds (A5.2, A5.3, A5.3, A5.2), 60 warm-up and 300 measured frames per view, means of the two rounds' medians (full table: `build/rendering-baseline/a53/steady/table.md`):

| Scene / view (size) | Sync med | CPU med | Interval med | GPU med |
|---|---|---|---|---|
| Bench_Static 0 (small) | 0.03 / 0.03 | 0.40 / 0.40 | 0.46 / 0.46 | 0.19 / 0.19 |
| Bench_Mixed_25000 Play (medium) | 2.08 / 2.07 | 1.55 / 1.59 | 6.60 / 6.67 | 1.30 / 1.29 |
| Bench_Vis_50000 all (large) | 2.24 / 2.18 | 4.23 / 4.24 | 6.57 / 6.52 | 3.06 / 2.90 |
| Bench_Outdoor_50000 overview (large) | 2.25 / 2.23 | 4.46 / 4.46 | 6.83 / 6.81 | 2.34 / 2.32 |
| **Sum over all views** | 28.99 / 29.01 | 54.32 / 54.69 (+0.7%) | 88.65 / 89.13 (+0.5%) | 33.64 / 32.49 |

Render-scene memory and peak VMA are identical in every row.

The first two rounds showed higher A5.3 CPU p99 on Outdoor_50000 and a higher SharedMaterials_25000 median in one round. Four more interleaved rounds on Static, Transparent, SharedMaterials_25000, Outdoor_50000 and Play Animated, then six more on Outdoor_50000 alone, gave this (tables in `a53/tail/table.md` and `a53/outdoor/`):

- **Medians.** Every view agrees within 0.03 ms across 6 rounds: SharedMaterials_25000 "all" 1.97 / 1.96, Outdoor_50000 eye 3.61 / 3.62, edge 5.64 / 5.61, overview 4.40 / 4.38.
- **Eye and edge p99.** Mixed. On the last six rounds A5.3 was lower on edge (6.57 vs 6.81 ms) and slightly higher on eye (4.19 vs 4.01).
- **Overview p99.** Higher in A5.3 in most rounds: medians of 12 rounds were about 5.8 ms for A5.2 and 7.0 ms for A5.3, and the per-round ranges overlap (A5.2 4.8–7.9, A5.3 5.5–7.7). p99 of 300 frames is the third-worst frame. The breakdown puts the difference entirely in `cpuWaitMs`, the fence and present wait (p99 about 1.1 vs 3.0 ms in the rounds examined). Prepare, record and render-scene sync p99 are equal (3.8, 0.8 and 2.5 ms in both). A5.3 did not change fences, present or frame pacing, so I read this as present-wait variance, not renderer CPU cost. It is still recorded as an open item (section 6).

Packaged startup (Release graph package A45GraphOps, warm pipeline cache, 4 interleaved rounds, medians; `a53/startup-graph/table.md`): start to Ready 478.5 → 464.5 ms, scene open 91.2 → 80.2 ms, render preparation 54.0 → 43.8 ms, 45 pipeline sets prepared at load in both, 0 draw-time pipeline builds in both, frame 1 CPU 3.8 → 4.2 ms, app cache 180 hits / 0 misses in both. Equal within run-to-run noise.

## 5. Tests and validation

| Check | Result |
|---|---|
| Build | Release and Debug (`build/windows-release`, both configurations): clean |
| Unit and integration tests | `ctest -C Release` 91/91, `ctest -C Debug` 91/91. New `RendererInterfaceContract` in `RenderSceneTests`: the registry holds one record with id `standard`, an unknown id gives null, `Init` without a device fails cleanly, editor features are null without overlays, uploads without a device return an invalid handle, `SceneSyncOptions` points at the renderer's own meshes and materials and synchronizes, optimization switches round-trip, double `Shutdown` is safe |
| Release editor vs A5.2 (VVL on in the VVL runs) | Graph validation: identical to the reference (max 0), VVL 0. Parameter edits, shared materials and lifecycle sessions: exit 0, VVL 0, render-scene verify 0. Parity battery: 92 captures identical, 9 different. The 9 are Play captures of Bench_Animated, Mixed_5000 and Mixed_25000, the same per-session difference A5.2 showed against itself. Edits 3/3 identical. Undo: only the known "undo duplicate" failures in Materials_2000 and SharedMaterials_25000 (as in A5.2) |
| GI, shadows, particles, ray tracing (fx battery) | Ray-traced shadows 6/6 identical. GI max channel difference 1. Particles 0.015–0.037% of pixels over 2 (stochastic, as before). Exit 0, VVL 0 |
| Debug editor (VVL) vs A5.2 Debug | Graph validation and parameter edits: VVL 0, verify 0. Parity: 36 of 42 captures identical. The 6 that differ are Bench_Animated Play, 3.0–3.7% of pixels, per-session as in A5.2. The session then hit the known Debug `asset.trash` automation timeout and a close that needs `WM_CLOSE`, exactly as the A5.2 Debug run did. VVL 0, verify 0 |
| Genuine packages | pkgproj-s4 Development and Release: the packaged player matches the built `HephaestusGame.exe`, 11 scenes × 2 runs each, exit 0, VVL 0, verify 0, 0 draw-time pipeline builds. Graph package (A45GraphOps) Development and Release, and the cooked-library package in Release: exit 0, VVL 0, 45 material pipeline sets prepared at load, 0 draw-time builds, the 2 intended compatibility reports |
| Resize | Release editor with render-scene verify on, A45GraphOps, 3 resize cycles: graph pipelines re-prepared on every swapchain recreation as designed in A5.1 (preparation passes 1 → 7), exit 0, verify 0. This run was not repeated on A5.2. |
| Material preview, Character Editor (Animation Mode), Prefab Editor | Driven through the UI under VVL in A5.3, and again in A5.2 for the Prefab Editor and the Character Editor. Each preview creates its own renderer through `CreateRenderer`, renders and logs `Shutdown complete` on close. The Material Editor previews S1Preview on the sphere with HDRI lighting. In the Character Editor, YBot is skinned and the Walk clip plays (the pose changes between screenshots, the timeline advances), the same as A5.2. The Prefab Editor viewport (Lamp) is pixel-identical to A5.2. Its shade mesh draws in neither build because the prefab references `assets/meshes/cube.mesh`, which does not exist in the test project. VVL 0 and exit 0 in every session. |
| Picking and selection | Release editor under VVL with render-scene verify on, run in both builds. Selection-outline captures (one, six, moved, cleared) on Bench_Static, Materials_2000 and SharedMaterials_25000, with the material cache off and on: 24 of 24 identical to A5.2. Five mouse clicks in the viewport, cache off and on: they pick the same entities in both builds (Floor, Static_290, …). VVL 0, verify 0, exit 0 |
| Scene switching, repeated Play, clean shutdown | The parity battery opens a new scene for every case and runs repeated Play/Stop. The lifecycle sessions run open, close and reopen. Release editors exit with code 0. The Debug close needs `WM_CLOSE` after the known `asset.trash` hang, as in A5.2 |

Captures were compared pixel for pixel against the A5.2 build's captures of the same sessions.

## 6. Limitations

- One renderer only. Nothing exercises a second registration. The registry, the null editor-features path and the device-less paths are covered only by the unit test.
- The mesh library belongs to the renderer instance. Switching renderers at runtime would need a shutdown, a new instance and re-registered meshes, or a host-owned library. Runtime switching is out of scope.
- `EngineFrameRenderer` still holds both the Standard core and the editor overlays. Standard Performance needs the core split into a shared implementation (see 7).
- Standard-only diagnostics (`PipelinePreparationInfo`, shadow-view stats, frame history) remain on `EngineFrameRenderer`. Only `DescribeState` / `SummarizeProfile` JSON is renderer-independent.
- Outdoor_50000 overview p99 is higher in most A5.3 rounds (present wait, see 4). Medians are equal. Re-check it in the Multi-Renderer 1.0 baseline with longer runs (more than 300 frames) before treating it as real.
- The Debug `asset.trash` timeout and the Debug close needing `WM_CLOSE` remain, as in A5.2.
- Thumbnails use a separate CPU path by design.

## 7. Minimum A6/A7 (Multi-Renderer 1.0) sequence

1. **Ids.** Decide whether `standard` stays the Fidelity id or becomes `standard.fidelity` (material compatibility results name it), and add `standard.performance` to `KnownRendererProfiles` with its real capabilities.
2. **Shared Standard core.** Turn `EngineFrameRenderer` into the shared Standard implementation with a feature set chosen at `Init` (passes, features, defaults). Register two profiles over it. Move nothing else unless Performance cannot share it.
3. **Selection and validation.** Project-level renderer setting, then startup selection: the chosen id goes to `CreateRenderer`, `Profile().requiredDevice` is checked before `Init`, and there is an explicit fallback with a diagnostic (A4.6 contract).
4. **Quality profiles** as per-renderer defaults over the feature set.
5. **Renderer-specific cooking.** A4.8 cooks per selected renderer, and packages carry only what the selected renderer needs.
6. **Production checkpoint** against A5.3, including AMD and Intel.
