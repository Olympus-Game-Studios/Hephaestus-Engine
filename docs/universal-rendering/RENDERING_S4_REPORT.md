# Rendering S4 report: shadow visibility and culling

Measured 2026-12-20 on the working tree based on `ea15a53` (A1 + A2 + A3 + S1 + S2 + S3 + S4, uncommitted). Same machine as the earlier reports: RTX 4090, driver 621.47, i9-13900KF, Windows 11. Design: [SHADOW_VISIBILITY_ARCHITECTURE.md](SHADOW_VISIBILITY_ARCHITECTURE.md).

The S3 baseline is a copy of the final S3 Release editor (`build/rendering-baseline/s3-editor`), built before any S4 change. S3 and S4 runs were interleaved (S4, S3, S4, S3, S4, S3), each in a fresh editor, so machine drift affects both alike.

## Summary

Every shadow view (each sun cascade, spot light and point light face) now draws only the casters whose shadows can reach it. Cascades also drop casters whose shadows cannot reach the part of the camera view that samples them. Off-screen casters keep casting: every capture with culling on is pixel-identical to culling off.

| Measure | S3 | S4 | Change |
|---|---|---|---|
| Bench_Geometry sun shadow GPU (the roadmap's target scene), views 0 / 1 | 2.83 / 2.83 ms | 1.41 / 0.81 ms | −50% / −71% |
| Bench_Geometry CPU frame, views 0 / 1 | 2.75 / 2.44 ms | 1.90 / 0.94 ms | −31% / −62% |
| Bench_ShadowLights_10000 (sun, 4 shadowed point lights, 8 spot lights): CPU frame | 14.1 ms | 2.1 ms | −85% |
| Vis_10000, everything visible: sun shadow GPU / GPU frame | 1.29 / 1.64 ms | 0.56 / 0.91 ms | −57% / −44% |
| Vis_50000, everything visible: sun shadow GPU / GPU frame | 6.07 / 7.59 ms | 1.74 / 3.46 ms | −71% / −54% |
| Outdoor_50000 eye level: CPU / GPU frame | 9.75 / 5.48 ms | 7.66 / 1.18 ms | −21% / −78% |
| Mixed_25000 in Play: CPU / GPU frame | 3.42 / 3.94 ms | 2.97 / 1.16 ms | −13% / −71% |
| Views where every caster is in every shadow view (Vis all, Indoor corner and overview, Outdoor_10000 edge): CPU frame | | | **+5% to +13% (+0.08 to +1.0 ms)**, GPU still −9% to −57% |
| Captures, culling off vs spatial vs linear | | | identical in 142 editor capture pairs (Release and Debug), including off-screen casters, sweeps, moving lights and Play |

The CPU cost in fully visible views is the per-view queries and batching (four passes instead of one replayed list), with nothing to save when every caster is kept. Part of it in the largest views is a measurement artifact of GPU power management, described under [benchmarks](#benchmarks). It is the one regression S4 leaves; I1 is the planned fix.

## What changed

| Area | Change | Files |
|---|---|---|
| Shadow queries | `QueryShadowCasters` (frustum plus optional light range), `AabbIntersectsSphere`, `AddCascadeReceiverPlanes`; `Frustum` holds up to 16 planes; `RenderSpatialIndex::Query` takes an accept predicate | `engine/Render/RenderVisibility.h/.cpp` |
| Batching | `DrawBatcher::Group` once per frame and `BuildVisible` per view (same output as filtering then `Build`, without hashing); `DrawBatchStats::rows`; `AppendVisibleItems` kept as the test reference | `engine/Render/RenderBatching.h/.cpp` |
| Frame flow | `computeShadowCascades` once per frame, before draw lists; shadow views queried first, draw items built only for casters some view kept, then batched per view; each cascade and local tile draws its own batch range | `engine/Gfx/EngineFrameRenderer.cpp/.h` |
| Local lights | Range test on world bounds (was bind-pose mesh bounds); frustum per spot light and point face | same |
| Diagnostics | `shadowCulling` section in `renderer.profile`, `renderer.get_stats` (with `shadowViews`), per-frame JSON and the runtime stats log; overlay "Shadow casters kept/eligible" | `RenderProfiling.h`, `RendererDiagnostics.cpp`, `EditorMainWindow.cpp` |
| Toggle | `renderer.set_shadow_culling {mode: off|linear|spatial}` (editor and packaged runtime), `HEPHAESTUS_SHADOW_CULLING` at startup | `ViewportAutomation.cpp`, `AutomationBackend.h`, `EditorMainWindow.cpp`, `PackagedAutomation.cpp` |
| Tests and benchmarks | Five new visibility tests and an extended batch-membership test; `Bench_ShadowLights_10000` and `Bench_ShadowTowers` in the generator | `engine/Tests/RenderVisibilityTests.cpp`, `tools/rendering_baseline.py` |

No shader, pipeline, shadow-map, scene, component, serializer or plugin API change.

## Baseline audit (S3, before S4)

| Topic | Finding |
|---|---|
| Directional shadows | Every shadow-eligible caster collected once per frame, batched once and replayed in all 4 cascades. A caster far outside a cascade was still drawn into it and clipped by the GPU. |
| Local shadows | Every record walked once per shadow tile (each spot light, each of a point light's 6 faces). Casters were skipped only when their **bind-pose mesh** bounds were out of the light's range, which can drop a posed skinned caster. No frustum test per face. |
| Camera visibility | Never used for shadows (correct: off-screen casters cast into view). |
| Shadow pipelines | Depth clamp off in all three. The vertex shaders apply only the light matrix and the instance row's model (plus skinning), so geometry outside a view's clip volume cannot write its map. This is what makes per-view clip-volume culling exact. |
| Cascade sampling | `triangle.frag` samples cascade c for view depths from the start of the previous cascade's cross-fade band to split c, offset along the normal by at most 2 texels plus the normal bias, filtered over at most 24 Poisson-scaled texels. Only main-view fragments sample cascades. |
| Bounds | S2 world bounds per record: transformed mesh bounds, skinned bounds from per-bone boxes, `boundsUnknown` when unusable. Shared by every view. |
| Cost | Sun shadow GPU 1.3 ms at Vis_10000 and 6.1–6.5 ms at Vis_50000 with every caster drawn into all 4 cascades; 2.83 ms on Bench_Geometry. CPU: caster collection 2.7 ms and shadow batching 0.5 ms at Vis_50000 (S3 report). Bench_ShadowLights_10000 spent 14 ms of CPU per frame walking all 10,001 records for each of its 32 local shadow tiles. |

Two pre-existing issues found during the audit, unchanged by S4:

- **Tall casters lose their shadows.** A cascade's depth range extends `radius + max(radius, 10 m)` toward the light. A caster beyond it is clipped by the GPU and casts nothing, with or without S4.
- **Several shadowed suns disagree.** The shadow pass draws the first enabled shadowed directional light; the lighting uniforms take the last. S4 detects this (the sampled and drawn cascade matrices differ) and then skips receiver planes for that frame.

## Benchmarks

Method, as in S2 and S3:
- Release editor, `IMMEDIATE` present (uncapped), 300 profiled frames after 60 warm-up frames per view; Play scenes in real time.
- S4 and S3 interleaved, a fresh editor per run: 3 runs each of every scene, plus 3 more of each of the large scenes, plus one S4 run with culling off. Bench_Geometry: 3 interleaved runs each, plus one off.
- Values are medians of per-run medians. Raw data: `build/rendering-baseline/s4/` (`merged/`, `geo/`); comparison script output `merged_all.md`, `merged_valid.md`, `geo_compare.md`.

**GPU clocks.** The tone-map pass is fixed full-screen work, identical in S3 and S4. It takes 18–26 µs per view at full clocks, but 50–75 µs in some runs. That happens only in views where the GPU is mostly idle behind a CPU-bound frame: the large S4 views, whose shadow work S4 removed, and S3's ShadowLights at 14 ms per frame. The driver lowers the GPU clocks there, and every GPU timestamp in that run inflates. Uploads to mapped GPU memory slow down in the same runs, so CPU time inflates too. The control is VisNoShadow_25000, where S4 runs no shadow code: S4 vs S3 CPU is +8% over all runs but +0% over full-clock runs.

So in the tables below:
- **GPU** columns use only runs whose tone-map time is within 1.3× of that view's fastest; the sample counts are shown.
- **CPU** and frame interval use **all** runs. That is conservative for S4 in the largest views, where up to about 8% of the difference can be the clock artifact.
- Clocks were not locked: that needs a driver power setting change on the machine, which was not made.

### Directional cascades, scaling from 400 to 50,000 objects

Vis scenes: a grid of mixed cubes and spheres under a sun, viewed with everything, half, a tenth or nothing visible.

| Scene / view | CPU frame S3 → S4 | GPU frame S3 → S4 | Sun shadow GPU S3 → S4 | Shadow triangles (M) S3 → S4 | Caster records kept / eligible (4 views) | GPU runs S3 / S4 |
|---|---|---|---|---|---|---|
| Vis_400 all / none | 0.35 → 0.36 / 0.32 → 0.27 | 0.14 → 0.14 / 0.10 → 0.05 | 0.05 → 0.05 / 0.05 → 0.01 | 1.0 → 1.0 / 0.8 → 0.0 | 1,580 / 1,600; 0 / 1,600 | 3 / 3 |
| Vis_1000 all | 0.41 → 0.38 (−7%) | 0.23 → 0.20 | 0.13 → 0.11 | 2.6 → 2.3 | 3,342 / 4,000 | 3 / 3 |
| Vis_5000 all | 0.99 → 1.07 (+8%) | 0.84 → 0.56 | 0.64 → 0.36 | 13.0 → 8.4 | 11,202 / 20,000 | 3 / 3 |
| Vis_5000 tenth | 0.72 → 0.54 (−25%) | 0.79 → 0.48 | 0.64 → 0.33 | 10.7 → 5.8 | 10,500 / 20,000 | 3 / 3 |
| Vis_5000 none | 0.63 → 0.15 (−76%) | 0.69 → 0.06 | 0.64 → 0.01 | 10.4 → 0.2 | 353 / 20,000 | 3 / 3 |
| Vis_10000 all | 1.94 → 2.09 (+8%) | 1.64 → 0.91 | 1.29 → 0.56 | 25.9 → 14.2 | 17,400 / 40,000 | 3 / 3 |
| Vis_10000 half | 1.44 → 1.44 (0%) | 1.51 → 0.70 | 1.29 → 0.48 | 23.7 → 10.7 | 14,931 / 40,000 | 3 / 3 |
| Vis_10000 none | 0.77 → 0.32 (−59%) | 1.52 → 0.09 | 1.47 → 0.05 | 20.7 → 0.7 | 1,413 / 40,000 | 3 / 3 |
| Vis_25000 all | 5.28 → 5.70 (+8%) | 3.79 → 1.80 | 3.03 → 0.94 | 64.8 → 27.0 | 27,140 / 100,000 | 6 / 1 |
| Vis_25000 tenth | 2.54 → 2.35 (−8%) | 3.26 → 1.41 | 3.04 → 1.17 | 53.5 → 19.6 | 34,530 / 100,000 | 6 / 6 |
| Vis_25000 none | 2.03 → 0.92 (−55%) | 3.09 → 0.29 | 3.04 → 0.24 | 51.8 → 3.7 | 7,088 / 100,000 | 6 / 5 |
| Vis_50000 all | 13.97 → 14.97 (+7%) | 7.59 → 3.46 | 6.07 → 1.74 | 129.5 → 51.8 | 50,000 / 200,000 | 6 / 1 |
| Vis_50000 half | 10.30 → 9.55 (−7%) | 6.99 → 2.26 | 6.13 → 1.29 | 118.4 → 33.9 | 36,983 / 200,000 | 6 / 1 |
| Vis_50000 tenth | 6.96 → 5.97 (−14%) | 6.41 → 2.17 | 6.15 → 1.90 | 106.9 → 31.6 | 54,584 / 200,000 | 6 / 1 |
| Vis_50000 none | 5.80 → 2.35 (−59%) | 6.20 → 0.60 | 6.15 → 0.54 | 103.6 → 8.1 | 15,743 / 200,000 | 6 / 1 |
| VisNoShadow_25000 all (control, no shadows) | 3.88 → 4.21 (+8%); full-clock runs 3.90 → 3.90 | 0.76 → 0.86 | – | – | – | 4 / 1 |

"Triangles" are all indexed triangles of the frame; the main view's share is the same in S3 and S4.

### Outdoor and indoor scenes, local lights, characters and Play

| Scene / view | CPU frame S3 → S4 | GPU frame S3 → S4 | Sun / local shadow GPU S3 → S4 | Caster records kept / eligible | GPU runs S3 / S4 |
|---|---|---|---|---|---|
| **Bench_Geometry** 0 (10,001 objects) | 2.75 → 1.90 (−31%) | 3.45 → 2.03 | 2.83 → 1.41 | 23,472 / 40,004 | 3 / 3 |
| **Bench_Geometry** 1 | 2.44 → 0.94 (−62%) | 3.12 → 1.10 | 2.83 → 0.81 | 13,442 / 40,004 | 3 / 3 |
| Outdoor_10000 eye | 1.36 → 1.18 (−13%) | 1.19 → 0.43 | 0.96 → 0.19 | 6,442 / 40,000 | 6 / 6 |
| Outdoor_10000 edge | 2.56 → 2.75 (+7%) | 1.31 → 0.71 | 0.95 → 0.32 | 11,852 / 40,000 | 6 / 6 |
| Outdoor_50000 eye | 9.75 → 7.66 (−21%) | 5.48 → 1.18 | 4.92 → 0.61 | 21,591 / 200,000 | 6 / 1 |
| Outdoor_50000 edge | 18.38 → 18.06 (−2%) | 7.01 → 2.09 | 5.47 → 0.54 | 19,767 / 200,000 | 1 / 1 |
| Outdoor_50000 overview | 18.11 → 16.13 (−11%) | 7.00 → 1.54 | 5.46 → 0.01 | 1 / 200,000 | 1 / 1 |
| Indoor_5000 room | 0.91 → 1.00 (+10%) | 0.85 → 0.68 | 0.36 → 0.18 | 11,787 / 22,500 | 3 / 3 |
| Indoor_5000 corner | 1.15 → 1.29 (+12%) | 0.90 → 0.82 | 0.36 → 0.27 | 17,051 / 22,500 | 3 / 3 |
| Indoor_25000 room | 4.25 → 4.45 (+5%) | 2.31 → 1.33 | 1.61 → 0.62 | 35,933 / 102,400 | 6 / 1 |
| Indoor_25000 corner | 5.50 → 6.22 (+13%) | 2.59 → 1.83 | 1.66 → 0.92 | 52,538 / 102,400 | 6 / 1 |
| **ShadowLights_10000** overview (36 shadow views) | 14.11 → 2.05 (−85%) | 1.59 → 0.86 | 1.00 → 0.44 / 0.27 → 0.06 | 22,012 / 360,036 | 1 / 6 |
| **ShadowLights_10000** street | 14.16 → 2.17 (−85%) | 1.69 → 0.71 | 1.00 → 0.19 / 0.35 → 0.06 | 11,053 / 360,036 | 1 / 6 |
| Lighting (36 shadow views, 201 objects) | 0.58 → 0.58 | 0.36 → 0.35 | 0.02 → 0.02 / 0.03 → 0.02 | 1,242 / 7,236 | 3 / 3 |
| ShadowTowers courtyard (off-screen towers, masked cards) | 0.51 → 0.46 (−10%) | 0.27 → 0.24 | 0.07 → 0.05 | 1,529 / 1,844 | 3 / 3 |
| ShadowTowers ground | 0.52 → 0.49 (−6%) | 0.30 → 0.27 | 0.06 → 0.03 | 438 / 1,844 | 3 / 3 |
| Animated (273 skinned characters), editor | 0.79 → 0.77 | 0.57 → 0.55 | 0.33 → 0.31 | 1,088 / 1,092 | 3 / 3 |
| Animated in Play | 0.45 → 0.17 (−63%) | 0.54 → 0.28 | 0.33 → 0.07 | 116 / 1,092 | 3 / 3 |
| Mixed_5000 in Play | 0.60 → 0.57 (−6%) | 0.92 → 0.34 | 0.74 → 0.15 | 4,148 / 19,820 | 3 / 3 |
| Mixed_25000 in Play | 3.42 → 2.97 (−13%) | 3.94 → 1.16 | 3.50 → 0.75 | 18,852 / 99,100 | 6 / 1 |
| Static, Static view 1 | 0.42 → 0.44 / 0.41 → 0.40 | 0.20 → 0.20 / 0.19 → 0.18 | 0.05 → 0.05 | 1,562 / 1,604 | 3 / 3 |

Play runs in real time, so S3 and S4 render different simulation frames; Play rows compare like for like only approximately. Static, moving and orbiting camera paths are covered by the parity sweeps below, not timed.

### Where the shadow CPU time goes (S4, all runs)

| Scene / view | Casters collected / total | Collect ms | Query ms (all views) | Batch ms (all views) | Record ms | Draw-list build S3 → S4 |
|---|---|---|---|---|---|---|
| Vis_10000 all | 10,000 / 10,000 | 0.53 | 0.04 | 0.07 | 0.01 | 1.78 → 1.89 |
| Vis_10000 none | 1,146 / 10,000 | 0.10 | 0.03 | 0.01 | 0.01 | 0.60 → 0.20 |
| Vis_25000 all | 25,000 / 25,000 | 1.38 | 0.09 | 0.18 | 0.02 | 4.89 → 5.31 |
| Vis_50000 all | 50,000 / 50,000 | 3.29 | 0.11 | 0.43 | 0.03 | 13.21 → 13.97 |
| Vis_50000 none | 10,654 / 50,000 | 1.18 | 0.16 | 0.08 | 0.02 | 5.27 → 1.78 |
| Outdoor_50000 eye | 19,321 / 50,000 | 1.60 | 0.16 | 0.17 | 0.03 | 8.69 → 6.47 |
| Indoor_25000 corner | 25,600 / 25,600 | 1.35 | 0.18 | 0.22 | 0.02 | 5.11 → 5.72 |
| ShadowLights_10000 overview (36 views) | 7,701 / 10,001 | 0.46 | 0.51 | 0.43 | 0.02 | 13.78 → 1.84 |
| Mixed_25000 in Play | 9,752 / 24,775 | 0.67 | 0.31 | 0.09 | 0.03 | 3.06 → 2.56 |
| Geometry 1 | 4,542 / 10,001 | 0.25 | 0.10 | 0.05 | 0.01 | 0.86 → 0.78 |

- **Collection** (material resolution and batch keys) now covers only casters some view keeps; with every caster kept it costs what S3 paid.
- **Queries** cost 0.03–0.5 ms per frame across all views. Moving records (Mixed in Play) are tested linearly per view.
- **Batching** costs about 2 ns per caster item per view, without hashing (one grouping per frame).
- **Fully visible views** pay query plus batching (0.1–0.6 ms) on top of S3's collection. That is the CPU regression in the summary.
- **CPU memory** for culling: 0.8 MB at 10,000 objects, 4.1 MB at 50,000 (4 views), 5.4 MB with 36 views. Buffers keep the size of the largest scene loaded in the session. No GPU memory is added.

### Development during S4

The first S4 version filtered the full caster list and rebuilt batches per view, which cost 15–28% more CPU than S3 in fully visible 5k–25k views. Two changes closed most of that gap: grouping the casters once per frame for every view (no hashing per view), and querying all views before collection, so draw items are built only for casters some view kept. Mixed_25000 Play went from +19% CPU against S3 to −13%.

## Tests

| Test | Covers |
|---|---|
| `TestCascadeCasters` | An off-screen caster above the camera whose shadow lands in view is kept by its cascade; a caster straddling cascades 0 and 1 is kept by both; a caster behind the camera outside every cascade is culled; a 1 km ground slab is kept everywhere; unusable bounds are always kept; Off keeps everything; a degenerate matrix culls nothing; a moving caster and a moving sun are followed. Spatial, linear and off each checked. |
| `TestLocalLightCasters` | Point light faces and a spot light: face membership, face boundaries, objects beyond the range, a nonuniformly scaled rotated plank reaching into range, unusable bounds, Off keeping only the range test, a moving light. |
| `TestRandomizedShadowViews` | 440 cascade, spot and point-face views over a churning scene (create, destroy, move, hot reload of a mesh's bounds): spatial equals linear in every view and every object with a sampled point inside the clip volume (and range) is kept. **0 mismatches, 0 missed.** |
| `TestCascadeReceiverPlanes` | 24 cascades from random cameras and suns. Caster samples inside a cascade are marched along the light; every one whose ray reaches a receiver must be kept, with no margin. **0 missed**, 128 planes added, 904 kept of the 1,952 the cascade boxes alone keep. Degenerate input adds no planes. |
| `TestShadowBatchMembership` | Per-view batches contain only kept instances (8 instances over 6 point faces instead of 600); instancing off gives one batch per instance; a shared grouping (`BuildVisible`) equals batching each view's filtered list for 12 views × both instancing modes; scene switch and reset leave no stale slots. |
| Full suite | **85/85 pass in Release and in Debug** on the final code |

## Image parity: culling off vs spatial vs linear

Method, as in S2 and S3:
- Real editor, under `VK_LAYER_KHRONOS_validation` (errors and warnings to file) and `HEPHAESTUS_RENDER_SCENE_VERIFY=1`.
- At each waypoint and an orthographic top view: capture with `renderer.set_shadow_culling off`, then `spatial`, then `linear`, and compare decoded pixels.
- Animated content: stepped Play, so all captures render the same simulation frame.

| Content | Result |
|---|---|
| 18 scenes, 56 views (perspective waypoints and orthographic tops): Static, Geometry, Lighting (36 local shadow views), Animated, ShadowLights_10000, ShadowTowers, Vis_5000, Vis_50000, Outdoor_10000, Outdoor_50000, Indoor_5000, Indoor_25000, Transparent, Materials_2000, Static_RT and Lighting_RT (ray tracing), MultiMaterialRuntimeTest, EnvironmentReflectionTest | **pixel-identical**, off = spatial = linear, in every view. Culling submitted 505,481 of the 2,177,224 instances off drew |
| Camera sweeps: 24 steps through Outdoor_10000 (moving and turning) and a 24-step rising orbit inside ShadowTowers (alternately facing the towers and the open courtyard, so the tall casters are behind the camera half the time) | **pixel-identical at every step** |
| Moving light and casters: 6 steps moving a shadowed point light and a prop in ShadowLights_10000; 6 steps moving a tower in ShadowTowers | **pixel-identical at every step** |
| Stepped Play: Animated (273 skinned characters), Mixed_5000 and Mixed_25000 (physics, scripts), 3 frames each | **pixel-identical** |
| Off-screen casters, cascade transitions, alpha-tested casters | covered by ShadowTowers (towers outside the frame casting into view, masked cutout cards with sun-shaped holes in their shadows), the sweeps (casters crossing cascades as the camera moves) and the orthographic views |
| Probe GI (Static_GI, Lighting_GI, 6 s settle) | off vs on max 3 / 6 on 0.0013% / 0.022% of pixels; off vs off, captured apart: max 3 / 5 on 0.0008% / 0.014%. The same temporal probe noise as in S3 |
| **Debug editor** (Debug build, validation layers): Static, ShadowTowers, Transparent, MultiMaterialRuntimeTest, Lighting (perspective and ortho), stepped Play of Animated | **pixel-identical**, off = spatial = linear (17 pairs) |

In total, 142 capture pairs, all identical. Captures differ visibly from step to step, so the shadows, the movement and the cutouts are in them.

## Editor, lifecycle and package validation

| Check | Result |
|---|---|
| All Release and Debug editor sessions above | **0 validation messages, 0 verify differences, 0 fatal log lines** |
| Scene switching: Vis_25000 ↔ Empty, 8 cycles | 25,000 casters and 34,464 submitted instances after every load, 0 casters after every unload, culling memory steady at 1.4 MB |
| Repeated Play: 5 cycles of Animated | identical shadow statistics on every cycle (1,088 of 1,092 caster records kept, 124 batches) |
| Hot reload: a sunlit model reimported from a different source pack | the model changes (10% of pixels differ before vs after); culling off vs on is pixel-identical both before and after |
| Clean shutdown | every session without a save prompt closed without being killed. Sessions that edited a scene (moving lights, hot reload) stopped at the "save changes?" prompt and were closed by the script, as in S2 and S3 |
| **Development package** of the S2 package project plus ShadowTowers, ShadowLights_10000 and Geometry (11 scenes) | genuine Development package: the player is byte-identical to `Debug/HephaestusGame.exe`. Each scene ran 15 s with `HEPHAESTUS_SHADOW_CULLING=off` and again with `spatial`, under validation and verify: **exit code 0, 0 validation messages, 0 verify differences, no fatal lines** in all 22 runs |
| **Release package**, same scenes | player byte-identical to `Release/HephaestusGame.exe`; same results in all 22 runs. The runtime stats log shows culling working in the package: Geometry 40,004 → 8,050 caster records kept, sun shadow GPU 5.95 → 2.01 ms; Vis_25000 100,000 → 19,275, 6.92 → 1.71 ms; ShadowLights_10000 49,348 → 19,605 (36 views) |
| Debug and Release builds | both build without warnings; 85/85 tests in each |

Packages were checked through their logs, not captures: MCP automation is not compiled into packages by default (`HEPHAESTUS_RUNTIME_AUTOMATION`), so `renderer.set_shadow_culling` in a package was not exercised; the environment variable was. Several heavy scenes in the Development (Debug) player did not log a stats line within 15 s under validation, so their culling numbers come from the Release package only. Package frame times were not measured.

The editors were validated by automation (MCP), not by a person using them by hand. The Debug editor took 141 s to answer automation after start, as recorded in S3; it did not block validation and was not investigated.

## Diagnostics

| Value | Where |
|---|---|
| Mode, views, caster records, casters collected, eligible / kept / culled caster records (summed over views), submitted instances, batches, fallback records | `renderer.profile` (median, p95 and so on), per-frame JSON, `renderer.get_stats`, runtime `[RenderStats]` log |
| Shadow draws and triangles recorded; collection, query, batching and recording time; extra CPU memory | same |
| Per view: kind, cascade or face, atlas tile, eligible / kept / culled records, submitted instances, batches, fallback, boxes tested, triangles, query and batch ms | `renderer.get_stats` → `shadowViews` |
| GPU time per shadow pass | existing `directionalShadow` and `localShadows` timestamps |
| Overlay | "Shadow casters kept/eligible" in the editor viewport stats |
| Toggle | `renderer.set_shadow_culling {mode}` and `HEPHAESTUS_SHADOW_CULLING`, independent of `renderer.set_visibility` and `renderer.set_instancing` |

## Limitations

- **Culling is per record.** A large object (terrain, a long floor) is one box, kept by every view it touches, and draws all its triangles there. Splitting large meshes is not part of S4.
- **Receiver planes need one shadowed sun and a perspective main view.** With several shadowed suns (pre-existing mismatch above) or an orthographic main view, cascades are culled by their clip volume only. That is still exact, but culls less.
- **Second viewports.** Receiver planes come from the frame's main view. A second editor viewport renders its own frame, with its own matrices, so this holds, but only one main view per frame is supported.
- **Moving objects.** Moving records sit in the spatial index's linear list (S2), so every shadow view tests them all. In Mixed_25000 Play this is the main part of the 0.37 ms of shadow queries (4 views).
- **No shadow caching**, no static and dynamic split (S4 B), no GPU-driven culling, no occlusion culling.
- **Pre-existing, not fixed:** tall casters beyond a cascade's depth range cast nothing; several shadowed suns disagree between drawing and sampling.
- **Not measured:** GPUs other than the RTX 4090; packaged frame timings beyond the stats logged in the package runs; an interactive manual session.

## I1 recommendations

- **Persistent material registry first.** After S4, the largest shadow CPU cost is collection of the casters that some view keeps: resolving each caster's materials by path every frame (`resolveMaterialForSlot`) to choose masked or opaque pipelines and batch keys. It is the same per-object material work that dominates main-pass preparation (S3 report: 5.7 ms collection plus 3.6 ms material entries at 50k). Resolving materials once per record change, not per frame, removes it from both passes.
- **Cache caster draw items per record.** The shadow batch key (pipeline, masked material entry, buffers, index range, bone set) changes only when the record, its mesh or its materials change. With I1's registry, each record can keep its caster items and the frame only gathers them for kept records.
- **Keep per-view culling as is.** Queries cost 0.03–0.5 ms per frame across all views in these scenes; batching per view about 1–2 ns per item. Neither justifies GPU-driven culling yet.
- **Consider moving objects in the index** only if a project with thousands of moving shadow casters shows the linear list dominating (S2 recommendation, unchanged).
- **Static shadow caching (S4 B)** remains the next shadow GPU win where lights and most geometry are static; it needs the same per-view caster lists S4 now produces.

