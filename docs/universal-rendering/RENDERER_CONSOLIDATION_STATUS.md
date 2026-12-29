# Renderer Consolidation: status and results

Updated 2026-12-29. Companion to the [integration design](RENDERER_CONSOLIDATION_PLAN.md). "Universal" is 19839aa, "Foundations" is 971d813.

| Milestone | State |
|---|---|
| C0 Baselines | Done |
| C1 Preparation | Done: d855130 |
| C2 Merge to 3f34e33 | Done: e33c3fe, fixes in 938f99d |
| C3 Merge to 515521d | Done: e232229 |
| C4 Merge to ca1c9a0 | Done: 38b058c |
| C5 Merge to 24a4174 | Done: c4f1f69, improvements up to f9672c1. See [C5](#c5) |
| C6 Merge to 754fa92 | Done: 902d536, improvements up to 2d68168. See [C6](#c6) |
| C7 to C9 | Not started. Work is stopped for review |

## Approved decisions

| # | Decision |
|---|---|
| Q1 | Staged merges on one integration branch. Local commits only |
| Q2 | FrameScene stays only as the input format of standalone applications. RenderScene is the authoritative representation. The adapter keeps object identities, GPU resources, material caching and motion history, and does not rebuild the scene each frame |
| Q3 | Renderers live in `HephaestusFoundation`, independent of Runtime, EditorCore and the ECS. Future renderers stay optional |
| Q4 | `graphics.json` is canonical. One versioned migration from `graphics.ini`, which is kept until it succeeds and can never overwrite newer JSON |
| Q5 | Existing projects keep their effective RTGI. New projects on Standard Fidelity may get RTGI at High on supported hardware; Standard Performance is off by default. Custom quality can set it separately |
| Q6 | Universal's profile definitions stay. Foundations' Medium migrates with its effective ray tracing behaviour; explicit overrides are kept |
| Q7 | 1.0 is the shadow strength of newly created lights. Stored values are kept, and stored lights without one keep 0.7. Modeler's look is kept separately |
| Q8 | Unreal Bridge is integrated separately afterwards |

The RenderScene library split moved from C1 to the stage that needs it (C8).

## C2: what was replaced or moved

Every line that 971d813's history adds up to 3f34e33 was compared with the merged files. Lines that are not there have one of these equivalents:

| Foundations change | Merged as | State |
|---|---|---|
| Material slots shared per frame, 1,024 limit | Persistent `RenderMaterialRegistry` entries | Replaced |
| `buildMaterialUBO` lightmap and layer packing | `CompileStandardMaterial`, `PackLayer` | Replaced |
| Layers inside `MaterialUBO` (736 bytes) | Interned parameter blocks, binding 9; the block is 224 bytes | Replaced |
| `useLightmap` in the shader block | Lightmap slot 0 means none | Replaced |
| `warmFrameTextures`, `warmMaterialTextures` | Materials are resolved and descriptors written before the frame's set is bound | Replaced |
| Idle texture slots found by last drawn frame | Same, plus release of cached materials nothing uses | Extended |
| `EngineFrameRenderer::UploadDynamicMesh`, `ReleaseDynamicMesh` | `Meshes().UploadDynamicMesh`, `ReleaseDynamicMesh` | Replaced |
| Material file reading in the renderer and material editor | `UniversalMaterial` version 2 | Replaced |
| Layer functions copied into two shaders | `shaders/material_layers.glsl` | Shared |
| Lit-path tests for each unlit feature | One unlit bit in the material block | Replaced |
| `.hemshader` interface version 2 | Version 5 (C4) | Replaced; see "Compiled material shaders" below |
| Render target colour image without transfer usage | Usage added | Fixed (validation error in Foundations) |
| Default shadow strength | Not in this range | Q7, with the stage that brings it |

No open rows.

## Tests

- C1: 92 of 92. C2: 99 of 99 (Universal's 92 and Foundations' 7 in this range), Release.
- Editor, game runtime, launcher and packaging tool build. In the editor, three scenes were opened, played and stopped through its automation server.
- Feature scene, packaged, both renderers, Vulkan validation layer: no errors.
- Modeler baseline (e81dfb8 with 971d813): builds, 2 of 2 tests pass, starts and draws its viewport. It cannot build against C2: `Hephaestus::Foundation` and `Hephaestus::QtViewport` arrive in C8.
- Not run: Debug build, Linux, macOS, AMD, Intel.

## Performance, C2 against Universal

Packaged Release, 1080p, quality High, RTX 4090, still and moving cameras, 13 scenes, both renderers, 3 interleaved rounds, medians. Milliseconds.

| Scene | Renderer | Frame | Scene sync | Render CPU | GPU |
|---|---|---|---|---|---|
| Materials 5,000 | Fidelity | 0.507 to 0.511 (+0.8%) | 0.232 to 0.242 | 0.248 to 0.247 | 0.060 to 0.057 |
| Materials 5,000 | Performance | 0.481 to 0.496 (+3.1%) | 0.229 to 0.243 | 0.231 to 0.232 | 0.042 to 0.040 |
| Mixed 5,000, moving | Fidelity | 1.147 to 1.178 (+2.7%) | 0.409 to 0.426 | 0.327 to 0.329 | 0.130 to 0.136 |
| Mixed 5,000, moving | Performance | 1.130 to 1.146 (+1.4%) | 0.402 to 0.417 | 0.290 to 0.294 | 0.115 to 0.114 |
| Outdoor 10,000, moving | Fidelity | 0.963 to 0.980 (+1.8%) | 0.307 to 0.319 | 0.627 to 0.626 | 0.267 to 0.268 |
| Outdoor 10,000, moving | Performance | 0.923 to 0.940 (+1.8%) | 0.322 to 0.336 | 0.574 to 0.565 | 0.215 to 0.212 |
| 25,000 objects, moving | Fidelity | 1.716 to 1.732 (+0.9%) | 0.539 to 0.562 | 1.114 to 1.120 | 0.720 to 0.751 |
| 25,000 objects, moving | Performance | 1.631 to 1.674 (+2.7%) | 0.534 to 0.545 | 1.039 to 1.042 | 0.615 to 0.597 |

- Frame time is within 3.1% everywhere, and within 0.5% in the small scenes.
- The 99th percentile passed the 5% limit in two small scenes, both in Fidelity (Transparent +5.3%, ShadowTowers +6.6%, 0.03 to 0.04 ms). The run before measured +4.5% and +0.2%, and values vary by about 5% either way, so this is read as noise.
- **Scene sync costs 2 to 7% more**, at most about 0.02 ms at 25,000 objects: components carry new fields that every synchronisation compares.
- **Fidelity GPU time rises 4 to 5% in the instanced scenes** (0.007 to 0.031 ms). It is in the sun shadow pass and stays with Universal's shader binaries, and C2 read it as the vertex growing from 44 to 52 bytes. **That was wrong**; see "Sun shadow pass" below.
- Allocated GPU memory is unchanged. Process GPU memory: +3 MB in Fidelity (1.1%), unchanged in Performance apart from steps of 8 MB seen on both sides. Load times are equal. No pipeline was built while drawing.

## Pictures

Still scenes (Static, Lighting, Transparent, ShadowTowers, Materials 5,000, Outdoor 10,000): **no pixel differs** from Universal in either renderer. Animated and Mixed differ only at the characters, whose pose depends on the time of capture. The feature scene matches Foundations except for shadow strength and filtering (Q7) and the phase of an animated layer.

## C0: Foundations' temporal resolve

Foundations against Universal, frame CPU and GPU, native resolution:

| Scene | Universal Fidelity | Foundations Medium | Medium, temporal off | Foundations High |
|---|---|---|---|---|
| Static | 0.06 / 0.059 | 0.45 / 0.174 | 0.46 / 0.104 | 0.53 / 0.431 |
| Lighting | 0.150 / 0.104 | 2.43 / 0.338 | 2.40 / 0.289 | 2.41 / 0.649 |
| Animated, moving | 0.121 / 0.113 | 0.316 / 0.201 | 0.298 / 0.141 | 0.465 / 1.955 |
| Shadow towers, moving | 0.087 / 0.137 | 0.536 / 0.265 | 0.548 / 0.223 | 0.608 / 1.268 |
| 25,000 objects, moving | 1.11 / 0.718 | 21.8 / 6.39 | | 26.6 / 7.66 |

GPU memory: 269 to 296 MB in Universal Fidelity, 528 MB in Foundations Medium, 668 to 924 MB in Foundations High. Foundations' GPU clock falls in scenes limited by the CPU, so its GPU times in large scenes are not comparable.

## Open points

See "Remaining risks" at the end. The three points listed here after C2 are closed: inline materials save their lightmap and layers, the asset index lists their textures (938f99d), and the Lighting scene's CPU cost is explained below.

---

# C3 and C4

## Questions from the C2 review

**Sun shadow pass.** Builds that differ only in vertex size and in where buffers land in GPU memory were compared. The pass moves by about 12% either way with buffer placement and does not follow vertex size. The later runs agree: against Universal it is 10% faster in Static, 8% faster in Materials 5,000 and 6% slower in Mixed 5,000, with one binary. No shadow stream or reduced layout was added: there is no evidence it would help.

**Repeated limits (10 rounds).** The scene synchronisation cost was real, 5 to 10%: a generated comparison of the grown `MaterialComponent`. A hand-written comparison that tests the likely fields first removed it. The other values over the limits were variance.

**Foundations' Lighting scene, 2.4 ms of CPU.** 2.1 ms is `BuildLightGrid`, timed alone on the scene's 32 lights: every frame it allocates one vector per cell, 15,360 cells. It arrives with C5, so it is not in the renderer yet. A flat two-pass version gives the same output in 0.54 ms, and lights that did not change need no rebuild at all.

## Compiled material shaders

`.hemshader` interface is version 5: C4 adds binding 10 (the view's previous frame) and a second specialization constant. Version 4 programs of this branch keep drawing. Foundations' files use the same numbers for a different layout, so they are recognised by the layout. The editor compiles them again from the material graph when a project opens, and packaging does the same. A file that cannot be compiled again is reported by name with what to do; until then its material draws with the standard surface.

## C4: how the pieces were joined

| Topic | Result |
|---|---|
| Render pass order | One pass, as before, unless bloom or a history needs the finished scene; then scene pass, temporal resolve, tone map and overlays |
| Temporal resolve | One shared pipeline, one history per view (main and each camera view). It exists only while `temporal` or `screenSpaceReflections` is on. History drops on scene change, on a different surface depth and off screen |
| Render scale | The resolve works on the scaled part of the targets. Native resolution stays the default. It does not upscale, and no profile turns it on |
| GI grids, ray-traced reflections | Created when switched on, freed when switched off. Standard Fidelity with ray tracing only |
| Surface shader | New lighting is behind a specialization constant, so pipelines without it do not contain it |
| Quality | Foundations' tiers became five settings in Universal's profiles: `softSunShadows`, `temporal`, `dynamicGi`, `rayTracedReflections`, `screenSpaceReflections`. `RenderQuality` and its files are gone; its Lua functions stay as other names for the profile |
| Older projects | A stored Default Visual Quality becomes profiles that draw what it drew, written to `graphics.json` when the editor first opens the project, or into the package. The old file is not changed |
| Older players | `graphics.ini` is read only while there is no `graphics.json`, and is kept |
| New projects | `dynamicGi` 1 in High and 2 in Ultra; does nothing on Standard Performance |
| Shadow strength | 1.0 for new lights, stored values kept, 0.7 for stored lights without one, in scenes and prefabs |
| Frame timing | Universal's profiler. Foundations' `GpuFrameTimer` and pipeline cache were left out as duplicates; its `--benchmark` and `render.stats` now read Universal's samples |

Fixed on the way: animated characters rewrote a descriptor set that an earlier frame was still using (also in Foundations, found by the validation layer), and Standard Performance packages carried three ray tracing shaders.

## Tests

- Release: C3 99 tests and C4 102 tests, all pass. Every unique test of both branches in this range is kept; the tier tests moved into `GraphicsSettingsTests`.
- **Pictures, everything off:** Static, Lighting, Transparent, ShadowTowers, Materials 5,000 and Outdoor 10,000 differ from Universal and from C3 by **no pixel**, in both renderers. So does the feature scene against C3.
- **Packaged:** temporal, half render scale, both together, screen-space reflections with and without temporal, soft shadows off, GI at both levels, ray-traced reflections, and all of it with an animated character, in both renderers. Ray tracing disabled by environment variable starts and draws.
- **Editor**, isolated from the personal configuration: both renderers with four camera views, a preview, outlines and Play; an older project imported once.
- **Vulkan and synchronisation validation:** no message in 8 packaged configurations, in 3 editor runs, and while a script switched every setting on and off during play.
- Not run: Debug build, Linux, macOS, AMD, Intel. The viewport's quality menu and the Graphics page were not clicked through. Ghosting behind fast objects was not measured.

## Performance

Packaged Release, 1080p, quality High, still cameras, RTX 4090, 6 interleaved rounds, medians in milliseconds. New features off. Changes are C4 against Universal, then C4 against C3.

| Scene | Renderer | Frame | Slowest 1% | Render CPU | Scene sync | GPU |
|---|---|---|---|---|---|---|
| Static | Fidelity | 0.310 (-0.2, +0.0%) | 0.559 (-0.6, -1.8%) | 0.069 (+8.2, +13.3%) | 0.019 (-1.5, +2.9%) | 0.058 (-1.9, +0.6%) |
| Lighting | Fidelity | 0.359 (+0.4, -0.2%) | 0.572 (-2.2, -4.0%) | 0.151 (+1.0, +0.6%) | 0.012 (-4.0, -0.4%) | 0.106 (+1.6, -0.9%) |
| Animated | Fidelity | 0.472 (+0.7, +1.0%) | 0.690 (+0.6, -0.1%) | 0.106 (+3.2, +2.1%) | 0.109 (-0.8, +0.4%) | 0.113 (+0.5, -0.2%) |
| Materials 5,000 | Fidelity | 0.489 (-0.4, +0.4%) | 0.670 (+1.9, +1.1%) | 0.246 (+0.3, +0.7%) | 0.223 (-2.1, -0.3%) | 0.058 (-3.5, +0.5%) |
| Transparent | Fidelity | 0.330 (+0.4, -0.1%) | 0.573 (+0.1, -2.2%) | 0.079 (+4.9, +3.5%) | 0.028 (-1.0, +0.2%) | 0.078 (+1.9, -0.3%) |
| Shadow towers | Fidelity | 0.378 (+0.5, +0.1%) | 0.621 (+6.8, +1.8%) | 0.074 (+3.9, +1.2%) | 0.022 (-1.1, -0.7%) | 0.125 (+1.3, +0.1%) |
| Mixed 5,000 | Fidelity | 1.144 (+1.6, +0.5%) | 1.688 (+3.5, +1.3%) | 0.337 (+2.1, +1.0%) | 0.417 (+0.8, +0.1%) | 0.169 (**+4.6**, +1.7%) |
| Outdoor 10,000 | Fidelity | 0.957 (+2.7, +1.0%) | 1.288 (+3.2, -0.4%) | 0.621 (+2.2, +0.9%) | 0.316 (+3.0, +0.2%) | 0.268 (+1.9, +0.3%) |
| Static | Performance | 0.292 (-0.1, +0.0%) | 0.585 (+2.1, -1.1%) | 0.058 (+3.3, -5.8%) | 0.019 (-4.3, -1.8%) | 0.040 (-1.0, +0.0%) |
| Lighting | Performance | 0.319 (+0.5, -0.1%) | 0.577 (+3.5, +0.1%) | 0.103 (+6.3, -0.7%) | 0.012 (-1.4, -3.3%) | 0.067 (+1.9, +0.1%) |
| Animated | Performance | 0.483 (-0.0, +1.9%) | 0.689 (-0.1, +0.4%) | 0.100 (+3.3, +0.5%) | 0.124 (+0.8, +3.7%) | 0.094 (+1.0, -0.1%) |
| Materials 5,000 | Performance | 0.480 (+0.7, +0.8%) | 0.657 (+2.8, +0.7%) | 0.233 (+1.6, +0.7%) | 0.227 (-0.9, +0.2%) | 0.040 (-4.1, +0.1%) |
| Transparent | Performance | 0.309 (+0.5, -0.0%) | 0.574 (-1.4, -0.1%) | 0.074 (+3.9, -0.3%) | 0.028 (-2.4, -0.5%) | 0.057 (+2.8, -0.2%) |
| Shadow towers | Performance | 0.326 (+0.7, -0.0%) | 0.594 (+2.9, +3.5%) | 0.069 (+4.1, +0.6%) | 0.022 (-0.9, -0.7%) | 0.074 (**+3.3**, -0.0%) |
| Mixed 5,000 | Performance | 1.105 (+0.5, -0.8%) | 1.665 (+0.7, +1.7%) | 0.302 (+1.3, -1.3%) | 0.415 (+1.5, -0.5%) | 0.138 (-2.6, +0.3%) |
| Outdoor 10,000 | Performance | 0.909 (+2.1, +0.2%) | 1.211 (+1.8, -0.2%) | 0.564 (+1.2, +0.5%) | 0.327 (+4.9, +0.2%) | 0.213 (-0.6, +0.0%) |

- **C4 against C3 is within every limit except three small values:** render CPU in Static (+0.008 ms; Performance moved the other way) and Transparent (+0.003 ms), and scene sync in Performance's Animated scene (+0.005 ms). C4 does not touch the paths behind them when its features are off.
- **Against Universal, small increases have accumulated.** Frame time is within 2.7% everywhere. These pass the original limits:
  - Render CPU is 3.2 to 8.2% higher in nine scene and renderer pairs, all of them small scenes: 0.002 to 0.006 ms each. Five of the nine were already there in C3.
  - GPU: Mixed 5,000 in Fidelity +4.6% (the sun shadow pass, buffer placement) and Shadow towers in Performance +3.3%. Both repeated in two runs.
  - Scene sync in Outdoor 10,000, Performance: +4.9%; the run before measured +1.7%.
  - Slowest 1% in Shadow towers, Fidelity: +6.8%; the run before measured +2.3%, so this is read as variance.
- **The main scene pass is up to 6% slower than Universal**, 0.001 to 0.007 ms, in nearly every scene and both renderers. C2 and C3 brought it (lightmaps, layers, deformation, animation); C4 added nothing measurable. The compiled surface shader grew from 75 to 99 KB by C3 and to 126 KB with C4.
- **GPU memory allocated by the renderer is identical to Universal in every scene.** Process memory is equal in Fidelity and about 6 MB higher in Performance (3.9%), in steps of 8 MB.
- Scene load times are equal within 3 ms. No pipeline was built while drawing. The renderer starts in 453 ms against 425 (Fidelity) and 442 against 420 (Performance), 5 to 7% more, nearly all from C3 and before.

### What the new features cost

Fidelity, High; milliseconds of GPU time, and memory added to the scene's own.

| Setting | Static | Lighting | Animated | Mixed 5,000 | Outdoor 10,000 | Memory |
|---|---|---|---|---|---|---|
| All off | 0.058 | 0.106 | 0.113 | 0.169 | 0.267 | |
| Temporal | 0.092 | 0.140 | 0.146 | 0.186 | 0.293 | +64 MB |
| Temporal and screen-space reflections | 0.118 | 0.143 | 0.147 | 0.195 | 0.295 | +64 MB |
| GI 1, reflections 1, temporal | 0.373 | 0.486 | 1.739 | 0.705 | 0.950 | +99 MB; Mixed +227, Animated +483 |
| GI 2, reflections 2, temporal | 0.467 | 0.568 | 1.730 | 0.709 | 0.916 | +195 MB; Mixed +323, Animated +579 |

In Performance, temporal costs 0.024 to 0.030 ms and 64 MB.

Ray tracing characters is expensive: up to 64 are posed and their structures refitted every frame, which takes 1.4 ms and 384 MB in Animated, and raises the slowest 1% from 0.7 to 3.9 ms. In Outdoor 10,000, render CPU rises by 0.7 ms a frame while the scene is traced: the instance list is built again every frame, changed or not.

## Remaining risks

As of C4. The ones on motion vectors, per-frame instance lists and the pipeline cache are closed in C5.

- The increases against Universal above are small but real, and five merges are left.
- The surface pass is the shared hot path of every later merge. Its growth is the number to watch.
- Temporal accumulation has no motion vectors. Moving objects rely on colour clamping and can leave faint trails. Render objects keep their previous transforms from C3, so a velocity buffer can be added without changing the scene.
- The GI grids follow the main camera. Camera views share them and get plain ambient light outside.
- Ray-traced reflections show material colours, not textures, as in Foundations.
- A Foundations project that never stored a quality tier looks like a Universal project and opens with the new lighting off. Turn it on in Project Settings, Graphics.
- The pipeline cache keeps programs of every build that ran on the machine. After these tests it is 87 MB, and loading it makes the start about 140 ms slower than without it. Universal's design; it needs a size limit.
- One GPU and one vendor.

## Recommendations for C5

1. Bring the light grid in with the flat build and rebuild it only when lights or its settings change. Measure it against Universal's per-pixel light culling for scenes within 16 point and 16 spot lights, and keep that path if it is faster there.
2. Do not scan every mesh for emissive materials each frame. Take emissive objects from the render scene's change list.
3. Set a budget for the surface pass before merging: no more than 3% over C4 with the new features off, and put new lighting behind specialization constants as C4 does.
4. Look at the surface shader once, early in C5: moving lightmap and layer code behind a constant is the likeliest way to win back the accumulated 3 to 6%. Measure it before keeping it.
5. Keep the ray-traced instance list between frames, and pose only characters that moved or are near, before RTGI is recommended for scenes with many characters.
6. Limit the pipeline cache's size.

---

# C5

Foundations' 24a4174 is merged: animation, Sequencer, motion vectors, FSR 1 and 3.1, dynamic resolution, light grid, mesh levels and benchmark mode. C6 followed.

| Commit | Change |
|---|---|
| c4f1f69 | The merge |
| 9bdd053 | Light grid built flat, and only when a light changes |
| 72f6700 | Ray-traced scene kept between frames, characters refitted from a shared structure |
| d0ea127 | Smaller device memory blocks; the used part is reported |
| d2e9e4f | Equal vertices merged when a mesh is uploaded |
| a68cd00 | Pipeline cache per application, with a size budget |
| 0962525 | Traced-shadow code left out of the surface shader until a light traces |
| 9ad103d | Temporal resolve: history kept at edges, sharper, faster after cuts |
| bae585c | Mesh level and motion work skipped when off |
| 968cfbf | The editor compiles in Debug again |
| f9672c1 | Sequencer no longer refreshes the Inspector without end |

All measurements are packaged Release, RTX 4090, native resolution and quality High unless stated, with interleaved rounds and medians. Isolated settings and cache folders were used. Unless stated, the numbers are from 9ad103d; bae585c only removes CPU work from it and was measured in Outdoor only. The last two commits touch only the editor.

## C5: what was replaced or moved

Lines added by 24a4174 and not found literally in the merged files were compared. There are 1,158 of 19,874, all of them in renderer, settings and startup code. Nothing is missing from the animation, Sequencer, asset and automation files.

| Foundations change | Merged as | State |
|---|---|---|
| Motion list filled during drawing from maps of last frame's matrices | Render objects' previous transforms, gathered with the draw lists | Replaced |
| Last pose kept per character in a second buffer and descriptor set | Same data, kept only while a setting needs motion | Moved |
| Temporal history, motion, FSR and post effects as single renderer members | `TemporalHistory` and `recordPicture`, one per view, created only when used | Replaced |
| `buildLightGrid` every frame, one vector per cell | Flat two-pass build, on change only | Replaced |
| Instance batching with its own buffers, staging and sets | Universal's instanced draw lists. `--no-batching` stays | Replaced |
| Mesh level per draw, remembered in a map | Chosen while the draw lists are built; the `meshDetailError` setting | Replaced |
| `UpscaleSettings`, `UpscaleMode` and their part of `RenderQuality` | `renderScale`, `temporal`, `upscaler`, `dynamicResolution` and `targetFps` settings in `graphics.json`. Lua `setUpscaling`, `getUpscaling` and the command line options stay | Replaced |

No open rows.

## Light grid

CPU milliseconds for the grid step, before and after.

| Lights | Nothing moves | Camera moves | Every light moves |
|---|---|---|---|
| 32 | 1.054 to 0.084 | 1.070 to 0.096 | |
| 100 | 2.609 to 0.092 | 2.467 to 0.105 | 2.624 to 0.359 |
| 500 | 2.753 to 0.092 | 2.698 to 0.102 | 2.689 to 0.411 |
| 1,000 | 2.605 to 0.103 | 2.612 to 0.117 | |

The grid is rebuilt when a light record differs from the last build: moved, added, removed, or any changed value. Camera movement alone does not rebuild it. Pictures are identical to the original's.

## Emissive objects

24a4174 has no per-frame emissive scan. The scan that turns glowing materials into lights comes with C6 (ea1b464, 158129b). In C5 the only emissive data is in the traced instance list, and that now follows the render scene's change lists. C6 should attach its emissive list to the same change lists and must not port the scan. No second material registry was added.

## Main scene pass

The accumulated slowdown came mostly from traced-shadow code inside the surface shader. Every pixel paid for it on ray tracing GPUs, whether or not a light traced. It now sits behind the existing extended-lighting constant, so no new pipeline variants were added. The program is chosen when a scene loads; adding the first tracing light later rebuilds the pipelines once.

Main pass at 4K against Universal:

| Scene, Fidelity | Before | After |
|---|---|---|
| Static | +1.1% | -1.9% |
| Materials 5,000 | 0% | 0% |
| Outdoor 10,000 | +2.5% (0.2877 to 0.2949 ms) | -1.4% (0.2836 ms) |
| Lighting | +2.1% (0.1816 to 0.1853 ms) | -4.7% (0.1731 ms) |

**Standard Performance is not recovered.** Outdoor is +6.3% (0.1859 to 0.1976 ms; C4 was +8.0%) and Lighting +6.3% (0.1213 to 0.1290 ms). Lighting is 3.3% over C4, 0.004 ms, slightly over the 3% budget, and that part is the light grid. Leaving material layers out of the shader would give back about 3.8% in Outdoor (0.007 ms). That needs another shader variant, so it is left for a decision.

## Cumulative performance

1080p, 5 rounds. Changes are C5 against Universal, then against C4. Milliseconds.

| Scene | Renderer | Frame | GPU, against Universal | Main pass, against Universal | GPU memory allocated, Universal to C5 |
|---|---|---|---|---|---|
| Static | Fidelity | 0.308 (-0.5, -0.5%) | -2.5% | 0.029 (0 to -3.4%) | 205 to 157 MB |
| Lighting | Fidelity | 0.354 (-0.5, -0.8%) | -1.4% | 0.059 (0 to -3.4%) | 205 to 157 MB |
| Animated | Fidelity | 0.482 (+1.4, +2.3%) | -26.9% | 0.035 (0 to -3.4%) | 231 to 163 MB at most |
| Mixed 5,000 | Fidelity | 1.116 (+0.7, -2.0%) | -4.2% | 0.029 (0 to -3.4%) | 231 to 163 MB at most |
| Outdoor 10,000 | Fidelity | 0.987 (**+5.4**, +2.7%) | -3.3% | 0.123 (0 to -3.4%) | 231 to 163 MB at most |
| Static | Performance | -0.2% | | 0% | 100 to 52 MB |
| Lighting | Performance | +1.0% | | 0.045 (**+7.3%**) | 100 to 52 MB |
| Animated | Performance | +0.6% | | | 127 to 59 MB at most |
| Mixed 5,000 | Performance | +2.6% | | | 127 to 59 MB at most |
| Outdoor 10,000 | Performance | +2.9% | | 0.104 (**+8.5%**) | 127 to 59 MB at most |

- Process GPU memory: Fidelity 269 to 236 MB and 296 to 243 MB; Performance 153 to 135 MB and 180 to 141 MB.
- The slowest 1% is within +5.8% of Universal; the largest value is Outdoor, over the 5% limit.
- Outdoor's CPU cost came with the merge, in draw list building. After bae585c, 6 rounds: C4 0.621 ms, before 0.641, after 0.633 (+2.0%), with the frame at +2.0% over C4. That is inside the limit against C4. The other scenes were not measured again.
- Load times are equal. No pipeline was built while drawing.
- Pictures with new features off differ from Universal and C4 by at most 1 of 255 in Static, Lighting and Outdoor. Mixed differs at its characters, whose pose depends on the time of capture.

Foundations' Medium for comparison, frame time against Universal:

| Scene | Foundations | Universal |
|---|---|---|
| Static | 0.550 | 0.310 |
| Lighting | 2.505 | 0.358 |
| Animated | 0.607 | 0.485 |
| Mixed 5,000 | 6.302 | 1.131 |
| Outdoor 10,000 | 9.001 | 0.924 |

Foundations uses 528 MB of GPU memory there, Universal 269 to 296 MB. Quality levels are not equal, so this is orientation, not a like-for-like comparison.

## Editor frame rate

Packaged benchmarks could not see this one. With any object without a Timeline selected, the merged editor ran at **4 frames a second**, with one CPU core fully busy, against 50 to 56 in C4. Selecting such an object closed the already closed sequence. That was announced as a newly opened one, which rebuilt the Inspector, which selected the object again, without end. It now runs at 57 to 65, the display's limit. A test covers it.

Foundations had the same fault at 24a4174 and fixed it itself in ea1b464, so 971d813 does not have it. (An earlier version of this page said it did.)

## GPU memory

Used by the engine, MB above the base of 144 MB at 1080p and 231 MB at 4K. "Process" is what the driver reports for the whole process.

| Feature | 1080p | 4K |
|---|---|---|
| GI 1 | +67 | |
| GI 2 | +141 | |
| GI 2 and reflections 2 | +141 (process +282) | process +248 |
| Screen-space reflections | +34 | +128 |
| Temporal | +51 | +191 |
| FSR 1 with temporal | +101 (temporal's 51 included) | FSR 1 alone +191 |
| FSR 3.1 | +53 (process +207) | +199 (process +659) |

Turning ray tracing off returns the engine's memory exactly to its start (144.2 MB). The driver keeps about 138 MB of its own until the process ends.

### The 483 MB in the Animated scene

It was measured in C4 with GI 1, reflections and temporal. The large part was 384 MB for ray tracing characters: C4 built a separate, uncompacted structure for each character, kept 52 bytes per posed vertex, and gave each structure its own scratch memory. Now a character costs one compact copy of its mesh's structure (about 3 MB) and 0.41 MB of posed vertices. Characters of one kind share the structure their copies start from, and all share 1 to 4 MB of scratch memory.

### Characters

GI 2 and reflections 2 on, C4 to C5, 2 rounds. "Unique" means every character has its own mesh.

| Characters | Frame | GPU | Process memory | Tracing memory in C5 |
|---|---|---|---|---|
| 0 | 0.685 to 0.672 ms | | 505 to 506 MB | |
| 1 | 0.787 to 0.763 | | 532 to 545 | 6.6 MB |
| 5 | 0.873 to 0.793 | | 596 to 545 | 21 |
| 10 | 1.055 to 0.850 | 0.792 to 0.588 ms | 724 to 545 | 39 |
| 25 | 2.432 to 1.035 | 2.253 to 0.772 | 982 to 609 | 92 |
| 50 | 2.470 to 1.262 | 2.820 to 1.025 | 982 to 739 | 176 |
| 5 unique | 0.908 to 0.807 | | 649 to 558 | 33 |
| 10 unique | 1.292 to 0.864 | | 831 to 649 | 66 |
| 25 unique | no frames to 1.085 | | 1,170 to 756 | 163 |

C4 drew no frame in the 25 unique characters scene in either round; C5 does. With 50 characters the slowest 1% falls from 6.1 to 2.84 ms. With ray tracing off, 50 characters use 243 MB of process memory against 296.

**Suggested limits for smaller GPUs.** These are calculated from the memory above and were not run on such hardware. The test character is one mesh; cost follows its vertex count.

| GPU memory | Suggestion |
|---|---|
| 4 GB or less | Ray tracing off. No FSR 3.1 at 4K |
| 6 GB | GI 1, no ray-traced reflections, up to about 10 traced characters |
| 8 GB | GI 2 and reflections at 1080p or 1440p, up to about 25 |
| 12 GB and more | 50 and more; GPU time is then the limit |

## Temporal stability

Fixed sequences were rendered frame by frame and compared with a reference made from 4 times supersampled frames. Numbers are mean error, lower is better. "Merged" is the resolve as it came with 24a4174.

| Case, native size | No anti-aliasing | Merged | C5 | FSR 3.1 |
|---|---|---|---|---|
| Still | 2.56 | 2.39 | **1.59** | 2.05 |
| Sideways | 2.14 | 2.71 | **1.78** | 2.06 |
| Forward | **2.47** | 3.90 | 2.79 | 2.87 |
| Turning | 1.17 | 1.31 | **1.11** | 1.12 |
| Fast turn | 1.18 | 1.10 | **0.73** | 0.90 |
| Movement stops | 2.26 | 2.42 | **1.65** | 1.93 |
| Camera cut | 1.07 | 0.90 | **0.59** | 0.84 |
| Teleport | 2.57 | 2.20 | **1.60** | 1.81 |
| Camera switch | 2.63 | 2.45 | **1.63** | 2.07 |
| Moving object | 2.52 | 2.51 | **1.71** | 2.03 |
| Fast object | 2.49 | 2.74 | **2.02** | 2.09 |
| Spinning object | 2.57 | 3.28 | 2.44 | **2.32** |
| Object removed | 2.55 | 2.38 | **1.62** | 2.09 |
| Glass | 2.48 | 2.85 | 2.21 | **2.05** |
| Particles | 2.56 | 2.40 | **1.62** | 2.06 |
| Animated character | 2.92 | 3.06 | **2.51** | 2.74 |
| Character, camera sideways | **2.56** | 3.52 | 2.67 | 2.69 |

- Flicker in the still case fell from 0.099 to 0.045; FSR 3.1 has 0.019.
- At Quality scale (0.67) C5 against the merged resolve: still 2.21 from 3.18, sideways 2.39 from 3.33, forward 3.50 from 4.78. It is also better than FSR 3.1 there (2.40, 2.68, 3.65). Half scale: 3.20 from 4.23.
- No ghost trails are visible in the error pictures. Standard Performance behaves the same.
- GPU cost rises from 0.041 to about 0.045 ms at 1080p and from 0.151 to about 0.168 ms at 4K, only while temporal is on.
- **Weak cases:** forward movement still has a higher error than no anti-aliasing. A jump shorter than the 5 m cut limit shows one worse frame (3.22).
- The automatic dynamic resolution case did not test anything: this GPU never needed to lower the scale. Changing the scale by hand during play was tested.
- FSR 1 without temporal at Quality scale (3.80) is worse than a plain bilinear enlargement (3.41) in this scene.
- History belongs to one view. Camera views keep their own or none, and were checked in the editor.

## Upscaling

GPU milliseconds in Lighting and Outdoor 10,000, everything else at High. Nothing turns an upscaler on by itself.

| Mode | 1080p | 1440p | 4K | Process memory at 4K |
|---|---|---|---|---|
| **Native** | 0.103, 0.266 | 0.136, 0.315 | 0.244, 0.463 | 465 to 472 MB |
| Temporal, native size | 0.151, 0.312 | 0.219, 0.393 | 0.418, 0.646 | 656 to 663 |
| Temporal, Quality | 0.122, 0.281 | 0.182, 0.340 | 0.326, 0.516 | |
| FSR 1 Quality | 0.145, 0.307 | 0.224, 0.385 | 0.419, 0.621 | |
| FSR 3.1 Quality | 0.258, 0.421 | 0.402, 0.584 | 0.775, 1.003 | 1,130 to 1,137 |
| FSR 3.1 Balanced | 0.243, 0.406 | 0.364, 0.545 | 0.716, 0.926 | |
| FSR 3.1 Performance | 0.228, 0.388 | 0.335, 0.502 | 0.654, 0.861 | |

**Here every upscaler costs more than it saves.** That also holds with GI 2 and reflections on: Lighting at 4K takes 0.966 ms native, 1.217 with FSR 3.1 Performance. FSR 3.1 itself costs 0.18 to 0.63 ms at Quality. It pays when the passes that depend on resolution cost more than its price divided by the share of pixels saved, about 1.1 ms at 4K Quality. Slower GPUs reach that sooner, but the price rises there too; that was not measured.

## Pipeline cache

- One file per application instead of one per GPU, with a 64 MB budget (`HEPHAESTUS_PIPELINE_CACHE_MB` changes it; `HEPHAESTUS_PIPELINE_CACHE_DIR` moves the folder).
- The driver's data is never cut or edited. A file over budget is not loaded, and the next save replaces it whole. If one run needs more than the budget by itself, it is kept.
- Unchanged data is not written again. Files unused for 90 days are removed.

| Start of the renderer, 6 rounds | ms |
|---|---|
| Cache off | 268 |
| No file yet | 291 |
| The application's own file, 1 MB | 268 |
| The old shared file, 87 MB | 398 |
| Over budget | 300 |
| Damaged, cut short | 297, 293 |

The NVIDIA driver keeps its own cache, so the engine's file saves little here. Every case started and ended normally.

## Tests

- **Release: 117 of 117.** This includes the two Qt editor tests, which are off by default (`HEPHAESTUS_BUILD_QT_TESTS`) and were not part of the earlier counts.
- **Debug, first run since C1: builds, 115 of 117.** `AnimationEditing` and `SequencerUi` fail only on speed limits written for optimised code (25.7 ms against 8, 328 against 250, 39.5 against 20). Their other checks pass. The limits were not loosened.
- **Vulkan and synchronisation validation:** no errors and no hazards in 18 packaged runs (9 modes, both renderers), while settings were switched during play, in 3 editor runs with four camera views, selection and Play, and in the settings run below. **One warning remains with FSR 3.1:** AMD's signed library declares its own luma history image as RGBA8 while creating it as RGBA16F. It is inside their file and cannot be fixed here.
- **Settings switched during play:** GI, reflections, temporal, scale, FSR 1 and 3.1, dynamic resolution, quality levels, renderer change and scene load. No crash, and no pipeline built while drawing. The longest frame at a change is 1 to 13 ms (FSR 3.1 about 12).
- **Editor settings, driven with real mouse and keyboard events:** viewport quality menu; Graphics page with default quality, scope, overrides, render scale, default and packaged renderers, ray tracing requirement and fallback. Values apply at once and are saved. Quality picked in the viewport during Play applies after Stop, as before. The Upscaler setting is shown as a number (0, 1, 2).
- Not run: Linux, macOS, AMD, Intel, any GPU with less memory. Modeler was not built against C5; that waits for C8.
- The picture sequences were made with a temporary test patch that is not committed. The repository has unit tests for cuts, jitter, scale and upscaler choice, but no picture test of motion yet.

## Remaining regressions

| What | Size | Origin |
|---|---|---|
| Main pass, Performance, Outdoor | +6.3% at 4K, 0.012 ms | C2 to C4, layers |
| Main pass, Performance, Lighting | +6.3% at 4K, 0.008 ms | Half from C5's light grid |
| Outdoor 10,000 frame, Fidelity | +5.4% over Universal before bae585c, about 0.05 ms | Added up over C2 to C5 |
| Slowest 1%, Outdoor | up to +5.8% | Same |

## Architectural risks

- The surface shader stays the shared hot path. C6 adds light importance and surface detail to it.
- Program choice for traced shadows belongs to the open scene. A game that adds its first tracing light during play gets one pipeline rebuild.
- FSR 3.1 depends on AMD's signed Windows library. Its driver-side memory is not visible to the engine's own counter.
- The GI grids still follow the main camera only, and traced reflections show material colours, not textures.
- All results come from one GPU and one vendor.

## Recommendations for C6

1. Build the emissive light list from the render scene's change lists. Do not port the scan.
2. Keep new surface and light importance code behind the existing constant, and hold the main pass to 3% over C5 in both renderers.
3. Decide whether material layers get their own constant. It returns about 3.8% in Performance's Outdoor scene for one more shader variant.
4. Measure Outdoor 10,000 first after the merge; its CPU margin is used up.
5. Port shadow tile checks with the change lists, as the light grid was.
6. Add the picture sequences to the repository as a regression test, to protect the temporal results.
7. Show the Upscaler setting by name.
8. Run one round on an 8 GB GPU before the character limits are published to users.
9. Measure the editor's frame rate with an object selected after every merge, and turn the Qt editor tests on in the normal test build.

---

# C6

Foundations' 754fa92 is merged: shadow tile cache, light importance, area lights, glowing materials, surface detail, cinematic tools and the Linux build files. Work is stopped before C7.

| Commit | Change |
|---|---|
| 6b1582a | Test runs isolate the editor's user data themselves, and refuse to start when that fails |
| b9b8043 | Shader time follows the frame steps; `--capture` may be repeated |
| bd1eef2 | Temporal resolve blurs less in slow movement; motion picture test |
| 902d536 | The merge |
| 3e89345 | Sequencer finds an object once for its tracks; Debug speed limits for two tests |
| 00dafe9 | One shadow lookup for spot and area lights |
| 6252613 | No level or surface detail work for meshes without either |
| 2d68168 | One reflection evaluation for area lights and all others |

Measurements are packaged Release, RTX 4090, driver 621.47, native resolution, quality High and medians of interleaved rounds, unless stated. The tables were measured at 6252613. 2d68168 changes only the surface shader and was measured separately.

## Exit criterion

**Many lights are faster than in Foundations.** Mean time per frame at 1080p, over all frames of 3 rounds (ShadowLights 2). Both sides use the same settings, those a Foundations tier migrates to, without temporal accumulation.

| Scene | Foundations High | C6 | Foundations Medium | C6 |
|---|---|---|---|---|
| 100 lights | 2.74 ms | 0.59 | 2.69 ms | 0.31 |
| 500 lights | 3.00 | 0.65 | 2.99 | 0.37 |
| Lighting, 32 lights | 2.49 | 0.58 | 2.49 | 0.30 |
| ShadowLights 10,000 | 21.5 | 1.21 | 15.3 | 0.99 |
| Static, no local lights | 0.66 | 0.47 | 0.55 | 0.30 |

With temporal accumulation on in both, the order is the same (ShadowLights 21.3 against 1.30 ms). Foundations was built with a temporary switch that turns its temporal passes off. These means are the fair figure: without a frame limit, C6's frames alternate between short and long, so its median is higher than its mean.

## C6: what was replaced or moved

3,252 lines were added by 24a4174 to 754fa92. 742 are not in the merged files literally, and each has one of these equivalents:

| Foundations change | Merged as | State |
|---|---|---|
| Glowing materials found by scanning every mesh, every frame | `EmissiveLights`, fed by the render scene's change lists | Replaced |
| Shadow tile check that visits every caster | `LocalShadowTileCache`, fed by the change lists | Replaced |
| Choice of shadowed lights inside the renderer | `LocalShadowSlots`, for both renderers | Moved |
| Mesh level and surface detail as `RenderQuality` values | `meshDetailError` setting; the old `mesh_detail` value is imported | Replaced |
| Smallest scale of dynamic resolution in `UpscaleSettings` | `minimumRenderScale` setting | Replaced |
| `[Graphics]` in `game.ini` and the Rendering page of Project Settings | `graphics.json` and the Graphics page | Replaced |
| In-game graphics screen on Foundations' tiers | Same screen on the quality profiles | Replaced |
| Levels and Light Cost views, Compare With Original | Same, on the shared quality settings | Kept |
| Crash log's module name | Already present in another form | Equivalent |

No open rows. Settings changed by the merge: none. Native resolution stays the default, no upscaler turns itself on, and mesh levels stay off by default.

**Behaviour that differs from C5.** In both renderers, shadow maps now go to the lights that add most to the view instead of the first in the scene. Scenes with more shadowed lights than tiles can look different.

## Emissive objects

The list of glowing objects changes only when the render scene reports a change to an object or a material changes. Nothing is scanned in a frame without changes. Cost of 200 glowing objects that light their surroundings, against the same objects without:

| Scene, Fidelity | CPU | GPU |
|---|---|---|
| Static | 0.077 to 0.082 ms | 0.058 to 0.058 |
| Materials 5,000 | 0.241 to 0.242 | 0.057 to 0.058 |
| Mixed 5,000, moving | 0.337 to 0.344 | 0.136 to 0.137 |

One area light in Static costs 0.005 ms of GPU time in Fidelity and 0.002 in Performance, with a shadow 0.009 and 0.003.

## Shadow tiles

A tile is drawn again only when its light, a caster in it or the look of one changes. In ShadowLights 10,000 the frame falls from 1.82 to 0.99 ms in Fidelity, and from 1.29 to 0.89 in Performance.

Pictures were compared with C5, which draws every tile every frame, at fixed times with a walking character. The largest difference is 3 of 255, in both renderers.

## Main scene pass

Two slowdowns were found and removed:

- **Two shadow lookups.** The area light brought a second call of the spot shadow lookup. Although that code is removed when no area light needs it, the driver then handled both calls more slowly. ShadowLights at 4K rose from 0.538 to 0.624 ms. With one call it is 0.544.
- **Two reflection evaluations.** The area light had its own copy of the reflection code, which cost 5.8% whenever GI, reflections or another extended feature was on. Now it is shared.

Main pass at 4K, C6 against C5 and against Universal:

| Scene | Fidelity, C5 | Fidelity, Universal | Performance, C5 | Performance, Universal |
|---|---|---|---|---|
| Static | 0% | -0.6% | 0% | +1.9% |
| Outdoor 10,000 | +0.4% | -1.4% | +0.5% | **+7.2%** |
| Lighting | +1.2% | -1.7% | 0% | **+5.9%** |
| ShadowLights 10,000 | +1.1% | +1.9% | 0% | **+9.0%** |
| Static, GI 2 and reflections 2 | +1.1% | | | |
| Lighting, GI 2 and reflections 2 | +2.4% | | | |

C6 adds at most 2.4%, inside the 3% budget. **Standard Performance is still slower than Universal here**, by the same amount as C5.

### Material layer variant, measured again

The surface shader without material layers, as an upper bound for a separate variant, 4K main pass:

| Scene | Performance | Fidelity |
|---|---|---|
| Static | -1.9% | -1.1% |
| Outdoor 10,000 | -3.6% (0.197 to 0.189 ms) | -1.5% |
| Lighting | 0% | -1.2% |

It returns half of what Performance lost in Outdoor and nothing in Lighting. It is not added. Compiling the surface shader with `glslc -O` looks better: it cut the ShadowLights main pass by about 11% in one test, without a new variant. It needs a full picture and speed check first.

## Cumulative performance

Frame time in milliseconds, then the change against Universal and against C5.

| Scene | 1080p Fidelity | 1080p Performance | 4K Fidelity | 4K Performance |
|---|---|---|---|---|
| Static | 0.308 (-0.3, +0.2%) | 0.291 (+0.1, -0.1%) | 0.430 (-0.6, 0%) | 0.387 (0, +0.1%) |
| Materials 5,000 | 0.497 (+0.6, +1.3%) | 0.479 (**+6.3**, +4.2%) | | |
| Outdoor 10,000 | 0.974 (**+4.9**, +1.0%) | 0.939 (**+5.2**, +1.6%) | 0.995 (**+4.4**, +0.6%) | 0.933 (+1.2, +0.1%) |
| Lighting | 0.333 (-6.3, -6.1%) | 0.312 (-1.4, -2.4%) | 0.508 (-5.2, -3.9%) | 0.457 (0, -1.8%) |
| Animated | 0.496 (**+4.3**, +4.5%) | 0.472 (+0.4, -1.4%) | | |
| ShadowLights 10,000 | 0.985 (-43.6, -45.9%) | 0.886 (-32.0, -31.5%) | 1.233 (-31.5, -32.7%) | 0.946 (-27.9, -29.2%) |
| Mixed 5,000, camera moves | 1.191 (+3.2, -0.6%) | 1.154 (+1.8, +1.1%) | | |
| Lighting, camera moves | 0.332 (-6.8, -6.4%) | 0.313 (-1.4, -2.2%) | | |

- The script samples about 30 frames per run, which leaves some 5% of noise in short scenes. The scenes over 3% against C5 were repeated on 2d68168 with 6 rounds: Materials -2.1% in Fidelity and +2.7% in Performance, Outdoor +0.6% in both. Animated in Performance is +1.9%. In Fidelity it is 0.477 against C5's 0.479 ms when every frame is counted.
- CPU time in those repeats is -1.9% to +2.3% against C5, GPU time within 0.1%, and the slowest 1% within +2.6%.
- Lighting's CPU time falls by 56 to 60% in Fidelity, and ShadowLights' by 54 to 58%.
- Process GPU memory at 1080p: Fidelity 236 to 243 MB (Universal 269 to 296), Performance 135 to 150 MB (Universal 153 to 180). At 4K, Fidelity uses 465 to 472 MB, **7% more than Universal** and equal to C5; Performance uses 6% less.
- Load times are equal within a few milliseconds.

## Temporal accumulation: forward movement

The error came from blur. When the picture moves by a fraction of a pixel per frame, history is read between pixels again and again, and each read softens it a little. Fast movement hides this and standing still avoids it, so slow forward movement was worst. The resolve now reads history with a sharper filter, and keeps less of it the further a read falls between pixels.

Error as a share of the error without anti-aliasing, so below 1 is an improvement:

| Case | C5 | C6 |
|---|---|---|
| Still | 0.611 | 0.611 |
| Sideways | 0.895 | 0.826 |
| **Forward** | **1.143** | **0.902** |
| Turning | 1.039 | 0.968 |
| Movement stops | 0.775 | 0.740 |
| Camera cut | 0.533 | 0.533 |
| Moving object | 0.805 | 0.779 |
| Spinning object | 0.911 | 0.854 |
| Object removed | 0.625 | 0.624 |
| Glass | 0.870 | 0.869 |

These come from the new test's own scene, so they are not comparable with the C5 table above. Quality and half scale improve as well. The `TemporalMotion` test renders these ten cases and fails when one gets worse; it needs a Vulkan GPU. The cost is unchanged: 0.044 ms at 1080p and 0.158 to 0.167 at 4K. A moving skinned character is not in the test.

## Test isolation

`HEPHAESTUS_USER_DATA_ROOT` moves the editor's and launcher's files into one folder and their registry settings into a separate test key (`HKCU\Software\HephaestusTest`). The program does this itself, so no plugin has to load. If any part of it fails, it ends with code 77 before it reads or writes settings. The Qt editor tests use it too. macOS always refuses, because its preferences cannot be redirected.

**Correction to C5:** that report said nothing was written to personal settings. The repository's own `EditorQtSmoke` test did write one entry under the editor's `codeEditor` registry key and removed it again. That cannot happen any more. In C6 the personal registry settings were identical before and after the editor runs.

## Tests

- **Release: 119 of 119. Debug: 119 of 119.** Both at 2d68168.
- **The two Debug failures were speed limits**, met with optimised code only: Debug is 7 to 30 times slower there. Part of it was real, because a sequence searched the scene again for every track. That is fixed (Debug evaluation 25.7 to 13.8 ms, Release 0.85 to 0.79). Release limits are unchanged; Debug gets four times as long.
- **Vulkan and synchronisation validation: no messages** in 6 packaged runs and 2 editor runs over both renderers, and none in 4 more packaged runs at 2d68168.
- **Pictures:** identical to C5 in both renderers with the new features off, and with GI 2 and reflections 2 on. With temporal on they differ, as intended.
- **Editor, isolated:** 60 frames a second, the display's limit, with nothing, an area light, a glowing object, a character and a floor selected, in Play and after it. Both new shading views draw correctly in both renderers.
- **Not run:** Linux (the build files are merged, not built), macOS, AMD, Intel, any GPU with less memory, and a Modeler build. The new cinematic tools have their unit and UI tests but were not used by hand. Compare With Original and the in-game graphics screen were not used by hand either.

## Remaining regressions

| What | Size | Origin |
|---|---|---|
| Main pass, Performance, against Universal | +6 to +9% at 4K, 0.007 to 0.025 ms | C2 to C5: layers and light grid |
| Outdoor 10,000 frame, against Universal | +4 to +5%, about 0.05 ms, mostly CPU | Added up over C2 to C5 |
| Materials 5,000 frame, Performance, against Universal | +6.3%, 0.03 ms | Same |
| Slowest 1% of frames, against Universal | up to +8.6% (Outdoor, Performance, 4K); 5% limit | Same |
| GPU memory at 4K, Fidelity, against Universal | +7%; 5% limit | C5, unchanged |

Also open:

- **First start of the editor:** without a saved window layout it opened 6,199 pixels wide on a 3,840 pixel screen, so the Inspector was off screen. The layout code is older than C6 and an earlier run also opened too wide. It was not investigated further.

## Recommendations for C7

1. Try `glslc -O` for the surface shaders before adding a material layer variant.
2. Fix the editor's first window size.
3. Build on Linux, and run one round on an AMD or Intel GPU and one on an 8 GB GPU.
4. Turn the Qt editor tests on in the normal test build. They are off by default, although they cover the endless Inspector refresh of C5.
5. Count every frame in benchmarks (`--benchmark`) instead of sampling, so that 3% can be judged in one set.
