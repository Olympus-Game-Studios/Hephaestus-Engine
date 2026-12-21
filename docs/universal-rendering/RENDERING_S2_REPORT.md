# Rendering S2 report: visibility and spatial acceleration

Measured 2026-12-20 on the working tree based on `ea15a53` (A1 + A2 + A3 + S1 + S2, uncommitted). Same machine as the earlier reports: RTX 4090, driver 621.47, i9-13900KF, Windows 11. Design: [RENDER_VISIBILITY_ARCHITECTURE.md](RENDER_VISIBILITY_ARCHITECTURE.md).

The S1 baseline is the S1 Release build kept unchanged (`build/s2-baseline-bin`).

## Summary

The main camera view is now frustum culled from `RenderScene` records through a per-view result, using a BVH owned by the render scene.
- **Draws.** With nothing on screen in a 25,000-object grid, main-pass draws go from 25,009 to 9. CPU record time falls 23% (12.4 → 9.5 ms) with the sun shadow and 94% (3.84 → 0.24 ms) without it.
- **Why the reduction is modest with shadows.** The four shadow cascades still draw every object, and that is S4's job. Expect no gain at full visibility, which is S3's job; none was observed and none was lost.
- **Query cost.** Spatial queries cost ≤ 0.1 ms at 50,000 objects, against 0.34–0.66 ms for the linear reference. Per-frame index maintenance with thousands of moving bodies costs about 0.013 ms.
- **Image parity, culling on vs off.** Identical wherever the existing 1,024-slot material limit is not hit:
  - every scene under 1,024 objects;
  - transparency;
  - orthographic views;
  - animated characters in Play;
  - the FPS plugin's real map.
- **Scenes that exceed the material limit** differ because culling frees material slots, so visible objects get their authored materials instead of the overflow fallback. Material-free copies of those scenes are pixel-identical on vs off, including a 40-step camera sweep, after fixing a pre-existing difference in the overflow fallback material. The one exception is 30 pixels (≤ 2 LSB) on an editor light icon in one orthographic view.
- **Validation.** 0 Vulkan validation messages and 0 render-scene verify differences everywhere. A genuine Development package (Debug player) and a Release package run clean.

## What changed

| Change | Where |
|---|---|
| AABB helpers, `Frustum` (double-precision extraction, precision-scaled tolerance), `RenderVisibilitySet`, `QueryVisibility`, `RenderSpatialIndex` (static BVH + list + fallback list), `SkinBounds` | `engine/Render/RenderVisibility.h/.cpp` (new) |
| Render-scene records carry conservative `worldBounds` and `boundsUnknown`; bounds from a `RenderMeshBoundsSource`; the spatial index is updated in `Synchronize` and cleared in `Reset` | `engine/Render/RenderScene.h/.cpp` |
| Mesh library implements the bounds source, builds per-bone skin bounds at upload, and bumps a revision whenever geometry behind a handle changes | `EngineFrameRenderer.h/.cpp`, `engine/Assets/MeshAsset.h` |
| Main pass and ID pass skip culled records (culled records still warm their textures); visibility mode, query and counters per frame | `EngineFrameRenderer.cpp` |
| Hosts pass the renderer as bounds source | `QtEditorEngine.cpp`, `GameMain.cpp` |
| Diagnostics: `visibility` block in frame samples and profiles; MCP `renderer.set_visibility`; `HEPHAESTUS_VISIBILITY`; viewport overlay shows visible/eligible | `RenderProfiling.h`, `RendererDiagnostics.cpp`, `AutomationBackend.h`, `ViewportAutomation.cpp`, `PackagedAutomation.cpp`, `EditorMainWindow.cpp` |
| `viewport.set_camera` accepts `projection` and `orthoHalfExtent` (to validate orthographic culling in the real editor) | `ViewportAutomation.cpp`, `EditorMainWindow.cpp` |
| **Fix:** the slot-0 fallback material used past the 1,024 material slots left `specular`, `reflectionStrength` and `opacity` at 0; it now matches the default material | `EngineFrameRenderer.cpp` |
| **Fix:** Development packaging found no Debug player in multi-config build trees (`build/<preset>/Release` tools, `build/<preset>/Debug` player) and fell back to Release; the locator now probes the sibling configuration folder | `engine/Build/RuntimeLocator.cpp`, `RuntimeLocatorTests.cpp` |
| Benchmarks: `Bench_Vis_<N>` (400–50k), `Bench_VisNoShadow_25000`, `Bench_Outdoor_<N>`, `Bench_Indoor_<N>`, `Bench_Transparent`, with all/half/tenth/none waypoints | `tools/rendering_baseline.py` |
| Tests | `engine/Tests/RenderVisibilityTests.cpp` (new), `RuntimeLocatorTests.cpp` |

## Baseline audit (before S2)

| Topic | Finding |
|---|---|
| Bounds | `MeshRendererComponent::localBounds` defaults to a unit cube, is serialized, and is not updated when the runtime or Lua assign a mesh handle; the builtin fallback for a missing mesh can differ in size. Not safe for culling. `MeshGPU::bounds` (from the vertices) is reliable and was already used by local-light shadow culling. |
| Skinned bounds | None. Shaders compute `model × Σ wᵢ Bᵢ × v`, palettes padded to 128 with identity; no pose → upload palette; no bone set → unskinned. |
| Particles | GPU-simulated and drawn separately; not render-scene records. Left unculled. |
| Camera | Column-major, Vulkan clip (0 ≤ z ≤ w, Y flipped); editor near 0.1 / far 10,000; orthographic via half extent. The ID pass uses the same camera. |
| Sync | One `RenderScene::Synchronize` per frame per host, before `RenderFrame`; records change-detected by polling. |
| Submission | Every eligible record went to every pass. The 4 sun cascades draw each object 4 times, so main-pass draws are about a fifth of all draws (Vis_25000: 25,009 main of 125,009). |

## Benchmarks

Editor, IMMEDIATE present, maximized viewport (2907×1347). Each waypoint is 60 warm-up frames then 300 measured frames. Results are the median of per-run medians over 3 runs (S1 baseline, linear, spatial) or 1 run (off). Play rows are entered Play on the mixed workloads. Raw data: `build/rendering-baseline/s2/` (`s1base-*`, `s2linear-*`, `s2spatial-*`, `s2off-1`, `compare.md`).

### CPU frame / record / GPU frame (ms) and total draws

| Scene | View | S1 baseline | S2 off | S2 linear | S2 spatial | Visible / eligible |
|---|---|---|---|---|---|---|
| Vis_400 | all | 0.35 / 0.21 / 0.14, 2009 | 0.36 / 0.20 / 0.14, 2009 | 0.33 / 0.21 / 0.14, 2009 | 0.35 / 0.21 / 0.14, 2009 | 400 / 400 |
| Vis_400 | none | 0.30 / 0.20 / 0.11, 2009 | 0.33 / 0.20 / 0.11, 2009 | 0.32 / 0.16 / 0.11, 1609 | 0.30 / 0.15 / 0.11, 1609 | 0 / 400 |
| Vis_1000 | tenth | 0.57 / 0.53 / 0.25, 5009 | 0.51 / 0.47 / 0.25, 5009 | 0.44 / 0.38 / 0.24, 4137 | 0.43 / 0.39 / 0.24, 4137 | 128 / 1000 |
| Vis_5000 | half | 2.72 / 2.66 / 0.95, 25009 | 2.68 / 2.62 / 0.94, 25009 | 2.50 / 2.39 / 0.87, 22879 | 2.45 / 2.38 / 0.85, 22879 | 2870 / 5000 |
| Vis_5000 | tenth | 2.72 / 2.66 / 0.98, 25009 | 2.69 / 2.63 / 0.96, 25009 | 1.96 / 1.87 / 0.83, 20668 | 1.95 / 1.89 / 0.83, 20668 | 659 / 5000 |
| Vis_10000 | all | 5.15 / 5.08 / 1.97, 50009 | 5.02 / 4.94 / 1.95, 50009 | 5.15 / 4.96 / 1.77, 50009 | 5.06 / 4.97 / 1.78, 50009 | 10000 / 10000 |
| Vis_10000 | none | 5.13 / 5.06 / 1.97, 50009 | 5.00 / 4.92 / 1.95, 50009 | 3.64 / 3.53 / 1.46, 40009 | 3.65 / 3.58 / 1.45, 40009 | 0 / 10000 |
| Vis_25000 | all | 12.98 / 12.87 / 6.83, 125009 | 12.53 / 12.42 / 4.91, 125009 | 13.02 / 12.57 / 5.14, 125009 | 12.73 / 12.57 / 4.99, 125009 | 25000 / 25000 |
| Vis_25000 | half | 13.04 / 12.94 / 6.75, 125009 | 12.50 / 12.39 / 4.99, 125009 | 11.72 / 11.36 / 6.02, 114197 | 11.52 / 11.36 / 4.59, 114197 | 14188 / 25000 |
| Vis_25000 | tenth | 13.05 / 12.94 / 6.85, 125009 | 12.55 / 12.44 / 4.90, 125009 | 10.49 / 10.20 / 5.24, 103236 | 10.30 / 10.18 / 4.20, 103236 | 3227 / 25000 |
| **Vis_25000** | **none** | 12.98 / 12.87 / 6.57, 125009 | 12.47 / 12.36 / 4.90, 125009 | 9.66 / 9.42 / 4.94, 100009 | **9.65 / 9.54 / 3.95, 100009** | 0 / 25000 |
| Vis_50000 | all | 28.94 / 28.81 / 16.18, 250009 | 28.66 / 28.53 / 15.89, 250009 | 29.97 / 29.09 / 16.97, 250009 | 28.81 / 28.58 / 16.18, 250009 | 50000 / 50000 |
| Vis_50000 | tenth | 29.06 / 28.94 / 16.07, 250009 | 28.68 / 28.55 / 15.94, 250009 | 24.35 / 23.79 / 13.43, 206299 | 23.78 / 23.60 / 13.14, 206299 | 6290 / 50000 |
| Vis_50000 | none | 28.98 / 28.85 / 15.74, 250009 | 28.73 / 28.60 / 15.68, 250009 | 23.21 / 22.65 / 12.87, 200009 | 22.73 / 22.60 / 12.70, 200009 | 0 / 50000 |
| VisNoShadow_25000 | half | 4.19 / 4.10 / 2.15, 25009 | 3.95 / 3.83 / 2.02, 25009 | 2.79 / 2.43 / 1.36, 14197 | 2.62 / 2.47 / 1.34, 14197 | 14188 / 25000 |
| VisNoShadow_25000 | tenth | 4.18 / 4.09 / 2.15, 25009 | 3.95 / 3.85 / 2.00, 25009 | 1.29 / 1.01 / 0.51, 3236 | 1.16 / 1.05 / 0.43, 3236 | 3227 / 25000 |
| **VisNoShadow_25000** | **none** | 4.17 / 4.07 / 2.15, 25009 | 3.94 / 3.84 / 1.99, 25009 | 0.47 / 0.24 / 0.21, 9 | **0.32 / 0.24 / 0.21, 9** | 0 / 25000 |
| Outdoor_10000 | eye | 5.60 / 5.54 / 2.26, 50009 | 5.39 / 5.31 / 2.13, 50009 | 4.79 / 4.60 / 1.48, 43099 | 4.72 / 4.62 / 1.51, 43099 | 3090 / 10000 |
| Outdoor_50000 | eye | 28.99 / 28.87 / 12.59, 250009 | 27.55 / 27.42 / 13.90, 250009 | 26.01 / 25.17 / 10.55, 215130 | 24.75 / 24.56 / 9.86, 215130 | 15121 / 50000 |
| Outdoor_50000 | overview | 28.77 / 28.64 / 11.35, 250009 | 28.28 / 28.15 / 11.61, 250009 | 29.45 / 28.63 / 12.03, 250009 | 28.77 / 28.50 / 11.43, 250009 | 50000 / 50000 |
| Indoor_5000 | room | 3.09 / 3.03 / 1.06, 28134 | 3.01 / 2.95 / 1.05, 28134 | 2.85 / 2.74 / 1.01, 25903 | 2.80 / 2.73 / 1.01, 25903 | 3394 / 5625 |
| Indoor_25000 | room | 13.19 / 13.08 / 6.12, 128009 | 12.87 / 12.75 / 6.26, 128009 | 12.10 / 11.74 / 6.04, 117804 | 11.97 / 11.82 / 6.04, 117804 | 15395 / 25600 |
| Indoor_25000 | overview | 13.16 / 13.06 / 4.59, 128009 | 12.83 / 12.71 / 4.60, 128009 | 13.23 / 12.82 / 4.66, 128009 | 12.97 / 12.81 / 4.59, 128009 | 25600 / 25600 |
| Static | 0 | 0.43 / 0.24 / 0.20, 2014 | 0.45 / 0.23 / 0.21, 2014 | 0.45 / 0.23 / 0.21, 1962 | 0.44 / 0.23 / 0.21, 1962 | 349 / 401 |
| Animated (editor) | 0 | 0.79 / 0.16 / 0.58, 1454 | 0.80 / 0.16 / 0.58, 1454 | 0.79 / 0.16 / 0.58, 1454 | 0.78 / 0.16 / 0.58, 1454 | 273 / 273 |
| Mixed_5000 | Play | 2.95 / 2.89 / 1.13, 24802 | 2.94 / 2.87 / 1.14, 24802 | 2.61 / 2.51 / 1.05, 21982 | 2.56 / 2.48 / 1.05, 21983 | 2136 / 4955 |
| Mixed_25000 | Play | 13.83 / 13.72 / 9.90, 124002 | 13.32 / 13.19 / 9.53, 124002 | 11.75 / 11.42 / 8.38, 107332 | 11.66 / 11.48 / 8.36, 107332 | 8105 / 24775 |
| Animated | Play | 0.52 / 0.18 / 0.56, 1447 | 0.40 / 0.18 / 0.56, 1447 | 0.43 / 0.17 / 0.56, 1447 | 0.44 / 0.18 / 0.56, 1447 | 273 / 273 |

All waypoints are in `compare.md`. Notes:
- **S2 off and the S1 baseline agree within run-to-run noise** (S2 off is 2–4% lower on large scenes; both draw the same lists). So the S2 code adds no cost when culling is disabled.
- **At full visibility, spatial matches off within noise.** Linear is up to 1 ms slower on CPU frame at 50k (query 0.62 ms plus cache effects), which is why spatial is the default.
- **Draws reduce only by the main-pass share.** The four sun cascades draw every object regardless (S4). Without the sun shadow, draws follow visibility exactly.
- **GPU time follows the main-pass draw count.** GPU noise on Vis_25000 is large in the S1 baseline (6.6–6.9 ms against 4.9 ms in S2 off for identical work), so compare GPU within the S2 columns.

### Visibility query and index (editor, median per frame)

| Scene, view | Linear query ms (boxes) | Spatial query ms (boxes) | Index update ms | Index memory |
|---|---|---|---|---|
| Vis_25000 half | 0.249 (25,000) | 0.045 (1,084) | 0.0001 | 2.0 MB |
| Vis_50000 all | 0.620 (50,000) | 0.095 (1) | 0.0001 | 4.1 MB |
| Vis_50000 none | 0.342 (50,000) | 0.001 (7) | 0.0001 | 4.1 MB |
| Outdoor_50000 eye | 0.662 (50,000) | 0.060 (1,653) | 0.0001 | 4.1 MB |
| Indoor_25000 room | 0.253 (25,600) | 0.053 (1,535) | 0.0001 | 2.1 MB |
| Mixed_25000 Play (3,775 moving records in the list) | 0.211, p99 0.361 | 0.066, p99 0.080 | 0.013 | 2.1 MB |
| Animated Play (272 animated characters) | 0.003 | 0.003 | 0.0002 | 0.2 MB |

About 85 bytes per object: entries, nodes and per-slot state. The per-view result adds 4 bytes per slot.

**Unit benchmark** (`HEPHAESTUS_VISIBILITY_BENCH=1 RenderVisibilityTests`, random boxes, single thread; `microbench.csv`):

| Objects | Linear ms all / half / tenth / none | Spatial ms all / half / tenth / none | Full rebuild ms | Index KiB |
|---|---|---|---|---|
| 1,000 | 0.012 / 0.009 / 0.006 / 0.004 | 0.001 / 0.002 / 0.002 / 0.000 | 0.12 | 85 |
| 10,000 | 0.117 / 0.095 / 0.060 / 0.040 | 0.007 / 0.012 / 0.007 / 0.000 | 1.47 | 792 |
| 50,000 | 0.865 / 0.485 / 0.308 / 0.224 | 0.051 / 0.040 / 0.022 / 0.000 | 7.96 | 3,979 |

A full rebuild happens:
- at scene activation, where it is part of the first sync;
- when settled list records plus disabled tree entries reach one eighth of the live objects.

The measured workloads never rebuilt during steady frames: `spatialBuildMs` median 0 in every editor and Play row.

### Activation

Scene open (ms, median of 3; S1 baseline → S2 spatial): Vis_25000 228 → 215, Vis_50000 447 → 440, Outdoor_50000 454 → 425, Indoor_25000 232 → 221. That is within noise, so computing bounds and building the index in the first sync adds no measurable time to activation. Process peak memory was not measured separately in S2; the index adds 2–4 MB at 25–50k objects.

## Tests

| Test | Covers |
|---|---|
| `RenderVisibility` (new) | Frustum construction (perspective, orthographic, degenerate → culls nothing). Boundaries: touching planes, near plane, box containing the camera, huge boxes, far plane at a 10⁵ near/far ratio, a camera 58 km from the origin. Transformed bounds against random points under rotation and nonuniform scale. Skinned bounds against every vertex over 100 random arm poses (limbs leave the bind box), partial palettes, weights below 1 (origin), invalid weights and joints. Bounds from the mesh source with wrong authored bounds, invalid bounds → fallback visible, no-geometry handle, hot reload via revision. Skinned records with poses. Record identity across slot reuse (generation), removal, moves, scene switch and `Reset`. **Randomized equivalence:** 3,000 objects, 60 syncs of motion, rotation, scaling and churn, 240 perspective and orthographic cameras; spatial equals linear on every query, `Validate()` after every sync, and a clip-space check that no object with a visible corner or centre is culled |
| `RuntimeLocator` | Development finds the Debug player beside multi-config Release tools without a fallback warning; Release still uses Release |
| Full suite | **84/84 pass in Release and in Debug** on the final code |

The randomized test found a real false negative during development. Near 1,000 m with a near plane of 0.05, the float projection fixes the far plane only to about ±1 unit. The original fixed tolerance culled two objects that the clip-space reference kept. The frustum now carries per-plane tolerances derived from the magnitude of the terms combined into each plane (see the design document), and the test passes with 0 misses.

## Image parity: culling on vs off

Method:
- Real editor (Release), under `VK_LAYER_KHRONOS_validation` (errors and warnings to file) and `HEPHAESTUS_RENDER_SCENE_VERIFY=1`.
- For each waypoint, capture with visibility off, spatial and linear at the same camera and frame state, then compare decoded pixels.
- Orthographic: a top view (half extent 20 m) per scene.
- Animated characters and gameplay: stepped Play with realtime off, so off and on render the same simulation frame.

| Scenes and views | Result |
|---|---|
| Vis_400 (all, half, tenth, none, ortho), Transparent (inside, edge, ortho), Static, Lighting (2 waypoints + ortho each), Vis_5000 all/half/none, Indoor_5000 room/corner/overview, Outdoor_10000 edge/overview, VisNoShadow_25000 all/half/none | **pixel-identical**, spatial and linear |
| Animated in Play (273 skinned characters, 3 stepped frames) | **pixel-identical** |
| Real project: the Hephaestus FPS plugin's `FPSVerification` map (Lua gameplay, physics, character controller, plugin assets), EnvironmentReflectionTest, MultiMaterialRuntimeTest, perspective and ortho, plus FPSVerification in stepped Play | **pixel-identical** |
| Probe GI with ray-query probe updates (Static_GI, Lighting_GI) | off vs spatial max 3–4 LSB on 0.001–0.015% of pixels, the same as **off vs off** captured 6 s apart (max 3–8): temporal probe noise, not culling |
| Vis_5000 tenth/ortho, Indoor_5000 ortho, Outdoor_10000 eye/ortho, VisNoShadow_25000 tenth/ortho, and the 40-step camera sweep through Outdoor_10000 | differ (max 77–142). See below. |

**Investigation of the differences.** Every differing view has more than 1,024 main-pass draws that use `Material` components, and the renderer has 1,024 material slots per frame (pre-existing).
- **Culling off:** the frame overflows, and later draws fall back to slot 0, so most objects render in the default grey.
- **Culling on:** only visible objects take slots, so they show their authored colours.

The captures show exactly that: the same geometry and shadows, with grey in the off capture and coloured objects in the on capture. Culling makes these frames more correct.

To check culling without this effect, the four scenes were copied without `Material` components and compared again, including a 40-step camera sweep through Outdoor_10000 (walking and turning across the scene so objects enter and leave at every frustum edge):
- **First run:** large differences gone. Remaining differences were at most 3–9 LSB on under 0.2% of pixels, only on lit faces of visible objects, growing in draw order.
- **Cause:** the slot-0 fallback material left `specular`, `reflectionStrength` and `opacity` at 0, while the default for unmaterialed draws sets 0.5, 1 and 1. Overflowed draws, which happen only with culling off at this size, shaded slightly darker. Fixed (one-line field initialization).
- **After the fix:** every material-free view is **pixel-identical** with culling on and off (spatial and linear), and so are **all 40 sweep steps**. That covers Vis_5000 all/half/tenth/none/ortho, Indoor_5000 room/corner/overview/ortho, Outdoor_10000 eye/edge/overview, and VisNoShadow_25000 all/half/tenth/none/ortho.
- **One residual:** Outdoor_10000 ortho differs in 30 pixels by at most 2 LSB, all on the editor's sun-light icon (a 2D billboard overlay) at the scene origin. The geometry under it is identical. The cause was not found; no culled record can draw there, and the icon is not a render-scene record.

**Flicker.** All 40 steps of the material-free sweep are pixel-identical with culling on and off, so no object pops in or out at a frustum edge. The randomized unit test is the exhaustive check for false negatives.

## Editor and package validation

| Check | Result |
|---|---|
| All editor sessions above (11 benchmark scenes, 4 material-free scenes, sweeps, GI, picking, switching, real project) | **0 validation messages, 0 verify differences, 0 fatal log lines** |
| Picking (ID pass skips culled records): 12 real mouse clicks over Bench_Static with culling spatial and off | same selection at every point (10 hits, 2 background) |
| Scene switching: Vis_25000 ↔ Empty, 8 cycles with culling on | 25,000 records loaded / 0 after every unload; render-scene memory returns to 11 KB; index cleared (`Reset` releases it); created − destroyed = live |
| Repeated Play (5 cycles each) on FPSVerification, EnvironmentReflectionTest, MultiMaterialRuntimeTest and Animated, culling on | capture after the cycles **pixel-identical** to before; no mesh re-uploads (5 → 5, 7 → 7) |
| Hot reload: MCP `asset.import_pack`, an entity showing the model, then `asset.reimport_pack` from a different source | the model changes in place; one mesh upload (8 → 9); the bounds revision forces new bounds, and the object stays visible. The editor then waited on its "save changes?" prompt for the unsaved test scene and was closed by the script (not a hang) |
| Orthographic | covered by the parity table (all scenes) and unit tests |
| **Development package** (`HephaestusBuild --config Development`) of a benchmark project copy (Static, Animated, Lighting, Transparent, Mixed_5000, Vis_25000, Outdoor_10000) | **genuine Development package**: no `BUILD_RUNTIME_RELEASE_FALLBACK`. The packaged player is byte-identical to `Debug/HephaestusGame.exe`. Each scene ran 20 s under validation and verify: **exit code 0, 0 validation messages, 0 verify differences, no fatal lines**. Before the locator fix the same command fell back to the Release player, as in S1 |
| Release package, same scenes | exit code 0, 0 validation messages, 0 verify differences. The stats log confirms culling in the packaged runtime: 104,652 draws on Vis_25000 at its startup camera against 125,009 unculled |
| Debug and Release builds | both build; 84/84 tests in each |

Both packages were rebuilt from the final binaries (after the fallback-material fix) and re-run with the same results.

## Consumers

| Consumer | Camera-culled | Why |
|---|---|---|
| Main opaque and masked geometry | yes | |
| Transparent geometry | yes; sorting and blending unchanged (culled draws are not queued) | |
| Editor ID / picking pass | yes | a culled object has no pixels to pick |
| Selection outlines | no | screen-space expansion of selected objects; few draws |
| View models, draw-over-world objects | no | drawn with a rebased camera |
| Sun and local-light shadows | no | S4 (casters outside the view cast into it) |
| Probe GI capture, ray-tracing TLAS, probe baking | no | need off-screen geometry |
| Environment, sky, particles, gizmos | no | not render-scene mesh records |

## Diagnostics

The `visibility` block of `renderer.profile` and `renderer.get_stats` reports:
- mode, candidates, eligible, visible, culled, fallback and boxes tested;
- query, index update and rebuild ms;
- tree and list object counts and index memory;
- main-pass draws and triangles, and the same before culling.

Other surfaces:
- MCP `renderer.set_visibility` switches off, linear or spatial in the editor and the Development runtime.
- `HEPHAESTUS_VISIBILITY` sets the startup mode.
- The viewport stats overlay shows `Visible n/m`.

A bounds visualization was not added: there is no general debug-line pass, and adding one is not cheap. Per-object visibility is available through the counters, and the parity captures cover correctness.

## Deferred S1 findings

Each now has its own roadmap milestone (L1–L7 in [RENDERING_IMPLEMENTATION_ROADMAP.md](RENDERING_IMPLEMENTATION_ROADMAP.md)). None was needed for visibility:

| Finding (S1) | Milestone |
|---|---|
| Mesh handles have no generation | L1 generational mesh handles |
| Static meshes are never released (append-only library) | L2 reference-counted residency |
| Runtime mesh handles live in `MeshRendererComponent` | L3 mesh handles out of the ECS |
| Unique assets import serially | L4 parallel import |
| One upload submit and `vkQueueWaitIdle` per mesh | L5 batched uploads |
| First Play frame creates every physics body | L6 spread first-Play physics |
| Undo snapshots the whole scene | L7 incremental undo |

S2 relies on the mesh library's revision counter instead of handle generations. Any change behind a handle bumps the revision and forces a bounds refresh, and a stale revision at draw time disables culling for that frame.

## Limitations

- Only the main camera view uses visibility. Editor previews draw single objects, and the API supports more views when the editor gets multiple viewports.
- Shadows are not culled (S4). With the sun shadow on, culling saves only the main pass's share (about one fifth of draws).
- The 1,024 material-slot limit per frame remains (pre-existing). Culling makes it hit later, not never. Scenes with more visible materialed draws still fall back to the default material for the overflow.
- Moving and animated records stay in the linear list while they move (3,775 in Mixed_25000 Play, all 272 characters in Animated). Measured cost is small (0.066 ms), but a scene with tens of thousands of simultaneously moving objects would test them linearly every frame.
- Particles are not culled.
- Peak process memory was not separately measured; the index is 2–4 MB at 25–50k objects.
- GPU-time comparisons against the S1 baseline are noisy on Vis_25000 (see above).

## S3 recommendations

1. At full visibility the remaining CPU cost is per-draw recording: 28.6 ms for 250,009 draws at Vis_50000, about 0.11 µs per draw. Instancing and sorting visible lists (S3) target exactly this; visibility queries are no longer a cost.
2. S4 should reuse `QueryVisibility` with per-cascade and per-light frusta. It will remove the largest share of draws in shadowed scenes.
3. Raise or restructure the material-slot limit (a storage buffer indexed per draw) before or with S3 instancing, which needs per-instance material indices anyway.
