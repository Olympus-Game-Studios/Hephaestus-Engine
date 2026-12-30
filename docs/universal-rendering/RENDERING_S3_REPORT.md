# Rendering S3 report: instancing and draw batching

Measured 2026-12-20 on the working tree based on `ea15a53` (A1 + A2 + A3 + S1 + S2 + S3, uncommitted). Same machine as the earlier reports: RTX 4090, driver 621.47, i9-13900KF, Windows 11. Design: [RENDER_INSTANCING_ARCHITECTURE.md](RENDER_INSTANCING_ARCHITECTURE.md).

No S2 editor binary was kept, so the S2 numbers are the recorded S2 benchmark runs (`build/rendering-baseline/s2/s2spatial-1..3`), captured with the same driver, scenes, cameras, frame counts and settings (spatial visibility, `IMMEDIATE` present). To check that the machine had not drifted since then, the unchanged S1 build (`build/s2-baseline-bin`) was rerun. It matches the recorded S1 numbers within 4.3% on every view above 2 ms (Vis_50000 all: 28.94 recorded, 28.38 rerun). Sub-millisecond views vary by up to 13%, plus one Static outlier at 45%.

## Summary

Compatible draws are now merged automatically into instanced draws in the main opaque, alpha-tested, shadow, probe sun-map and picking passes. The material table is deduplicated and grows, so frames with more than 1,024 materials no longer fall back to grey.

| Measure | S2 | S3 | Change |
|---|---|---|---|
| Vis_50000, everything visible: CPU frame / GPU frame | 28.81 / 16.18 ms | 14.04 / 7.36 ms | −51% / −55% |
| Vis_50000 draws (all passes) / CPU recording | 250,009 / 28.58 ms | 117 / 0.25 ms | −99.95% / −99% |
| Vis_25000, everything visible: CPU frame | 12.73 ms | 5.30 ms | −58% |
| Indoor_25000 corner: CPU frame | 12.97 ms | 5.68 ms | −56% |
| Outdoor_50000 edge (18,679 distinct materials): CPU frame | 28.56 ms | 19.19 ms | −33% |
| Mixed_25000 in Play: CPU / GPU frame | 11.66 / 8.36 ms | 3.92 / 3.93 ms | −66% / −53% |
| Small and unique-mesh scenes (Static, Lighting, Animated, Unique_10–1000) | | | unchanged (±0.02 ms) |
| Instanced vs non-instanced output | | | pixel-identical in every non-probe capture |
| More than 1,024 materials in a frame | excess drawn grey, not reported | drawn correctly; capacity grows; overflow counted and logged | fixed |

The cost moved from command recording to building the draw lists before recording (“prepare”). At 50,000 visible objects that is 13.7 ms against 28.6 ms of recording before. It is now the largest CPU cost at full visibility; see [remaining costs](#remaining-costs).

## What changed

| Area | Change | Files |
|---|---|---|
| Batching core (GPU-free) | `RenderInstanceRow`, `DrawBatchKey`, `DrawBatcher`, `RenderMaterialTable`, `InstanceRowTracker`, `FlatIndexMap` | `engine/Render/RenderBatching.h/.cpp` |
| Instance data | Set 0 bindings 7 (rows) and 8 (stream), per swapchain image, persistently mapped, grow by doubling | `EngineFrameRenderer`, `VulkanPipeline.cpp`, `shaders/instance_common.glsl` |
| Shaders | Model and picking ID from the row; push constant is a layer transform (main) or light matrix (shadows) | `triangle(_skinned).vert`, `shadowmap*.vert/.frag`, `entityid*.vert/.frag` |
| Frame flow | All passes prepared in `prepareDrawLists` before recording; `uploadDrawLists` writes changed rows, stream and materials; passes replay batches | `EngineFrameRenderer.cpp/.h` |
| Material table | Dynamic UBO kept (material shader interface unchanged); entries deduplicated by value; grows; overflow counted and logged | same |
| Diagnostics | `instancing` section in `renderer.profile`, `renderer.get_stats`, per-frame JSON; overlay “Instances N in M” | `RenderProfiling.h`, `RendererDiagnostics.cpp`, `EditorMainWindow.cpp` |
| Toggle | `renderer.set_instancing` (editor and packaged runtime), `HEPHAESTUS_INSTANCING=0` | `ViewportAutomation.cpp`, `AutomationBackend.h`, `PackagedAutomation.cpp` |
| Tests and benchmarks | `RenderBatching` test; `Bench_Materials_2000/5000` scenes in the generator | `engine/Tests/RenderBatchingTests.cpp`, `tools/rendering_baseline.py` |

No scene, component, serializer or plugin API change.

## Baseline audit (before S3)

| Topic | Finding |
|---|---|
| Vertex and index buffers | One `MeshGPU` per mesh handle, with submesh ranges. Bound per draw only when they changed. |
| Instance representation | None. Every visible record drew each submesh with its own `vkCmdDrawIndexed(…, 1 instance)`. |
| Per-object transform and picking ID | Push constants per draw: `mat4 model` for main and shadow draws, `model + entityId` for picking. |
| Materials | One dynamic uniform buffer of exactly 1,024 `MaterialUBO` slots per image (`kMaxMaterialsPerFrame`). Each draw took the next slot and wrote its data, even for identical materials. From draw 1,025 on, every draw used slot 0 (the default grey). S2 reported this in its parity investigation; nothing reported it at runtime. |
| Descriptor binding | Set 0 rebound per draw with a new dynamic offset; probe set 2 per pipeline layout; skinned bone palette as a per-character set. |
| Pipelines | Chosen per draw from culling mode, wireframe, skinning, blend mode and material-graph programs; binds skipped when unchanged. |
| Skinning | Bone palette per character in its own descriptor set. |
| Transparent | Sorted far to near and drawn one at a time. |
| Shadows | Directional: each of 4 cascades re-walked every caster and drew it again (no culling; S4). Local: casters within range per light job. Masked shadows pushed the model and alpha-test values per draw. |
| Picking | Separate ID pass when a pick is pending, per-draw push of model and ID. |
| CPU cost | About 0.11 µs per draw to record (S2), so 28.6 ms for 250,009 draws at Vis_50000; 4 of every 5 draws were shadow cascades. |
| Unnecessary work | Identical materials written once per draw; cascades re-collecting the same casters; the model matrix pushed per draw although almost all objects were static. |

## Benchmarks

Editor, Release, `IMMEDIATE` present, 300 profiled frames after 60 warm-up frames per view, median of per-run medians (S2: 3 runs, S3 on: 3 runs, S3 off: 2 runs). “Prepare” is the S3 draw-list build and upload, which runs before recording and is included in the CPU frame. Draws count every pass.

| Scene | View | S2 CPU / record / GPU ms, draws | S3 off CPU / record / GPU ms, draws | S3 on CPU / record / GPU ms, draws | CPU vs S2 | S3 prepare ms |
|---|---|---|---|---|---|---|
| Vis_400 | all | 0.35 / 0.21 / 0.14, 2,009 | 0.35 / 0.07 / 0.14, 2,009 | 0.34 / 0.02 / 0.13, 117 | -2% | 0.08 |
| Vis_400 | half | 0.35 / 0.18 / 0.13, 1,849 | 0.35 / 0.06 / 0.13, 1,849 | 0.33 / 0.02 / 0.12, 117 | -4% | 0.06 |
| Vis_400 | tenth | 0.36 / 0.16 / 0.15, 1,661 | 0.35 / 0.05 / 0.14, 1,661 | 0.34 / 0.02 / 0.14, 67 | -7% | 0.04 |
| Vis_400 | none | 0.30 / 0.15 / 0.11, 1,609 | 0.31 / 0.05 / 0.10, 1,609 | 0.31 / 0.02 / 0.09, 17 | +2% | 0.03 |
| Vis_1000 | all | 0.55 / 0.50 / 0.24, 5,009 | 0.38 / 0.13 / 0.23, 5,009 | 0.39 / 0.03 / 0.22, 117 | -29% | 0.19 |
| Vis_1000 | half | 0.49 / 0.44 / 0.22, 4,561 | 0.32 / 0.12 / 0.21, 4,561 | 0.37 / 0.03 / 0.20, 117 | -25% | 0.13 |
| Vis_1000 | tenth | 0.43 / 0.39 / 0.24, 4,137 | 0.41 / 0.11 / 0.23, 4,137 | 0.40 / 0.03 / 0.22, 85 | -9% | 0.08 |
| Vis_1000 | none | 0.44 / 0.39 / 0.19, 4,009 | 0.35 / 0.11 / 0.18, 4,009 | 0.34 / 0.02 / 0.16, 17 | -23% | 0.06 |
| Vis_5000 | all | 2.69 / 2.62 / 0.90, 25,009 | 1.49 / 0.49 / 0.84, 25,009 | 0.99 / 0.04 / 0.78, 117 | -63% | 0.92 |
| Vis_5000 | half | 2.45 / 2.38 / 0.85, 22,879 | 1.21 / 0.47 / 0.78, 22,879 | 0.75 / 0.04 / 0.72, 117 | -69% | 0.66 |
| Vis_5000 | tenth | 1.95 / 1.89 / 0.83, 20,668 | 0.92 / 0.47 / 0.78, 20,668 | 0.67 / 0.04 / 0.73, 117 | -66% | 0.40 |
| Vis_5000 | none | 1.85 / 1.79 / 0.73, 20,009 | 0.81 / 0.45 / 0.68, 20,009 | 0.56 / 0.03 / 0.63, 17 | -70% | 0.31 |
| Vis_10000 | all | 5.06 / 4.97 / 1.78, 50,009 | 2.93 / 0.95 / 1.62, 50,009 | 1.92 / 0.06 / 1.49, 117 | -62% | 1.81 |
| Vis_10000 | half | 4.60 / 4.51 / 1.79, 45,709 | 2.33 / 0.87 / 1.48, 45,709 | 1.44 / 0.06 / 1.38, 117 | -69% | 1.34 |
| Vis_10000 | tenth | 4.12 / 4.04 / 1.64, 41,309 | 1.74 / 0.83 / 1.41, 41,309 | 0.93 / 0.05 / 1.50, 69 | -77% | 0.81 |
| Vis_10000 | none | 3.65 / 3.58 / 1.45, 40,009 | 1.54 / 0.80 / 1.32, 40,009 | 0.75 / 0.05 / 1.42, 17 | -79% | 0.64 |
| Vis_25000 | all | 12.73 / 12.57 / 4.99, 125,009 | 8.01 / 2.36 / 4.00, 125,009 | 5.30 / 0.12 / 3.68, 117 | -58% | 5.08 |
| Vis_25000 | half | 11.52 / 11.36 / 4.59, 114,197 | 6.34 / 2.16 / 3.66, 114,197 | 3.89 / 0.13 / 3.38, 117 | -66% | 3.69 |
| Vis_25000 | tenth | 10.30 / 10.18 / 4.20, 103,236 | 4.67 / 1.96 / 3.40, 103,236 | 2.59 / 0.12 / 3.17, 117 | -75% | 2.36 |
| Vis_25000 | none | 9.65 / 9.54 / 3.95, 100,009 | 4.07 / 1.88 / 3.23, 100,009 | 2.05 / 0.12 / 3.00, 17 | -79% | 1.85 |
| Vis_50000 | all | 28.81 / 28.58 / 16.18, 250,009 | 19.38 / 4.85 / 8.83, 250,009 | 14.04 / 0.25 / 7.36, 117 | -51% | 13.67 |
| Vis_50000 | half | 26.58 / 26.38 / 14.94, 228,505 | 14.82 / 4.39 / 7.38, 228,505 | 10.17 / 0.25 / 6.72, 117 | -62% | 9.82 |
| Vis_50000 | tenth | 23.78 / 23.60 / 13.14, 206,299 | 11.34 / 4.04 / 6.64, 206,299 | 6.97 / 0.23 / 6.17, 117 | -71% | 6.60 |
| Vis_50000 | none | 22.73 / 22.60 / 12.70, 200,009 | 9.82 / 3.85 / 6.42, 200,009 | 5.87 / 0.22 / 5.95, 17 | -74% | 5.54 |
| VisNoShadow_25000 | all | 4.05 / 3.91 / 2.08, 25,009 | 4.71 / 0.61 / 1.06, 25,009 | 4.00 / 0.11 / 0.92, 109 | -1% | 3.80 |
| VisNoShadow_25000 | half | 2.62 / 2.47 / 1.34, 14,197 | 2.85 / 0.38 / 0.96, 14,197 | 2.50 / 0.11 / 0.85, 109 | -4% | 2.30 |
| VisNoShadow_25000 | tenth | 1.16 / 1.05 / 0.43, 3,236 | 1.04 / 0.17 / 0.44, 3,236 | 0.98 / 0.11 / 0.42, 109 | -16% | 0.78 |
| VisNoShadow_25000 | none | 0.32 / 0.24 / 0.21, 9 | 0.41 / 0.10 / 0.21, 9 | 0.41 / 0.10 / 0.20, 9 | +26% | 0.24 |
| Outdoor_10000 | eye | 4.72 / 4.62 / 1.51, 43,099 | 2.18 / 0.84 / 1.27, 43,099 | 1.37 / 0.10 / 1.15, 1,207 | -71% | 1.22 |
| Outdoor_10000 | edge | 5.41 / 5.32 / 1.72, 50,009 | 3.49 / 1.01 / 1.39, 50,009 | 2.60 / 0.18 / 1.26, 3,759 | -52% | 2.35 |
| Outdoor_10000 | overview | 5.40 / 5.31 / 1.67, 50,009 | 3.53 / 1.02 / 1.42, 50,009 | 2.59 / 0.18 / 1.25, 3,759 | -52% | 2.35 |
| Outdoor_50000 | eye | 24.75 / 24.56 / 9.86, 215,130 | 14.19 / 4.23 / 8.51, 215,130 | 10.17 / 0.47 / 5.35, 5,718 | -59% | 9.51 |
| Outdoor_50000 | edge | 28.56 / 28.33 / 11.53, 250,009 | 23.26 / 5.02 / 12.97, 250,009 | 19.19 / 0.89 / 11.00, 18,694 | -33% | 18.19 |
| Outdoor_50000 | overview | 28.77 / 28.50 / 11.43, 250,009 | 23.40 / 5.04 / 12.97, 250,009 | 19.00 / 0.88 / 11.13, 18,694 | -34% | 17.98 |
| Indoor_5000 | room | 2.80 / 2.73 / 1.01, 25,903 | 1.39 / 0.52 / 0.92, 25,903 | 0.92 / 0.05 / 0.82, 219 | -67% | 0.82 |
| Indoor_5000 | corner | 3.03 / 2.96 / 1.07, 28,127 | 1.71 / 0.56 / 0.98, 28,127 | 1.17 / 0.05 / 0.88, 219 | -61% | 1.07 |
| Indoor_5000 | overview | 3.05 / 2.97 / 0.76, 28,134 | 1.69 / 0.55 / 0.64, 28,134 | 1.18 / 0.05 / 0.54, 219 | -61% | 1.08 |
| Indoor_25000 | room | 11.97 / 11.82 / 6.04, 117,804 | 6.75 / 2.23 / 2.98, 117,804 | 4.28 / 0.13 / 2.27, 219 | -64% | 4.04 |
| Indoor_25000 | corner | 12.97 / 12.81 / 6.65, 128,002 | 8.53 / 2.44 / 3.66, 128,002 | 5.68 / 0.13 / 2.69, 219 | -56% | 5.42 |
| Indoor_25000 | overview | 12.97 / 12.81 / 4.59, 128,009 | 8.53 / 2.45 / 4.48, 128,009 | 5.73 / 0.13 / 2.40, 219 | -56% | 5.49 |
| Static | 0 | 0.44 / 0.23 / 0.21, 1,962 | 0.44 / 0.07 / 0.21, 1,962 | 0.42 / 0.03 / 0.19, 118 | -5% | 0.09 |
| Static | 1 | 0.41 / 0.23 / 0.20, 1,938 | 0.41 / 0.07 / 0.19, 1,938 | 0.41 / 0.02 / 0.19, 108 | -1% | 0.09 |
| Lighting | 0 | 0.56 / 0.47 / 0.35, 2,694 | 0.60 / 0.09 / 0.35, 2,694 | 0.57 / 0.03 / 0.36, 178 | +1% | 0.44 |
| Lighting | 1 | 0.65 / 0.46 / 0.42, 2,687 | 0.64 / 0.08 / 0.42, 2,687 | 0.65 / 0.03 / 0.42, 177 | -0% | 0.43 |
| Animated | 0 | 0.78 / 0.16 / 0.58, 1,454 | 0.78 / 0.07 / 0.58, 1,454 | 0.79 / 0.03 / 0.57, 274 | +1% | 0.08 |
| Mixed_5000 | play | 2.56 / 2.48 / 1.05, 21,983 | 1.14 / 0.42 / 0.93, 21,982 | 0.71 / 0.04 / 0.88, 159 | -72% | 0.62 |
| Mixed_25000 | play | 11.66 / 11.48 / 8.36, 107,332 | 5.97 / 1.97 / 4.58, 107,946 | 3.92 / 0.08 / 3.93, 359 | -66% | 3.76 |
| Animated | play | 0.44 / 0.18 / 0.56, 1,447 | 0.41 / 0.06 / 0.56, 1,447 | 0.41 / 0.03 / 0.55, 267 | -6% | 0.11 |

Reading the table:
- **Full visibility.** CPU frame time halves at 25k–50k. Recording is under 1 ms everywhere. GPU time also drops (Vis_50000 16.2 → 7.4 ms, Indoor_25000 room 6.0 → 2.3 ms), because the GPU front end processes 117 draws instead of 250,009.
- **Instancing off** is the reference path and still beats S2 on most rows, because it uses the same persistent rows and replays the cascade list instead of re-walking casters. The exception is VisNoShadow_25000 all (+16%): there it pays for preparation without any shadow savings. It exists for comparison, not for shipping.
- **VisNoShadow_25000 none: +0.09 ms** (0.32 → 0.41). With nothing visible and no shadow, the remaining cost is walking 25,000 records twice: once for visibility and diagnostics, once for the row change check in the upload. Both are O(records) at about 2 ns each. This is the only row slower than S2 by more than noise.
- **Small scenes** (Static, Lighting, Animated, Vis_400) are unchanged. At this size the frame is paced by GPU and present: the CPU frame includes the fence wait, and CPU work itself fell (Static record 0.23 → 0.03 ms, plus 0.09 ms prepare).
- **Outdoor_50000** gains least, because 18,679 of its 50,000 objects have distinct random colours, so most main batches have one instance. The shadow pass still collapses to 2 batches.

### Unique meshes and more than 1,024 materials

Not in the S2 benchmark set, so they are compared with the S1 build (2 runs each). S1 has no culling, which accounts for part of the gap on scenes with off-screen objects.

| Scene | View | S2 CPU / record / GPU ms, draws | S3 off CPU / record / GPU ms, draws | S3 on CPU / record / GPU ms, draws | CPU vs S2 | S3 prepare ms |
|---|---|---|---|---|---|---|
| Vis_400 | all | 0.35 / 0.21 / 0.14, 2,009 | 0.35 / 0.07 / 0.14, 2,009 | 0.34 / 0.02 / 0.13, 117 | -2% | 0.08 |
| Vis_400 | half | 0.35 / 0.18 / 0.13, 1,849 | 0.35 / 0.06 / 0.13, 1,849 | 0.33 / 0.02 / 0.12, 117 | -4% | 0.06 |
| Vis_400 | tenth | 0.36 / 0.16 / 0.15, 1,661 | 0.35 / 0.05 / 0.14, 1,661 | 0.34 / 0.02 / 0.14, 67 | -7% | 0.04 |
| Vis_400 | none | 0.30 / 0.15 / 0.11, 1,609 | 0.31 / 0.05 / 0.10, 1,609 | 0.31 / 0.02 / 0.09, 17 | +2% | 0.03 |
| Vis_1000 | all | 0.55 / 0.50 / 0.24, 5,009 | 0.38 / 0.13 / 0.23, 5,009 | 0.39 / 0.03 / 0.22, 117 | -29% | 0.19 |
| Vis_1000 | half | 0.49 / 0.44 / 0.22, 4,561 | 0.32 / 0.12 / 0.21, 4,561 | 0.37 / 0.03 / 0.20, 117 | -25% | 0.13 |
| Vis_1000 | tenth | 0.43 / 0.39 / 0.24, 4,137 | 0.41 / 0.11 / 0.23, 4,137 | 0.40 / 0.03 / 0.22, 85 | -9% | 0.08 |
| Vis_1000 | none | 0.44 / 0.39 / 0.19, 4,009 | 0.35 / 0.11 / 0.18, 4,009 | 0.34 / 0.02 / 0.16, 17 | -23% | 0.06 |
| Vis_5000 | all | 2.69 / 2.62 / 0.90, 25,009 | 1.49 / 0.49 / 0.84, 25,009 | 0.99 / 0.04 / 0.78, 117 | -63% | 0.92 |
| Vis_5000 | half | 2.45 / 2.38 / 0.85, 22,879 | 1.21 / 0.47 / 0.78, 22,879 | 0.75 / 0.04 / 0.72, 117 | -69% | 0.66 |
| Vis_5000 | tenth | 1.95 / 1.89 / 0.83, 20,668 | 0.92 / 0.47 / 0.78, 20,668 | 0.67 / 0.04 / 0.73, 117 | -66% | 0.40 |
| Vis_5000 | none | 1.85 / 1.79 / 0.73, 20,009 | 0.81 / 0.45 / 0.68, 20,009 | 0.56 / 0.03 / 0.63, 17 | -70% | 0.31 |
| Vis_10000 | all | 5.06 / 4.97 / 1.78, 50,009 | 2.93 / 0.95 / 1.62, 50,009 | 1.92 / 0.06 / 1.49, 117 | -62% | 1.81 |
| Vis_10000 | half | 4.60 / 4.51 / 1.79, 45,709 | 2.33 / 0.87 / 1.48, 45,709 | 1.44 / 0.06 / 1.38, 117 | -69% | 1.34 |
| Vis_10000 | tenth | 4.12 / 4.04 / 1.64, 41,309 | 1.74 / 0.83 / 1.41, 41,309 | 0.93 / 0.05 / 1.50, 69 | -77% | 0.81 |
| Vis_10000 | none | 3.65 / 3.58 / 1.45, 40,009 | 1.54 / 0.80 / 1.32, 40,009 | 0.75 / 0.05 / 1.42, 17 | -79% | 0.64 |
| Vis_25000 | all | 12.73 / 12.57 / 4.99, 125,009 | 8.01 / 2.36 / 4.00, 125,009 | 5.30 / 0.12 / 3.68, 117 | -58% | 5.08 |
| Vis_25000 | half | 11.52 / 11.36 / 4.59, 114,197 | 6.34 / 2.16 / 3.66, 114,197 | 3.89 / 0.13 / 3.38, 117 | -66% | 3.69 |
| Vis_25000 | tenth | 10.30 / 10.18 / 4.20, 103,236 | 4.67 / 1.96 / 3.40, 103,236 | 2.59 / 0.12 / 3.17, 117 | -75% | 2.36 |
| Vis_25000 | none | 9.65 / 9.54 / 3.95, 100,009 | 4.07 / 1.88 / 3.23, 100,009 | 2.05 / 0.12 / 3.00, 17 | -79% | 1.85 |
| Vis_50000 | all | 28.81 / 28.58 / 16.18, 250,009 | 19.38 / 4.85 / 8.83, 250,009 | 14.04 / 0.25 / 7.36, 117 | -51% | 13.67 |
| Vis_50000 | half | 26.58 / 26.38 / 14.94, 228,505 | 14.82 / 4.39 / 7.38, 228,505 | 10.17 / 0.25 / 6.72, 117 | -62% | 9.82 |
| Vis_50000 | tenth | 23.78 / 23.60 / 13.14, 206,299 | 11.34 / 4.04 / 6.64, 206,299 | 6.97 / 0.23 / 6.17, 117 | -71% | 6.60 |
| Vis_50000 | none | 22.73 / 22.60 / 12.70, 200,009 | 9.82 / 3.85 / 6.42, 200,009 | 5.87 / 0.22 / 5.95, 17 | -74% | 5.54 |
| VisNoShadow_25000 | all | 4.05 / 3.91 / 2.08, 25,009 | 4.71 / 0.61 / 1.06, 25,009 | 4.00 / 0.11 / 0.92, 109 | -1% | 3.80 |
| VisNoShadow_25000 | half | 2.62 / 2.47 / 1.34, 14,197 | 2.85 / 0.38 / 0.96, 14,197 | 2.50 / 0.11 / 0.85, 109 | -4% | 2.30 |
| VisNoShadow_25000 | tenth | 1.16 / 1.05 / 0.43, 3,236 | 1.04 / 0.17 / 0.44, 3,236 | 0.98 / 0.11 / 0.42, 109 | -16% | 0.78 |
| VisNoShadow_25000 | none | 0.32 / 0.24 / 0.21, 9 | 0.41 / 0.10 / 0.21, 9 | 0.41 / 0.10 / 0.20, 9 | +26% | 0.24 |
| Outdoor_10000 | eye | 4.72 / 4.62 / 1.51, 43,099 | 2.18 / 0.84 / 1.27, 43,099 | 1.37 / 0.10 / 1.15, 1,207 | -71% | 1.22 |
| Outdoor_10000 | edge | 5.41 / 5.32 / 1.72, 50,009 | 3.49 / 1.01 / 1.39, 50,009 | 2.60 / 0.18 / 1.26, 3,759 | -52% | 2.35 |
| Outdoor_10000 | overview | 5.40 / 5.31 / 1.67, 50,009 | 3.53 / 1.02 / 1.42, 50,009 | 2.59 / 0.18 / 1.25, 3,759 | -52% | 2.35 |
| Outdoor_50000 | eye | 24.75 / 24.56 / 9.86, 215,130 | 14.19 / 4.23 / 8.51, 215,130 | 10.17 / 0.47 / 5.35, 5,718 | -59% | 9.51 |
| Outdoor_50000 | edge | 28.56 / 28.33 / 11.53, 250,009 | 23.26 / 5.02 / 12.97, 250,009 | 19.19 / 0.89 / 11.00, 18,694 | -33% | 18.19 |
| Outdoor_50000 | overview | 28.77 / 28.50 / 11.43, 250,009 | 23.40 / 5.04 / 12.97, 250,009 | 19.00 / 0.88 / 11.13, 18,694 | -34% | 17.98 |
| Indoor_5000 | room | 2.80 / 2.73 / 1.01, 25,903 | 1.39 / 0.52 / 0.92, 25,903 | 0.92 / 0.05 / 0.82, 219 | -67% | 0.82 |
| Indoor_5000 | corner | 3.03 / 2.96 / 1.07, 28,127 | 1.71 / 0.56 / 0.98, 28,127 | 1.17 / 0.05 / 0.88, 219 | -61% | 1.07 |
| Indoor_5000 | overview | 3.05 / 2.97 / 0.76, 28,134 | 1.69 / 0.55 / 0.64, 28,134 | 1.18 / 0.05 / 0.54, 219 | -61% | 1.08 |
| Indoor_25000 | room | 11.97 / 11.82 / 6.04, 117,804 | 6.75 / 2.23 / 2.98, 117,804 | 4.28 / 0.13 / 2.27, 219 | -64% | 4.04 |
| Indoor_25000 | corner | 12.97 / 12.81 / 6.65, 128,002 | 8.53 / 2.44 / 3.66, 128,002 | 5.68 / 0.13 / 2.69, 219 | -56% | 5.42 |
| Indoor_25000 | overview | 12.97 / 12.81 / 4.59, 128,009 | 8.53 / 2.45 / 4.48, 128,009 | 5.73 / 0.13 / 2.40, 219 | -56% | 5.49 |
| Static | 0 | 0.44 / 0.23 / 0.21, 1,962 | 0.44 / 0.07 / 0.21, 1,962 | 0.42 / 0.03 / 0.19, 118 | -5% | 0.09 |
| Static | 1 | 0.41 / 0.23 / 0.20, 1,938 | 0.41 / 0.07 / 0.19, 1,938 | 0.41 / 0.02 / 0.19, 108 | -1% | 0.09 |
| Lighting | 0 | 0.56 / 0.47 / 0.35, 2,694 | 0.60 / 0.09 / 0.35, 2,694 | 0.57 / 0.03 / 0.36, 178 | +1% | 0.44 |
| Lighting | 1 | 0.65 / 0.46 / 0.42, 2,687 | 0.64 / 0.08 / 0.42, 2,687 | 0.65 / 0.03 / 0.42, 177 | -0% | 0.43 |
| Animated | 0 | 0.78 / 0.16 / 0.58, 1,454 | 0.78 / 0.07 / 0.58, 1,454 | 0.79 / 0.03 / 0.57, 274 | +1% | 0.08 |
| Mixed_5000 | play | 2.56 / 2.48 / 1.05, 21,983 | 1.14 / 0.42 / 0.93, 21,982 | 0.71 / 0.04 / 0.88, 159 | -72% | 0.62 |
| Mixed_25000 | play | 11.66 / 11.48 / 8.36, 107,332 | 5.97 / 1.97 / 4.58, 107,946 | 3.92 / 0.08 / 3.93, 359 | -66% | 3.76 |
| Animated | play | 0.44 / 0.18 / 0.56, 1,447 | 0.41 / 0.06 / 0.56, 1,447 | 0.41 / 0.03 / 0.55, 267 | -6% | 0.11 |

- **Unique meshes** (every object its own mesh) cannot batch and cost the same with instancing on and off. There is no regression; Unique_1000 is faster than S1 because of S2 culling.
- **Materials_2000/5000** give every cube its own colour. S1 drew everything after the first 1,024 draws in grey and did not report it. S3 draws every colour (1,702 distinct materials in view, capacity grown to 2,048, 0 overflow) and is still faster, because the shadow pass batches.
- **Transparent** +0.03 ms is fence wait: CPU work (prepare plus record) fell from 0.25 to 0.11–0.16 ms, while GPU time is unchanged and sets the frame time.

### Batches, binds, uploads and memory (S3, instancing on)

| Scene / view | Main instances in batches | Shadow instances in batches | Pipeline binds | Descriptor binds | Rows written / frame | Upload / frame | Instance memory* |
|---|---|---|---|---|---|---|---|
| Vis_25000 all | 25,001 in 101 | 25,000 in 2 | 6 | 106 | 1 | 221 KiB | 6.0 MiB |
| Vis_50000 all | 50,001 in 101 | 50,000 in 2 | 6 | 106 | 1 | 416 KiB | 11.5 MiB |
| Outdoor_10000 edge | 10,001 in 3,743 | 10,000 in 2 | 6 | 3,748 | 1 | 1,014 KiB | 13.0 MiB |
| Indoor_25000 room | 15,396 in 203 | 25,600 in 2 | 6 | 108 | 1 | 186 KiB | 27.0 MiB |
| Mixed_5000 Play | 2,140 in 109 | 4,960 in 12 | 10 | 155 | 755 | 112 KiB | 27.0 MiB |
| Mixed_25000 Play | 8,840 in 149 | 24,800 in 52 | 10 | 355 | 3,775 | 452 KiB | 27.0 MiB |
| Animated Play | 289 in 133 | 289 in 33 | 10 | 267 | 272 | 50 KiB | 27.0 MiB |

\*Rows, stream and material table for all swapchain images, in one benchmark session that visits the scenes in this order. The buffers grow but never shrink, so the value carries over from earlier, larger scenes. Outdoor_50000 grew the material table to 32,768 entries (25 MiB). A fresh session on Outdoor_10000 alone uses 4.8 MiB.

- **Rows.** Static scenes rewrite 1 row a frame (the editor camera gizmo). In Play only moving records are rewritten (Mixed_25000: 3,775 of 25,000).
- **Uploads.** Per-frame upload is the stream (4 bytes per instance per pass) plus the material table, which is rebuilt every frame (256 bytes per distinct material). That is why Outdoor_10000 uploads 1 MiB a frame. A persistent material registry (I1) removes it.
- **Descriptor binds** follow distinct materials (one dynamic-offset bind per material change). Instancing does not reduce them, because sorted non-instanced draws change material equally often.
- **Batch build** (prepare without upload) and upload times are in the main table: build 13.3 ms and upload 0.26 ms at Vis_50000. `HEPHAESTUS_BATCHING_BENCH=1` (unit test, no GPU) measures the batcher alone at 0.18 ms for 50,000 items with one key and 2.7 ms with 50,000 distinct keys, and the material table at 3.2 ms for 50,000 per-entity materials.
- **Scene open** times are unchanged against S2 (within run noise; for example Vis_50000 440 → 441 ms, Outdoor_50000 425 → 452 ms, single runs per label).

### Remaining costs

Temporary timers on Vis_50000 all (since removed) split the 13 ms prepare into:

| Part | ms |
|---|---|
| Main-pass item collection (eligibility, visibility, pipeline and material lookups per object) | 5.7 |
| Material entries (build and hash each distinct material object's data) | 3.6 |
| Main-pass batching | 0.4 |
| Shadow-caster collection | 2.7 |
| Shadow batching | 0.5 |

The next steps are, in order: S4 (cull shadow casters per view), I1 (persistent material registry), then parallel or cached item collection. Indirect submission (S3 B) does not help here, because recording is already under 1 ms.

### A bug found by benchmarking

The first full benchmark run showed Outdoor_10000 at 25 ms (S2: 5.4 ms), with instancing on and off alike. The batch-key hash mixed the material index into high bits that never reached the low bits MSVC's `unordered_map` uses for buckets. Every key that differed only in material landed in one bucket, so lookups were quadratic in the number of distinct materials (3,744 in that scene). The fix:
- a multiply-xorshift mix
- open-addressing lookup tables that reuse their storage, so there is no per-frame allocation
- word-wise material hashing
- a regression test (`TestKeyHashSpread`)

After the fix, Outdoor_10000 runs at 2.6 ms.

## Tests

| Test | Covers |
|---|---|
| `RenderBatching` (new) | Compatibility (mesh, submesh, material, pipeline, layer, bone palette each split batches; equal keys merge). Key hash spread. **Off = on = reference:** 200 random rounds against a stable-sorted per-item reference. Material deduplication by value and more than 1,024 entries. Row tracking across two buffer copies, motion, material change, delete then create in the same slot, transient invalidation, scene switch and reset. **Randomized scenes:** 300 frames of random create, destroy, duplicate, move, material, mesh and hide operations. Batched, unbatched and reference draws agree every frame, every visible record is drawn once, and rows are current. |
| Full suite | **85/85 pass in Release and in Debug** on the final code |

## Image parity: instancing on vs off

Method: as in S2.
- Real editor, under `VK_LAYER_KHRONOS_validation` (errors and warnings to file) and `HEPHAESTUS_RENDER_SCENE_VERIFY=1`.
- At each waypoint and an orthographic top view, capture with `renderer.set_instancing false`, then true, then compare decoded pixels.
- Animated content: stepped Play, so both captures render the same simulation frame.

| Scenes and views | Result |
|---|---|
| Bench_Static (2 views + ortho), Transparent (inside, edge, ortho), MultiMaterialRuntimeTest, EnvironmentReflectionTest, Lighting, Vis_5000 (all, half, tenth, none, ortho) | **pixel-identical** (Lighting and Vis_5000 were captured before the hash fix described above; that fix changes only which hash bucket a batch key uses, not batch contents or order) |
| Materials_2000 and Materials_5000 (737 and 1,702 distinct materials in view; more in ortho), Outdoor_10000 (1,192–3,744 materials), Indoor_5000, Mixed_5000, Unique_1000, Lighting_RT | **pixel-identical** |
| A 24-step camera sweep through Outdoor_10000 (1,062–1,483 distinct materials per step) | **pixel-identical at every step** |
| Stepped Play: Animated (273 skinned characters, 3 frames), Mixed_5000 (physics, Lua, hierarchy, 3 frames) | **pixel-identical** |
| Real project: the FPS plugin's `FPSVerification` map (perspective, ortho and 3 stepped Play frames), EnvironmentReflectionTest, MultiMaterialRuntimeTest | **pixel-identical**. FPSVerification: 149 → 14 draws in the editor, 137 → 7 in Play |
| Probe GI with ray-query probe updates (Static_GI, Lighting_GI) | off vs on max 3–5 LSB on 0.0007–0.0044% of pixels, the same as **off vs off** captured 6 s apart (max 3–4, 0.0002–0.0041%): temporal probe noise |
| Ray-traced (Static_RT, Lighting_RT), after probes settle | **pixel-identical** |

One capture pair differed without a settle delay: Static_GI default (max 6, 0.27%). With the 6 s settle used for probe scenes it is within the noise floor above.

## Editor, lifecycle and package validation

| Check | Result |
|---|---|
| All Release editor sessions above | **0 validation messages, 0 verify differences, 0 fatal log lines** |
| Picking inside batches: 12 real mouse clicks per scene, instancing on and off | same selection at every point. Bench_Static: 10 hits. Vis_5000: 9 hits on 9 different entities drawn in batches of up to 50 |
| Selection outlines and edits inside batches (Release editor, validation layers): Vis_5000 and Materials_2000; select one entity, add five more, move the first, clear; instancing off vs on | pixel-identical at every step (max difference 0). The steps differ visibly from each other (up to 3.4% of pixels), so the outlines and the move are in the captures. 0 validation messages, 0 verify mismatches. The editor stopped at its save prompt after the move and was killed |
| Repeated Play: 5 cycles each on FPSVerification, EnvironmentReflectionTest, MultiMaterialRuntimeTest | capture after the cycles **pixel-identical** to before; no mesh re-uploads (5 → 5) |
| Repeated Play: 5 cycles on Animated | identical draws, batches, instances and rows written on every cycle |
| Scene switching: Vis_25000 ↔ Empty, 8 cycles | 25,000 records loaded and 0 after every unload; render-scene memory back to 11 KB each time |
| Hot reload: `asset.import_pack`, then `asset.reimport_pack` from a different source | the model changes in place with one mesh upload (6 → 7) and renders. As in S2, the editor then waited on its “save changes?” prompt for the unsaved test scene and was closed by the script |
| Clean shutdown | every session without a save prompt closed normally |
| **Debug editor** (Debug build, VVL), driven by the same automation: Static, Transparent, Materials_2000, MultiMaterialRuntimeTest (perspective and ortho), stepped Play of Animated | **pixel-identical** on and off; 0 validation messages, 0 verify differences |
| **Development package** of the S2 package project plus Materials_5000 (Static, Animated, Lighting, Transparent, Mixed_5000, Vis_25000, Outdoor_10000, Materials_5000) | genuine Development package: the packaged player is byte-identical to `Debug/HephaestusGame.exe`, no fallback. Each scene ran 20 s under validation and verify: **exit code 0, 0 validation messages, 0 verify differences, no fatal lines** |
| **Release package**, same scenes | player byte-identical to `Release/HephaestusGame.exe`; same results. The runtime log confirms batching: Vis_25000 at its startup camera drew 100 draws for 4,650 instances |
| Debug and Release builds | both build without warnings; 85/85 tests in each |

The Debug and Release editors were validated by automation (MCP, plus real mouse clicks for picking), not by a person using them by hand.

**Debug editor startup.** With this benchmark project (1,063 assets, including 1,000 unique OBJ files), the Debug editor does not answer automation for about 1.5–2.5 minutes after the window appears, with one core busy and no log output. It then works normally. It was not compared against a pre-S3 Debug build and the cause was not investigated. The new code has nothing to batch in the empty startup scene, so S3 is unlikely to be the cause, but that is not proven.

## Diagnostics

| Value | Where |
|---|---|
| `instancing.enabled`, main instances, batches, instanced batches, largest batch, translucent draws, shadow instances and batches | `renderer.profile` (median, p95 and so on), per-frame JSON, `renderer.get_stats` |
| Material objects, unique materials, material capacity, material overflow, instance overflow | same; “Material table full” logged once while overflow lasts |
| Pipeline and descriptor binds, rows written, upload bytes, instance buffer bytes, batch build and upload ms | same |
| Instances per draw | editor viewport stats overlay (“Instances N in M”) |
| Toggle | `renderer.set_instancing {enabled}` (editor and packaged runtime), `HEPHAESTUS_INSTANCING=0` at startup |

## Limitations

- **The material table is rebuilt and re-uploaded every frame.** That costs 3.6 ms of prepare at 50k per-entity materials and up to 1 MiB of upload a frame (I1).
- **Instance buffers grow but never shrink** while the editor runs (up to 27 MiB in this session after Outdoor_50000).
- **Skinned characters** batch only when they share a bone palette, which in practice means one batch per character mesh section (I2).
- **Particles** are still capped at 768 draws a frame (I3).
- **Shadow casters are not culled per view** (S4), so shadow collection is O(objects) per light.
- **No GPU-driven or indirect submission.** The layout is ready for it (S3 B), but recording is no longer the bottleneck.
- **Not measured:** packaged runtime frame timings (only correctness was checked in packages), memory on GPUs other than the RTX 4090, and an interactive manual session.

## S4 recommendations

- **Cull shadow casters** per cascade and per local light, using the S2 query with light-space volumes. At Vis_50000 that removes most of the 2.7 ms caster collection and most shadow GPU work. The batches already exist, so culled casters simply drop out of them.
- **Keep one caster list per view.** The directional list is collected once and replayed for every cascade today. Per-cascade culling should collect per cascade and batch each, which is cheap now (0.5 ms for 50k items).
- **Schedule I1 (persistent material registry) next to S4.** It is the other large part of prepare.
