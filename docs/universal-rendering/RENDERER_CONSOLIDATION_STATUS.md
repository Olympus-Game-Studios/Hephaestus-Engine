# Renderer Consolidation: status and results

Updated 2026-12-31. Companion to the [integration design](RENDERER_CONSOLIDATION_PLAN.md). "Universal" is 19839aa, "Foundations" is 971d813.

| Milestone | State |
|---|---|
| C0 Baselines | Done |
| C1 Preparation | Done: d855130 |
| C2 Merge to 3f34e33 | Done: e33c3fe, fixes in 938f99d |
| C3 Merge to 515521d | Done: e232229 |
| C4 Merge to ca1c9a0 | Done: 38b058c |
| C5 Merge to 24a4174 | Done: c4f1f69, improvements up to f9672c1. See [C5](#c5) |
| C6 Merge to 754fa92 | Done: 902d536, improvements up to 2d68168. See [C6](#c6) |
| C7 Merge to cfc083a | Done: 5b09af7, improvements up to 7f0da39. See [C7](#c7) |
| C8 Foundation, Modeler, surface variant | Done: 9a63f2d to 73bb0fd. See [C8](#c8) |
| C9 Final validation | Done: ca429e3 to 1a1a958, and the documents. Results are in the [final report](RENDERER_CONSOLIDATION_REPORT.md) |
| Closeout | Done but for CI, which starts with the pull request: memory over time, dynamic resolution, projects, damaged textures. Sections 20 to 25 of the report. Stopped for the approval of the merge |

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

---

# C7

Foundations' cfc083a is merged: background loading, scenes read ahead, prepared textures and skies, native file names with the project upgrade, native mesh and texture assets, and the cinematic composing tools. Work is stopped before C8.

| Commit | Change |
|---|---|
| 5b09af7 | The merge |
| 19f7d7f | Local shadows fade when lights trade shadow maps |
| 1a87405 | Standard Fidelity allocates shadow maps and bloom only when used |
| 1b742c9 | Surface shader: one shadow filter call, layer fields read where used |
| 7277d36 | Entity names are no longer copied every frame |
| d0c376f | The editor opens inside the screen; a crash on exit is fixed |
| fdbbabe | Motion test with animated characters |
| 25690e7 | Debug shaders carry debug information |
| 9d1b19d | Growth limits for the timed tests, tighter Debug limits |
| 7f0da39 | Mesh fields that every draw reads are kept together |

Measurements are packaged Release, RTX 4090, driver 621.47, native resolution, quality High and medians of interleaved rounds, unless stated.

## Against the original thresholds

The thresholds are those of the plan, and the baseline is still 19839aa. Scenes near a limit were repeated with 8 rounds, with Universal measured twice to show the noise (up to 1% for the frame, 3% for p99).

| Requirement | C6 | C7 | Met |
|---|---|---|---|
| Frame time, 3% | Outdoor +5%, Materials +6.3% | Outdoor +0.5 to +2.1%, Materials -4.5 to -0.4% | **Yes** |
| Slowest 1% of frames, 5% | up to +8.6% | up to +3.7% | **Yes** |
| GPU memory, 5% | +7% at 4K, Fidelity | -8 to -35% | **Yes** |
| Scene synchronisation, 3% | +4% | -16 to 0% | **Yes** |
| Pipelines built while drawing, 0 | 0 | 0, and 0 late, in all 3,185 samples | **Yes** |
| GPU frame, 3%, Fidelity | up to +4.5% | -27 to +1.7% | **Yes** |
| GPU frame, 3%, Performance | up to +10.5% | Outdoor at 1080p **+11%**, 0.023 ms; else -28 to +1.7% | **No** |
| Main pass, Performance | +6 to +9% at 4K | Lighting **+5%**, Outdoor **+5%**, ShadowLights **+8%** at 4K, up to +10% at 1080p | **No** |
| CPU time without synchronisation, 3% | up to +6% | Outdoor **+2 to +5.5%**, 0.03 ms; Materials up to **+5%**; Static and Transparent up to **+21%**, 0.012 ms | **No** |

**Why three are not met:**

- **Main pass, Performance.** The surface shader carries material layers and the unlit branch (2 to 3.5%), the test for the second view (0.5 to 1.9%), the mip bias (0.7%) and the light grid. They cost a little even when a scene uses none of them. Removing them needs a separate shader variant, which is not wanted yet. ShadowLights gets back more in other passes: its GPU frame is equal or lower.
- **GPU frame, Outdoor at 1080p.** 0.008 ms is the main pass. The rest is the sun shadow pass, which runs at one of two speeds from start to start (GPU frame 0.205 or 0.226 ms) with the same draws and triangles. Universal showed only the faster one here, but both versions switch between two speeds in Fidelity. At 1440p and 4K the difference is +0.3 and +1.7%. The cause was not found.
- **CPU.** Part of the work moved out of synchronisation. Both together are +0.3 to +1.8% in Outdoor. In the small scenes the excess is 0.002 to 0.012 ms per frame. It was not traced to one cause.

Bytes uploaded in an unchanged scene were not measured again.

## Frame time

Milliseconds, C7 first, then each version with C7's difference to it. Foundations runs High for Fidelity and Medium for Performance, without its temporal passes. It ran one round, and in the 5,000 and 10,000 object scenes it draws most materials as the default, because it stops at 1,024.

| Renderer, size | Scene | C7 | Universal | Foundations | C5 | C6 |
|---|---|---|---|---|---|---|
| Fidelity 1080p | Static | 0.308 | 0.310 (-0.6%) | 0.624 (-50.6%) | 0.308 (+0.0%) | 0.308 (-0.1%) |
| Fidelity 1080p | Lighting | 0.332 | 0.356 (-6.8%) | 2.517 (-86.8%) | 0.354 (-6.2%) | 0.332 (-0.0%) |
| Fidelity 1080p | Materials 5,000 | 0.482 | 0.491 (-2.0%) | 4.154 (-88.4%) | 0.492 (-2.1%) | 0.501 (-4.0%) |
| Fidelity 1080p | ShadowLights 10,000 | 0.946 | 1.794 (-47.3%) | 21.6 (-95.6%) | 1.833 (-48.4%) | 0.970 (-2.5%) |
| Fidelity 1080p | Outdoor 10,000 | 0.955 | 0.938 (+1.7%) | 10.4 (-90.9%) | 0.962 (-0.7%) | 0.974 (-2.0%) |
| Fidelity 1080p | Animated | 0.480 | 0.478 (+0.5%) | 2.278 (-78.9%) | 0.468 (+2.5%) | 0.479 (+0.4%) |
| Fidelity 1080p | Transparent | 0.326 | 0.328 (-0.5%) | 1.174 (-72.2%) | 0.325 (+0.1%) | 0.326 (+0.1%) |
| Fidelity 1080p | Mixed 5,000 | 1.112 | 1.119 (-0.6%) | 6.918 (-83.9%) | 1.137 (-2.2%) | 1.154 (-3.6%) |
| Fidelity 1440p | Static | 0.337 | 0.340 (-0.9%) | 0.705 (-52.1%) | 0.337 (+0.0%) | 0.336 (+0.3%) |
| Fidelity 1440p | Lighting | 0.373 | 0.402 (-7.4%) | 2.582 (-85.6%) | 0.397 (-6.2%) | 0.373 (+0.0%) |
| Fidelity 1440p | Materials 5,000 | 0.474 | 0.476 (-0.4%) | 3.858 (-87.7%) | 0.489 (-3.2%) | 0.495 (-4.4%) |
| Fidelity 1440p | ShadowLights 10,000 | 0.956 | 1.796 (-46.8%) | 21.5 (-95.6%) | 1.814 (-47.3%) | 0.979 (-2.3%) |
| Fidelity 1440p | Outdoor 10,000 | 0.973 | 0.933 (+4.3%) | 10.4 (-90.7%) | 0.976 (-0.2%) | 0.984 (-1.1%) |
| Fidelity 4K | Static | 0.431 | 0.433 (-0.6%) | 1.241 (-65.3%) | 0.430 (+0.2%) | 0.430 (+0.2%) |
| Fidelity 4K | Lighting | 0.508 | 0.536 (-5.2%) | 2.550 (-80.1%) | 0.530 (-4.0%) | 0.509 (-0.1%) |
| Fidelity 4K | Materials 5,000 | 0.475 | 0.497 (-4.5%) | 3.858 (-87.7%) | 0.507 (-6.4%) | 0.507 (-6.4%) |
| Fidelity 4K | ShadowLights 10,000 | 1.201 | 1.796 (-33.1%) | 21.3 (-94.3%) | 1.812 (-33.7%) | 1.247 (-3.7%) |
| Fidelity 4K | Outdoor 10,000 | 0.959 | 0.939 (+2.1%) | 10.2 (-90.6%) | 0.982 (-2.3%) | 0.981 (-2.2%) |
| Performance 1080p | Static | 0.291 | 0.291 (+0.0%) | 0.540 (-46.1%) | 0.290 (+0.3%) | 0.291 (-0.1%) |
| Performance 1080p | Lighting | 0.312 | 0.317 (-1.4%) | 2.545 (-87.7%) | 0.320 (-2.4%) | 0.313 (-0.1%) |
| Performance 1080p | Materials 5,000 | 0.465 | 0.486 (-4.4%) | 3.441 (-86.5%) | 0.491 (-5.3%) | 0.487 (-4.6%) |
| Performance 1080p | ShadowLights 10,000 | 0.872 | 1.297 (-32.7%) | 15.9 (-94.5%) | 1.329 (-34.4%) | 0.902 (-3.3%) |
| Performance 1080p | Outdoor 10,000 | 0.900 | 0.884 (+1.8%) | 9.073 (-90.1%) | 0.912 (-1.3%) | 0.919 (-2.1%) |
| Performance 1080p | Animated | 0.454 | 0.479 (-5.1%) | 0.589 (-22.9%) | 0.477 (-4.7%) | 0.450 (+1.0%) |
| Performance 1080p | Transparent | 0.307 | 0.307 (+0.2%) | 0.567 (-45.8%) | 0.307 (+0.2%) | 0.307 (+0.2%) |
| Performance 1080p | Mixed 5,000 | 1.096 | 1.102 (-0.6%) | 6.337 (-82.7%) | 1.128 (-2.9%) | 1.126 (-2.6%) |
| Performance 1440p | Static | 0.311 | 0.311 (-0.0%) | 0.514 (-39.5%) | 0.311 (-0.0%) | 0.312 (-0.2%) |
| Performance 1440p | Lighting | 0.343 | 0.346 (-0.9%) | 2.431 (-85.9%) | 0.350 (-2.0%) | 0.344 (-0.1%) |
| Performance 1440p | Materials 5,000 | 0.467 | 0.472 (-1.1%) | 3.525 (-86.8%) | 0.485 (-3.8%) | 0.486 (-3.9%) |
| Performance 1440p | ShadowLights 10,000 | 0.887 | 1.300 (-31.8%) | 15.3 (-94.2%) | 1.325 (-33.1%) | 0.914 (-2.9%) |
| Performance 1440p | Outdoor 10,000 | 0.914 | 0.897 (+1.9%) | 9.000 (-89.8%) | 0.939 (-2.6%) | 0.936 (-2.4%) |
| Performance 4K | Static | 0.387 | 0.387 (-0.1%) | 0.529 (-26.9%) | 0.388 (-0.3%) | 0.388 (-0.3%) |
| Performance 4K | Lighting | 0.455 | 0.457 (-0.3%) | 2.503 (-81.8%) | 0.465 (-2.1%) | 0.458 (-0.6%) |
| Performance 4K | Materials 5,000 | 0.472 | 0.482 (-2.1%) | 3.431 (-86.3%) | 0.487 (-3.1%) | 0.492 (-4.2%) |
| Performance 4K | ShadowLights 10,000 | 0.922 | 1.289 (-28.5%) | 15.4 (-94.0%) | 1.333 (-30.8%) | 0.923 (-0.0%) |
| Performance 4K | Outdoor 10,000 | 0.906 | 0.887 (+2.2%) | 8.980 (-89.9%) | 0.926 (-2.1%) | 0.930 (-2.6%) |

### Slowest 1%

Against Universal, then C6. Differences of up to 3% also appear between two runs of Universal. Transparent (+8.2%) and Lighting (+5.1%) at 1080p became -0.6% and +2.2% with 8 rounds, and Outdoor (+5.3% at 1440p) became +3.7%.

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.603 (-2.6, -0.2%) | 0.585 (+0.6, +1.2%) | 0.889 (+0.8, +1.3%) |
| Fidelity | Lighting | 0.620 (+5.1, +2.8%) | 0.607 (+0.8, +4.2%) | 0.915 (+1.3, -2.2%) |
| Fidelity | Materials 5,000 | 0.643 (-2.9, -5.2%) | 0.614 (+0.4, -5.7%) | 0.659 (-0.3, -2.4%) |
| Fidelity | ShadowLights 10,000 | 1.256 (-41.6, -0.2%) | 1.632 (-22.4, -1.2%) | 1.453 (-32.8, -2.2%) |
| Fidelity | Outdoor 10,000 | 1.268 (+1.4, -2.8%) | 1.266 (+4.6, -1.9%) | 1.252 (+2.0, -5.0%) |
| Fidelity | Animated | 0.693 (-0.4, -1.0%) |  |  |
| Fidelity | Transparent | 0.635 (+8.2, +8.8%) |  |  |
| Fidelity | Mixed 5,000 | 1.660 (+3.2, -0.9%) |  |  |
| Performance | Static | 0.602 (+1.3, -0.8%) | 0.532 (-4.6, -1.8%) | 0.881 (+0.8, +0.0%) |
| Performance | Lighting | 0.600 (-1.5, +0.2%) | 0.570 (-4.1, +0.1%) | 0.899 (-0.8, -0.8%) |
| Performance | Materials 5,000 | 0.635 (-1.8, -3.5%) | 0.618 (-0.9, -6.1%) | 0.630 (-1.3, -5.0%) |
| Performance | ShadowLights 10,000 | 1.165 (-27.0, -4.1%) | 1.153 (-27.1, -3.1%) | 1.599 (-1.8, +0.9%) |
| Performance | Outdoor 10,000 | 1.213 (+4.1, -2.3%) | 1.219 (+5.3, -5.2%) | 1.194 (+2.1, -3.6%) |
| Performance | Animated | 0.669 (-2.3, -1.0%) |  |  |
| Performance | Transparent | 0.603 (+0.2, +1.2%) |  |  |
| Performance | Mixed 5,000 | 1.648 (+1.5, -0.6%) |  |  |

### GPU frame

Against Universal, then C6.

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.057 (-2.9, -0.3%) | 0.080 (-1.7, +1.2%) | 0.145 (-1.5, -0.1%) |
| Fidelity | Lighting | 0.082 (-21.9, +0.2%) | 0.114 (-18.2, -0.1%) | 0.222 (-10.5, -0.2%) |
| Fidelity | Materials 5,000 | 0.057 (-4.2, +0.0%) | 0.074 (-3.1, -0.2%) | 0.128 (-1.5, +0.0%) |
| Fidelity | ShadowLights 10,000 | 0.523 (-21.2, -12.1%) | 0.687 (-8.0, -3.1%) | 0.906 (-9.7, -4.9%) |
| Fidelity | Outdoor 10,000 | 0.255 (-6.8, -4.0%) | 0.334 (+7.0, +2.4%) | 0.453 (-2.4, +1.4%) |
| Fidelity | Animated | 0.082 (-26.8, +0.0%) |  |  |
| Fidelity | Transparent | 0.075 (-2.3, +0.3%) |  |  |
| Fidelity | Mixed 5,000 | 0.158 (-11.7, -6.3%) |  |  |
| Performance | Static | 0.040 (-0.4, -1.5%) | 0.056 (-1.3, -0.6%) | 0.103 (+0.5, -0.1%) |
| Performance | Lighting | 0.061 (-7.2, -1.2%) | 0.087 (-4.5, -1.3%) | 0.170 (-1.0, -1.3%) |
| Performance | Materials 5,000 | 0.040 (-4.6, +0.1%) | 0.052 (-3.8, +0.2%) | 0.091 (-2.4, -0.3%) |
| Performance | ShadowLights 10,000 | 0.425 (-0.6, -0.3%) | 0.446 (-8.0, -3.8%) | 0.630 (-0.5, -0.1%) |
| Performance | Outdoor 10,000 | 0.214 (+5.2, -4.8%) | 0.238 (+1.1, -1.1%) | 0.332 (+4.4, +0.8%) |
| Performance | Animated | 0.066 (-28.3, -0.2%) |  |  |
| Performance | Transparent | 0.056 (+0.6, +0.5%) |  |  |
| Performance | Mixed 5,000 | 0.142 (+6.1, +7.5%) |  |  |

### Main scene pass

Against Universal, then C6. The smallest values are rounded to 0.001 ms by the profiler, which is several percent of them.

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.0287 (-3.4, +0.0%) | 0.0440 (-2.3, +0.0%) | 0.0911 (-1.1, +0.0%) |
| Fidelity | Lighting | 0.0604 (+0.0, +0.0%) | 0.0860 (-2.9, -0.6%) | 0.1751 (-1.7, +0.0%) |
| Fidelity | Materials 5,000 | 0.0195 (-5.0, +0.0%) | 0.0297 (+0.0, +0.0%) | 0.0635 (+0.0, +0.0%) |
| Fidelity | ShadowLights 10,000 | 0.1526 (-9.1, -11.3%) | 0.2386 (-10.0, -12.7%) | 0.4792 (-10.0, -12.1%) |
| Fidelity | Outdoor 10,000 | 0.1229 (+0.0, -4.0%) | 0.1731 (+3.7, +2.4%) | 0.2826 (-1.6, +0.4%) |
| Fidelity | Animated | 0.0348 (+0.0, +0.0%) |  |  |
| Fidelity | Transparent | 0.0553 (-1.8, +0.0%) |  |  |
| Fidelity | Mixed 5,000 | 0.0276 (-3.6, -3.6%) |  |  |
| Performance | Static | 0.0174 (+0.0, +0.0%) | 0.0266 (+0.0, +0.0%) | 0.0543 (+1.9, +0.0%) |
| Performance | Lighting | 0.0451 (+7.3, -2.2%) | 0.0645 (+6.8, -1.6%) | 0.1270 (+4.6, -1.6%) |
| Performance | Materials 5,000 | 0.0123 (+0.0, +0.0%) | 0.0174 (+0.0, +0.0%) | 0.0369 (+0.0, +0.0%) |
| Performance | ShadowLights 10,000 | 0.1091 (+9.8, -1.4%) | 0.1516 (+8.0, -1.3%) | 0.2939 (+7.9, -1.4%) |
| Performance | Outdoor 10,000 | 0.1044 (+6.8, +0.0%) | 0.1280 (+5.9, +0.0%) | 0.1966 (+5.8, +1.1%) |
| Performance | Animated | 0.0225 (+4.8, +0.0%) |  |  |
| Performance | Transparent | 0.0399 (+0.0, +0.0%) |  |  |
| Performance | Mixed 5,000 | 0.0225 (+6.0, +1.1%) |  |  |

### Repeats with 8 rounds

C7 against Universal. The noise is the difference between two series of Universal. These figures replace those above for the threshold table.

| Renderer | Scene | Frame | Slowest 1% | GPU frame | Main pass | CPU and synchronisation |
|---|---|---|---|---|---|---|
| Fidelity | Outdoor 10,000, 1080p | +1.1% (noise 0.7) | +2.7% (noise 0.9) | -8.5% (noise 0.1) | -2.9% (noise 0.0) | +0.9% (noise 0.7) |
| Fidelity | Outdoor 10,000, 1440p | +0.5% (noise 0.1) | +1.8% (noise 0.3) | -4.8% (noise 0.0) | -4.0% (noise 0.3) | +0.3% (noise 0.1) |
| Fidelity | Outdoor 10,000, 4K | +1.2% (noise 0.2) | +3.4% (noise 0.9) | +1.7% (noise 0.2) | +0.4% (noise 0.5) | +1.7% (noise 0.1) |
| Fidelity | Lighting, 1080p | -6.6% (noise 0.0) | +2.2% (noise 2.5) | -21.7% (noise 0.0) | +0.0% (noise 0.0) | -58.8% (noise 0.3) |
| Fidelity | Transparent, 1080p | -0.4% (noise 0.2) | -0.6% (noise 2.9) | -2.2% (noise 0.1) | -1.8% (noise 0.0) | +4.1% (noise 2.0) |
| Fidelity | Mixed 5,000, 1080p | -1.8% (noise 0.6) | +0.2% (noise 0.0) | -11.1% (noise 1.5) | -3.6% (noise 0.0) | -3.4% (noise 0.3) |
| Performance | Outdoor 10,000, 1080p | +0.8% (noise 0.8) | +3.1% (noise 0.8) | +11.2% (noise 0.1) | +8.5% (noise 0.0) | +0.4% (noise 0.6) |
| Performance | Outdoor 10,000, 1440p | +0.6% (noise 0.7) | +3.7% (noise 0.2) | +0.3% (noise 0.1) | +4.2% (noise 0.0) | +0.7% (noise 0.7) |
| Performance | Outdoor 10,000, 4K | +2.1% (noise 0.2) | +3.2% (noise 0.4) | +1.7% (noise 0.1) | +5.0% (noise 0.0) | +1.8% (noise 0.2) |
| Performance | Lighting, 1080p | -1.5% (noise 0.1) | +1.8% (noise 0.8) | -7.2% (noise 0.2) | +7.3% (noise 0.0) | -45.8% (noise 1.1) |
| Performance | Transparent, 1080p | +0.0% (noise 0.3) | -1.3% (noise 2.4) | +0.4% (noise 0.1) | +0.0% (noise 0.0) | +0.7% (noise 2.1) |
| Performance | Mixed 5,000, 1080p | -0.2% (noise 1.0) | -0.5% (noise 0.9) | -2.6% (noise 0.4) | +8.0% (noise 3.8) | -0.7% (noise 1.4) |

### Causes found and removed

| Cause | Effect |
|---|---|
| The shadow filter was called from two places in the surface shader | Main pass in ShadowLights, Fidelity: -10 to -13% |
| Spot cone direction normalised again for every pixel | 1.5 to 3% of the main pass in Performance |
| Layer fields read before the test for layers | Part of the layer cost |
| Entity names copied to the render scene every frame | Synchronisation -4 to -16% |
| New mesh fields pushed those that every draw reads into a second cache line | Draw preparation 0.150 to 0.135 ms in Outdoor (Universal 0.129) |

Bandwidth and allocation were ruled out for the main pass: the target formats, sizes, draws and triangles equal Universal's.

## Shader compilation

| Path | Compiler | Optimised | Debug information |
|---|---|---|---|
| Engine shaders, Release | `glslc` at build time | No | No |
| Engine shaders, Debug | `glslc` at build time | No | Yes, since C7 (`-g`) |
| Material graphs, editor | At run time, cached | No | Names only |
| Material graphs, packages | Compiled or reused once while packaging | No | Names only |

No path compiled with optimisation before, and Debug and Release were equal. The driver optimises the SPIR-V itself.

**Invalidation works.** Engine shaders are built again when they or an include change. A compiled graph is used only while its source, the surface shader with all its includes, the compiler and the interface version are the same.

**Why the first experiment gained 11%.** The driver stopped inlining the shadow filter when it was called from two places. `glslc -O` inlines before the driver sees it. Calling it from one place gives the same gain (-10.9%) without `-O`.

Effect of `glslc -O`:

| | Result |
|---|---|
| ShadowLights, Fidelity, main pass, before the fix | -9.6% |
| Same, after the fix | 1 to 2% slower |
| Other scenes, main pass | 0 to 1.9% slower |
| Post effects, shadows and other shaders | -0.1 to +2.4% |
| First start without any cache | 1.433 to 1.351 s Fidelity, 1.028 to 1.016 s Performance |
| Start with the pipeline cache | 0.36 s, no change |
| Compile time, one surface shader pair | 0.18 to 0.48 s |
| SPIR-V size, all shaders | 694 to 508 kB |

**It is not enabled**, because it is not consistently faster. No other mathematical transformation was enabled. No permutation was added: the two specialization constants and the ray tracing variants stay as they were. The pictures before and after the shader changes are identical, including a scene with layered materials.

## GPU memory

Resources at 4K in Lighting, in MB, read from the Vulkan calls:

| Resource | Universal Fidelity | Fidelity before the fix | C7 Fidelity | C7 Performance | Class |
|---|---|---|---|---|---|
| Sun shadow map | 64 | 64 | 64 | 16 | Essential |
| Scene colour | 63.8 | 63.8 | 63.8 | 31.9 | Essential |
| Scene depth | 31.9 | 31.9 | 31.9 | 31.9 | Essential |
| Local light shadow map | 32 | 32 | 32, none without shadowed local lights | 8 | Optional |
| Bloom | 23.6 | 23.6 | 0, only while bloom is on | 0 | Was retained unnecessarily |
| Probe GI sun map | 16 | 16 | 0, only while probe GI needs it | 0 | Was retained unnecessarily |
| Buffers | 1.2 | 2.1 | 2.4 | 2.4 | Essential, one per frame in flight where the CPU writes |
| Half-empty memory blocks | 7 | 46 | 6 | 6 | Was retained unnecessarily |
| **Total in memory blocks** | **240** | **280** | **200** | **96** (Universal 120) | |

- **The 7% was not a larger texture.** The images before the fix and in Universal were the same. Since C5 they were placed in shared blocks that stayed partly empty. Large targets now have their own allocation.
- Nothing was duplicated per view or per frame except the buffers the CPU writes.
- Temporarily required: upload buffers, released after use. History and FSR targets exist only while their setting is on.
- Changing quality while running releases and resizes the targets (sun shadow map 8192, 4096, 2048).
- **Potentially reusable, not done:** bloom could share memory with the sun shadow map, since a frame is done with one before it needs the other (-23.6 MB), or use an 11-bit format (half). Neither is needed to meet the threshold. They are the first two steps if volumetrics needs room; their targets should be created on demand in the same way.

Process GPU memory, in MB, against Universal, Foundations and C6:

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 187 (-30.5, -72.0, -20.8%) | 233 (-26.1, -76.3, -25.8%) | 352 (-18.9, -72.1, -24.3%) |
| Fidelity | Lighting | 220 (-18.2, -67.1, -6.8%) | 266 (-15.6, -73.0, -15.3%) | 385 (-11.3, -69.5, -17.2%) |
| Fidelity | Materials 5,000 | 194 (-29.8, -71.0, -20.2%) | 240 (-25.5, -75.6, -25.3%) | 359 (-18.6, -71.6, -24.0%) |
| Fidelity | ShadowLights 10,000 | 227 (-17.8, -66.1, -6.6%) | 273 (-15.3, -72.3, -15.0%) | 392 (-11.1, -69.0, -16.9%) |
| Fidelity | Outdoor 10,000 | 194 (-29.8, -71.0, -20.2%) | 240 (-25.5, -75.6, -25.3%) | 359 (-18.6, -71.6, -24.0%) |
| Fidelity | Animated | 194 (-34.6, -79.1, -20.2%) |  |  |
| Fidelity | Transparent | 187 (-30.5, -72.0, -20.8%) |  |  |
| Fidelity | Mixed 5,000 | 202 (-31.7, -78.1, -16.7%) |  |  |
| Performance | Static | 129 (-15.8, -80.7, -4.5%) | 168 (-12.5, -82.9, -3.4%) | 270 (-8.2, -78.6, -2.2%) |
| Performance | Lighting | 137 (-15.0, -79.5, -9.6%) | 176 (-12.0, -82.1, -3.3%) | 278 (-8.0, -77.9, -2.1%) |
| Performance | Materials 5,000 | 135 (-15.1, -79.7, -4.2%) | 175 (-12.1, -82.2, -3.3%) | 277 (-8.0, -78.0, -2.1%) |
| Performance | ShadowLights 10,000 | 143 (-14.4, -78.5, -4.0%) | 183 (-11.6, -81.4, -3.2%) | 285 (-7.8, -77.4, -2.1%) |
| Performance | Outdoor 10,000 | 144 (-9.8, -78.5, +1.7%) | 175 (-12.1, -82.2, -3.3%) | 277 (-8.0, -78.0, -2.1%) |
| Performance | Animated | 135 (-24.6, -85.4, -4.2%) |  |  |
| Performance | Transparent | 129 (-15.8, -80.7, -4.5%) |  |  |
| Performance | Mixed 5,000 | 135 (-24.6, -85.4, -4.2%) |  |  |

## Moving characters

`TemporalMotion` now has 11 cases with an animated, skinned character. Error as a share of the error without anti-aliasing (below 1 is better), mean over 8 jitter phases and worst single frame:

| Case | Mean | Worst |
|---|---|---|
| Walking | 0.706 | 0.792 |
| Running | 0.737 | 0.859 |
| Limb movement | 0.666 | 0.769 |
| Standing, animated pose | 0.572 | 0.588 |
| Camera follows the character | 0.845 | 0.965 |
| Enters the view | 0.686 | 0.769 |
| Leaves the view | 0.756 | 0.853 |
| Passes behind an object | 0.766 | 0.847 |
| Change of animation | 0.702 | 0.765 |
| Teleport | 0.709 | 0.860 |
| Fast camera turn | 0.869 | 1.017 |

- No ghosting or trails are visible in the pictures. When the character's motion vectors are broken on purpose, the values rise to 0.94 to 1.21 and the test fails.
- The resolve itself was not changed, so C6's forward movement is preserved.
- **Correction to C6:** the script's rotation takes radians. C6's turning, camera cut and spinning object cases therefore turned much faster than described. They are corrected, and all cases pass.

## Shadow maps by relevance

Lights that lost their shadow map switched within one frame. Now a shadow fades over 0.25 seconds, a light must be 1.5 times as relevant to take another's map, and a camera cut switches at once. A light whose shadow is set to `Always` keeps its map, so artists keep control of important lights.

Sudden changes of a picture tile, with moving camera and lights beyond the budget:

| Scene | Before | After |
|---|---|---|
| Fidelity, 32 lights | 308 | 13 |
| Fidelity, 48 lights | 34 | 8 |
| Fidelity, 100 lights | 30 | 8 |
| Performance, 48 lights | 49 | 14 |
| Performance, 100 lights | 170 | 170 |

**The last row is not shadows.** Standard Performance shades at most 16 lights of each type, and a whole light appears or disappears when it passes that limit. Universal does the same.

## Editor and runtime

- **Window size:** a clean start opened 6,199 pixels wide on a 3,840 pixel screen, because two panels asked for more width than the screen has. It now opens at 80% of the screen, and maximised on small ones. Checked in all four layouts at three scales, and once at a logical width of 1,280. A saved layout that is too wide is brought back into the screen. **Several monitors could not be tested**; this machine has one.
- **Crash on exit:** the Sequencer could read its scene after it was gone. The window change brought the fault to light. Fixed.
- **Used through real mouse and key events, with validation on:** the cinematic tools (sequence, camera cut, title, letterbox, preview, Pilot, undo, save, Play), quality changes while running, Graphics settings with Apply and restart, renderer change, and settings kept over a restart. No validation messages.
- **Compare With Original:** on a scene with reduced meshes it changes 4.7% of the pixels, and switching it off restores the exact picture, from the menu and with `\`.
- **In-game graphics screen, packaged:** all five settings change at once and are kept for the next run and in the other renderer.
- **Seen, not changed:** after Play stops, the Sequencer shows its preview at the playhead again, even if it had been stopped before.

## Debug timing limits

Correctness checks are the same in every configuration, and Release limits are unchanged. The Debug allowance falls from 4 to 2.5 times the Release limit. New in every configuration: four times the work may take at most 12 times as long. Linear work takes 4 times, quadratic 16, so a wrong algorithm fails in Debug too.

## Tests

- **Release: 127 of 127. Debug: 127 of 127.** Both at 7f0da39.
- **Vulkan and synchronisation validation: no messages** in 8 packaged runs of four benchmark scenes, 2 of the feature scene, and the editor runs above, over both renderers.
- **Pictures:** identical to C6 in six scenes and both renderers. Identical to Universal within 5 of 255 at 1080p, 1440p and 4K, except ShadowLights in Performance: 2.5% of the pixels differ, because shadow maps go to the most relevant lights since C6.
- **Projects:** an old and an upgraded project open, play and package.
- **Not run:** Linux, macOS, AMD, Intel, a GPU with less memory, several monitors, and a Modeler build, which needs C8.

## Recommendations for C8

1. Decide about a surface variant without layers and unlit. It is the only known way to bring the main pass in Performance under 3%.
2. Keep `RenderScene` free of the ECS and the editor when its library is split off, and build the Modeler's copy against it, not the original checkout.
3. Find the cause of the two speeds of the sun shadow pass at 1080p.
4. Fade whole lights at the limit of 16 per type in Standard Performance.
5. Run one round on Linux, on an AMD or Intel GPU and on an 8 GB GPU before C9.

# C8

The rest of Foundations (971d813) is merged, so both histories are now one engine. `HephaestusFoundation` owns the renderers, applications without an ECS draw through `SyncFrameScene`, and Hephaestus Modeler runs on it in a clone. One surface shader variant was tried and kept. Work is stopped before C9.

| Commit | Change |
|---|---|
| 9a63f2d, dc2806b, cd31e10 | The surface shader variant, and its CPU cost taken back |
| 2cb27e6 | Merge: the Sequencer replaces the Timeline panel |
| b51e681 | Merge: the Foundation library and the Qt viewport for hosts |
| 58bb710 | Merge: UI render targets, glow maps, image decoding |
| 20c76c1 | FrameScene input for applications without an ECS |
| b7f920c | Lights over the light limit fade instead of switching |
| 31a8c4e | Two faults found with Modeler: pipeline cache folder, light gizmo |
| 265aea6 | Glow map read where it is added: 9 MB less driver memory |
| 0bb7c84 | [Modeler report and patch](MODELER_C8.md) |
| 73bb0fd | Foundation compiled with AVX2 again |

Measurements are packaged Release, RTX 4090, driver 621.47, native resolution, quality High and medians of interleaved rounds (4 at 1080p, 3 at 1440p and 4K). Universal was measured twice. Tables show C8, then its difference to Universal and to C7.

## Against the original thresholds

Cases over a frame time limit in the tables below were repeated with 8 rounds, and this table uses the repeated values. In short series single cases move by up to 9%: Outdoor in Performance at 1440p was +5.4% with 3 rounds, and +1.5% with 8. The thresholds are those of the plan, and the baseline is still 19839aa. Mix and Complex are new scenes (5,000 materials with layers, cut-outs and blending) and are judged separately below, because Universal does not draw material layers.

| Requirement | C7 | C8 | Met |
|---|---|---|---|
| GPU frame, 3% | Outdoor +11% at 1080p | -33 to +1.9%; Mixed 5,000 at 1080p was +4.2% in one of three series, see the sun shadow pass | **Yes** |
| Main pass, 3%, Performance | up to +10% | -15 to +3%; Mixed 5,000 at 1080p +5%, 0.001 ms | **Yes**, but for Mixed 5,000 at 1080p |
| Frame time, 3% | up to +2.1% | -48 to +2.9% | **Yes** |
| Slowest 1% of frames, 5% | up to +3.7% | up to +4.3% | **Yes** |
| GPU memory, 5% | -8 to -35% | -8 to -35%, equal to C7 | **Yes** |
| Scene synchronisation, 3% | -16 to 0% | -17 to +0.8% | **Yes** |
| Render CPU without synchronisation, 3% | up to +5.5%, small scenes +21% | up to +7.6%: Static +0.004 ms, Materials up to +0.018 ms, Outdoor up to +0.036 ms at 4K | **No** |
| Render CPU and synchronisation together | +0.3 to +1.8% in Outdoor | at most +2.7% | for information |
| Pipelines built while drawing, 0 | 0 | 0, checked by test when materials change their kind | **Yes** |

**Exceptions, and why they stay:**

- **Render CPU alone.** The renderer now does work that synchronisation did before. Together they are within 3% of Universal, and nothing was moved between the two to satisfy a limit.
- **Mix and Complex** need up to 11% more frame time than Universal (up to 13% for the slowest 1%), all of it CPU: C8 compares, sorts and draws material layers, which Universal ignores. Their GPU frame is 2 to 8% lower. The same 5,000 materials without layers (Materials) take no longer than in Universal.
- **Main pass of Mixed 5,000** in Performance at 1080p: 0.001 ms above Universal, repeated.

## The surface shader variant: kept

A specialization constant removes the layer, lightmap, unlit, glow map, cut-out and blending code from `triangle.frag`. The material compiler sets one bit for materials that need none of it, and the renderer picks the pipeline from that bit. Everything else uses the general pipeline. Authoring, material identity, GPU records and SPIR-V files are unchanged, and both pipelines exist from the start.

Main pass against C7, from the experiment itself (3 rounds, 2 at 1440p):

| Scene | Fidelity 1080p / 1440p / 4K | Performance 1080p / 1440p / 4K |
|---|---|---|
| Static | -7.1 / -10.3 / -4.5% | 0.0 / -3.8 / -1.9% |
| Lighting | -18.6 / -8.3 / -3.5% | -20.5 / -11.1 / -4.0% |
| ShadowLights 10,000 | -12.2 / -13.9 / -16.4% | -10.7 / -12.9 / -15.0% |
| Mix | +1.2 / -1.6 / -2.4% | -8.1 / -7.7 / -7.7% |
| Complex (every material is complex) | 0.0 / +1.6 / +0.8% | -2.7 / -1.0 / -1.1% |

| Cost | C7 | C8 |
|---|---|---|
| Graphics pipelines at the start | 20 | 22 (one of the two is for UI render targets) |
| Pipeline cache file, Fidelity / Performance | 991 / 836 KB | 1,155 / 975 KB |
| Start with a warm cache, Fidelity / Performance | 0.445 / 0.434 s | 0.446 / 0.440 s |
| First start ever, driver compiles everything | 1.52 / 1.18 s | 1.66 / 1.28 s |
| Shader files and build time | one program | the same program |
| Draw calls in Mix, Complex | 1,603, 2,163 | the same |
| Package without scenes | 27.43 MB | 27.57 MB |
| Render CPU in Mix | – | first +9 to +11%, now equal |

- The first version cost CPU time, because alternating pipelines made the batches need sorting. They are now dealt out by layer and pipeline instead.
- **Pictures are identical to C7** in all 20 comparisons (10 scenes, both renderers).
- A test switches materials between the two pipelines and back: the same picture, and no pipeline compiled.
- **No more variants are recommended.** This one removed the known cause of the main pass excess.

For volumetrics: the variant is chosen in one place from the material, and lighting code is shared, so fog in the surface shader would be written once.

## Regressions found and fixed in C8

- **The renderer was compiled without AVX2.** Runtime gets that option through Jolt; when the renderer moved to Foundation it lost it. Synchronisation in Animated was 15% slower than in C7 and is now within the noise. It applies only when the engine is the top project. Modeler keeps the processor requirement it had.
- **9 MB more driver memory in Fidelity**, in every scene. The glow map was read early and kept across the ray queries. Reading it where it is added gives the memory back, and glow maps now also reach materials with a compiled graph.
- **CPU time with mixed materials**, see above.

## Sun shadow timing

Same program, same scene, different start: the sun shadow pass takes one of a few fixed times. In ShadowLights the C7 program alone was measured between 0.350 and 0.437 ms in Fidelity over several sessions, and Universal between 0.365 and 0.422 ms. Within one start it is steady to 1%.

- C8 and C7 always get the same time in the same session (within 1%), so C8 changed nothing here.
- Against Universal it is -15% at 1080p and +18% at 4K in the same series. A real cost would not change its sign with a resolution that does not affect shadow maps.
- Giving the shadow map its own memory block made no difference in 10 runs each, so that change was not kept.
- The likely cause is where the driver places the shadow map in memory. This was not proven. The frame as a whole stays below Universal.

## Lights over the limit

Standard Performance lights the 16 nearest of each type. Now a light keeps its place until another is about 10% nearer, then fades out over a quarter of a second before the other fades in. The limit is never exceeded, and new lights (a muzzle flash) and camera cuts act at once.

With 100 lights and a moving camera, sudden changes of more than 8 of 255 fell from 924 to 11, and the largest from 72 to 12. Known limit: during a trade the place is briefly darker, because both lights are never lit together.

## Foundation

```mermaid
flowchart TD
  Plugin[HephaestusPluginCore] --> Material[HephaestusMaterialCore]
  Material --> Foundation["HephaestusFoundation<br/>RenderScene, FrameSync, renderers,<br/>meshes, textures, Vulkan"]
  Foundation --> Runtime["HephaestusRuntime<br/>ECS, SceneSync, physics,<br/>scripting, audio, game UI"]
  Runtime --> Editor[HephaestusEditorCore]
  Runtime --> Game[HephaestusGame]
  Editor --> Engine[HephaestusEngine]
  Viewport["HephaestusQtViewport<br/>(Qt only)"] --> Engine
  Foundation --> Modeler[Hephaestus Modeler]
  Viewport --> Modeler
```

Arrows point from a library to what uses it.

- **One scene:** `RenderScene` is the only thing renderers draw. `SceneSync` fills it from the ECS, `SyncFrameScene` from a `FrameScene`, both through the same writer. The engine never builds a `FrameScene`. See [how a scene reaches the renderer](../code-notes/frame-scene.md).
- **Checked by tests:** no Foundation source includes the ECS, physics, scripting, game UI or Qt, and an application that links Foundation alone draws in both renderers.
- **Renderers** are created through the registry, so a later one can be left out of a build. Fidelity and Performance share one implementation and always come together.
- **Size:** Modeler's program grows from 2.10 to 2.88 MB, its deployment from 30.9 to 31.7 MB, with the same DLLs. Diagnostics (228 KB) and material graphs (250 KB) are the largest parts a host may not need. They were not split off.

## FrameScene adapter

| Case | Result |
|---|---|
| Unchanged scene | No geometry, texture or material uploaded, no record changed. About 8 KB per frame for camera, lights and instance lists (22 KB with 1,024 objects) |
| Move an object | One transform |
| Change a material | One record, no mesh, no pipeline |
| Edit a mesh | That mesh only; history is kept |
| Duplicate | Geometry is shared, nothing uploaded |
| Delete, replace the document | Records go; memory does not grow over 60 replacements |
| Cost of describing 5,000 / 20,000 unchanged objects | 0.156 / 0.646 ms |

The described data is read only during the call. The test frees it before the renderer draws. Known limits: every object is compared every frame, and an edited mesh is uploaded whole (3.7 MB per frame at 16,000 faces).

## Modeler

It builds and runs on the consolidated engine with [50 added and 41 removed lines](modeler-c8.patch), made in a clone. All 46 checks of a test that uses its real window pass, with validation too, and its own tests pass. It needs less CPU and GPU time and 67 to 72% less GPU memory. **One visible difference needs a decision:** the original draws with ray-traced global illumination, the consolidated High preset does not. Details are in [MODELER_C8.md](MODELER_C8.md).

## Checks

| Check | Result |
|---|---|
| Release and Debug test suites | 135 of 135 in both |
| Modeler's tests | 2 of 2, Release and Debug |
| Vulkan and synchronisation validation: 10 scenes in both renderers, two projects in the editor, their packages, Modeler | No messages |
| Two older projects, opened as they are and upgraded | Open, play and package. Packages of both kinds draw the same (at most 2 of 255) |
| Personal pipeline cache | Unchanged. Packaged test games had written their own cache files beside it, because a packaged game does not follow `HEPHAESTUS_USER_DATA_ROOT`; they were removed. Such runs also need `HEPHAESTUS_PIPELINE_CACHE_DIR` |

## Frame time

Milliseconds. Against Foundations (one round, before the last two fixes): 1080p: -96% (ShadowLights 10,000) to -18% (Animated, Performance); 4K: -94% (ShadowLights 10,000) to -27% (Static, Performance).

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.306 (-1.4, -0.9%) | 0.331 (-2.1, -1.3%) | 0.427 (-1.5, -1.2%) |
| Fidelity | Lighting | 0.320 (-9.8, -3.6%) | 0.364 (-9.3, -2.0%) | 0.503 (-6.0, -1.3%) |
| Fidelity | Materials 5,000 | 0.485 (-0.1, +0.2%) | 0.462 (-7.8, -2.4%) | 0.479 (+1.1, -3.0%) |
| Fidelity | ShadowLights 10,000 | 0.961 (-46.1, +3.6%) | 0.935 (-47.5, -0.9%) | 1.167 (-34.9, -5.9%) |
| Fidelity | Outdoor 10,000 | 0.950 (+2.2, -1.0%) | 0.946 (+0.0, -0.5%) | 0.909 (-3.6, -5.5%) |
| Fidelity | Animated | 0.450 (-1.1, +1.4%) | – | – |
| Fidelity | Transparent | 0.322 (-1.7, -1.1%) | – | – |
| Fidelity | Mixed 5,000 | 1.119 (-0.8, +2.3%) | – | – |
| Fidelity | Mix | 0.659 (+6.3, -0.2%) | 0.664 (+5.7, +1.1%) | 0.663 (+5.8, -2.3%) |
| Fidelity | Complex | 0.736 (+7.2, -1.9%) | 0.760 (+10.7, +0.9%) | 0.757 (+11.1, -2.1%) |
| Performance | Static | 0.289 (-0.6, -0.4%) | 0.309 (-0.7, -0.4%) | 0.385 (-0.4, -0.4%) |
| Performance | Lighting | 0.303 (-4.4, -2.9%) | 0.337 (-3.2, -1.9%) | 0.449 (-1.6, -1.3%) |
| Performance | Materials 5,000 | 0.441 (-3.6, +0.2%) | 0.466 (-1.3, -0.9%) | 0.452 (-2.9, -4.3%) |
| Performance | ShadowLights 10,000 | 0.882 (-32.1, -0.7%) | 0.887 (-31.3, +6.2%) | 0.903 (-29.2, -0.5%) |
| Performance | Outdoor 10,000 | 0.898 (+1.5, +0.9%) | 0.935 (+5.4, -0.1%) | 0.898 (+2.7, -1.3%) |
| Performance | Animated | 0.470 (+0.8, -0.0%) | – | – |
| Performance | Transparent | 0.303 (-1.0, -1.1%) | – | – |
| Performance | Mixed 5,000 | 1.100 (+1.1, +0.7%) | – | – |
| Performance | Mix | 0.611 (+6.5, -2.9%) | 0.614 (-0.5, -2.7%) | 0.625 (+10.2, -2.5%) |
| Performance | Complex | 0.695 (+9.9, +0.1%) | 0.695 (+9.6, -1.4%) | 0.680 (+9.1, -3.4%) |

### Slowest 1%

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.452 (-4.2, -1.4%) | 0.492 (-1.5, -0.7%) | 0.782 (+0.6, +0.4%) |
| Fidelity | Lighting | 0.473 (-5.2, -0.1%) | 0.524 (-6.7, -1.0%) | 0.828 (+4.6, +1.5%) |
| Fidelity | Materials 5,000 | 0.640 (+1.2, +0.5%) | 0.617 (-3.5, -0.3%) | 0.626 (-1.3, -2.1%) |
| Fidelity | ShadowLights 10,000 | 1.240 (-41.3, +3.2%) | 1.554 (-25.6, +2.0%) | 1.415 (-33.0, -2.9%) |
| Fidelity | Outdoor 10,000 | 1.257 (+6.9, +1.4%) | 1.229 (+2.9, +0.8%) | 1.183 (-2.7, -2.1%) |
| Fidelity | Animated | 0.664 (-0.5, -0.4%) | – | – |
| Fidelity | Transparent | 0.475 (+0.8, -0.6%) | – | – |
| Fidelity | Mixed 5,000 | 1.620 (-1.2, -0.3%) | – | – |
| Fidelity | Mix | 0.836 (+6.8, -1.8%) | 0.865 (+7.0, +1.1%) | 0.849 (+7.4, -0.8%) |
| Fidelity | Complex | 0.960 (+12.2, -3.8%) | 0.959 (+12.3, -1.3%) | 0.950 (+11.9, -0.3%) |
| Performance | Static | 0.472 (+8.3, +4.5%) | 0.469 (+0.1, +0.4%) | 0.783 (+1.6, -0.4%) |
| Performance | Lighting | 0.451 (-2.4, -1.1%) | 0.494 (-2.3, -1.1%) | 0.751 (-3.3, -4.7%) |
| Performance | Materials 5,000 | 0.609 (-2.2, +0.6%) | 0.618 (-0.7, +0.7%) | 0.614 (-0.7, +1.5%) |
| Performance | ShadowLights 10,000 | 1.161 (-26.5, +0.9%) | 1.175 (-26.5, +5.3%) | 1.314 (-17.1, -13.1%) |
| Performance | Outdoor 10,000 | 1.184 (+4.8, +1.7%) | 1.233 (+8.6, +1.3%) | 1.166 (+3.7, +0.7%) |
| Performance | Animated | 0.658 (+0.6, -1.5%) | – | – |
| Performance | Transparent | 0.450 (-1.0, -1.0%) | – | – |
| Performance | Mixed 5,000 | 1.621 (+0.3, +1.3%) | – | – |
| Performance | Mix | 0.788 (+7.0, -4.9%) | 0.818 (+6.5, +0.1%) | 0.797 (+5.7, -1.8%) |
| Performance | Complex | 0.918 (+12.4, +0.6%) | 0.916 (+13.1, +1.7%) | 0.885 (+11.3, -1.8%) |

### GPU frame

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.054 (-7.3, -5.1%) | 0.075 (-6.5, -5.4%) | 0.142 (-3.5, -3.0%) |
| Fidelity | Lighting | 0.070 (-32.9, -14.3%) | 0.106 (-23.6, -6.7%) | 0.216 (-12.3, -2.7%) |
| Fidelity | Materials 5,000 | 0.057 (-5.3, -1.0%) | 0.073 (-4.4, -1.3%) | 0.127 (-2.4, -0.6%) |
| Fidelity | ShadowLights 10,000 | 0.503 (-24.1, -3.9%) | 0.656 (-12.3, +1.2%) | 0.873 (-13.2, -7.8%) |
| Fidelity | Outdoor 10,000 | 0.251 (-7.8, -1.6%) | 0.325 (+1.9, -2.8%) | 0.458 (-1.4, -3.2%) |
| Fidelity | Animated | 0.081 (-27.6, -1.0%) | – | – |
| Fidelity | Transparent | 0.071 (-7.0, -4.9%) | – | – |
| Fidelity | Mixed 5,000 | 0.160 (-9.4, +0.7%) | – | – |
| Fidelity | Mix | 0.090 (-2.4, +0.1%) | 0.116 (-3.4, -0.3%) | 0.195 (-4.2, -0.9%) |
| Fidelity | Complex | 0.089 (-2.7, +0.5%) | 0.116 (-2.4, +1.3%) | 0.197 (-3.2, +1.7%) |
| Performance | Static | 0.039 (-3.4, -1.7%) | 0.054 (-4.3, -3.2%) | 0.101 (-1.3, -1.5%) |
| Performance | Lighting | 0.052 (-20.6, -14.6%) | 0.081 (-11.5, -7.2%) | 0.165 (-4.0, -3.1%) |
| Performance | Materials 5,000 | 0.039 (-5.9, -1.6%) | 0.051 (-5.0, -1.9%) | 0.090 (-3.7, -1.9%) |
| Performance | ShadowLights 10,000 | 0.386 (-10.2, -2.7%) | 0.428 (-11.7, -4.5%) | 0.568 (-9.5, -7.3%) |
| Performance | Outdoor 10,000 | 0.199 (-1.8, -2.9%) | 0.231 (-2.2, -3.1%) | 0.312 (-2.3, -4.1%) |
| Performance | Animated | 0.066 (-29.1, -1.4%) | – | – |
| Performance | Transparent | 0.053 (-5.6, -5.9%) | – | – |
| Performance | Mixed 5,000 | 0.135 (-0.7, +1.1%) | – | – |
| Performance | Mix | 0.063 (-7.1, -3.8%) | 0.083 (-8.3, -5.8%) | 0.142 (-6.1, -4.4%) |
| Performance | Complex | 0.067 (-3.9, -1.8%) | 0.089 (-3.8, -1.7%) | 0.148 (-3.5, -2.1%) |

### Main pass

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.027 (-10.3, -7.1%) | 0.040 (-11.4, -9.3%) | 0.087 (-5.6, -4.5%) |
| Fidelity | Lighting | 0.049 (-18.6, -18.6%) | 0.079 (-11.0, -9.4%) | 0.169 (-7.8, -3.5%) |
| Fidelity | Materials 5,000 | 0.019 (+0.0, +0.0%) | 0.029 (-3.4, -3.4%) | 0.062 (-1.6, -1.6%) |
| Fidelity | ShadowLights 10,000 | 0.134 (-20.1, -12.1%) | 0.206 (-22.7, -12.2%) | 0.407 (-23.9, -16.1%) |
| Fidelity | Outdoor 10,000 | 0.118 (-2.9, -4.5%) | 0.164 (-3.6, -5.9%) | 0.274 (-4.4, -5.3%) |
| Fidelity | Animated | 0.034 (-2.9, -2.9%) | – | – |
| Fidelity | Transparent | 0.052 (-7.3, -5.6%) | – | – |
| Fidelity | Mixed 5,000 | 0.029 (+0.0, +0.0%) | – | – |
| Fidelity | Mix | 0.045 (-1.1, +1.2%) | 0.063 (-3.1, -1.6%) | 0.123 (-6.3, -1.6%) |
| Fidelity | Complex | 0.044 (-2.3, +0.0%) | 0.063 (-3.1, +1.6%) | 0.125 (-4.3, +2.5%) |
| Performance | Static | 0.017 (+0.0, +0.0%) | 0.026 (-3.8, -3.8%) | 0.052 (-1.9, -3.8%) |
| Performance | Lighting | 0.036 (-14.6, -20.5%) | 0.057 (-5.1, -11.1%) | 0.122 (+0.4, -4.0%) |
| Performance | Materials 5,000 | 0.011 (-8.3, -8.3%) | 0.017 (+0.0, +0.0%) | 0.036 (-2.8, -2.8%) |
| Performance | ShadowLights 10,000 | 0.102 (+3.1, -9.1%) | 0.132 (-6.2, -12.8%) | 0.250 (-8.6, -15.3%) |
| Performance | Outdoor 10,000 | 0.098 (+2.1, -5.9%) | 0.121 (+0.0, -4.8%) | 0.182 (-1.7, -6.8%) |
| Performance | Animated | 0.022 (+0.0, -4.5%) | – | – |
| Performance | Transparent | 0.037 (-7.7, -7.7%) | – | – |
| Performance | Mixed 5,000 | 0.023 (+6.5, +2.3%) | – | – |
| Performance | Mix | 0.035 (-10.5, -8.1%) | 0.048 (-11.3, -9.6%) | 0.087 (-8.6, -6.6%) |
| Performance | Complex | 0.036 (-7.9, -5.4%) | 0.051 (-5.7, -3.8%) | 0.090 (-5.9, -4.3%) |

### Sun shadow pass

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.017 (-6.6, -2.7%) | 0.018 (-1.7, +0.2%) | 0.019 (+0.2, +0.2%) |
| Fidelity | Lighting | 0.010 (-4.0, +0.0%) | 0.010 (-4.4, +0.0%) | 0.011 (-7.6, +0.0%) |
| Fidelity | Materials 5,000 | 0.027 (-8.9, -0.1%) | 0.027 (-8.6, -0.1%) | 0.027 (-7.7, -0.3%) |
| Fidelity | ShadowLights 10,000 | 0.358 (-14.8, -0.5%) | 0.431 (+7.9, +9.0%) | 0.436 (+18.2, +0.1%) |
| Fidelity | Outdoor 10,000 | 0.123 (-12.4, +1.2%) | 0.143 (+9.7, -0.0%) | 0.146 (+4.5, +0.0%) |
| Fidelity | Animated | 0.037 (-44.2, +0.0%) | – | – |
| Fidelity | Transparent | 0.009 (-6.3, +0.0%) | – | – |
| Fidelity | Mixed 5,000 | 0.118 (-13.2, +0.4%) | – | – |
| Fidelity | Mix | 0.035 (-3.9, +0.0%) | 0.034 (-5.7, -0.1%) | 0.035 (-4.6, -0.2%) |
| Fidelity | Complex | 0.034 (-4.9, +0.0%) | 0.035 (-3.1, +0.2%) | 0.035 (-3.5, -0.1%) |
| Performance | Static | 0.011 (-7.7, -0.6%) | 0.011 (-7.5, -0.3%) | 0.012 (-8.3, -0.3%) |
| Performance | Lighting | 0.006 (-6.6, +0.1%) | 0.006 (-7.3, +0.0%) | 0.006 (-6.5, -0.5%) |
| Performance | Materials 5,000 | 0.017 (-9.1, +0.0%) | 0.017 (-10.5, -0.4%) | 0.018 (-9.8, +0.0%) |
| Performance | ShadowLights 10,000 | 0.274 (-6.5, +0.0%) | 0.279 (-6.5, -0.1%) | 0.281 (-3.3, +0.0%) |
| Performance | Outdoor 10,000 | 0.091 (-5.9, -0.0%) | 0.093 (-5.9, +0.0%) | 0.093 (-4.6, +0.0%) |
| Performance | Animated | 0.034 (-44.4, -0.1%) | – | – |
| Performance | Transparent | 0.006 (+2.3, +0.0%) | – | – |
| Performance | Mixed 5,000 | 0.099 (-2.5, +1.5%) | – | – |
| Performance | Mix | 0.018 (-4.9, +1.1%) | 0.018 (-5.9, +0.2%) | 0.018 (-3.9, +0.0%) |
| Performance | Complex | 0.020 (-1.7, -0.0%) | 0.020 (-2.8, -0.2%) | 0.021 (-0.5, +0.2%) |

### Synchronisation

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.017 (-14.0, -4.0%) | 0.018 (-11.3, -1.7%) | 0.017 (-12.5, -4.4%) |
| Fidelity | Lighting | 0.011 (-12.2, -4.3%) | 0.011 (-15.5, -2.7%) | 0.011 (-15.1, -2.7%) |
| Fidelity | Materials 5,000 | 0.207 (-8.8, -1.0%) | 0.200 (-12.0, -2.6%) | 0.200 (-11.1, -2.8%) |
| Fidelity | ShadowLights 10,000 | 0.296 (-2.9, +6.0%) | 0.293 (-4.2, +2.1%) | 0.270 (-12.0, -2.3%) |
| Fidelity | Outdoor 10,000 | 0.296 (-2.5, -1.7%) | 0.291 (-6.2, -0.8%) | 0.292 (-5.0, -0.1%) |
| Fidelity | Animated | 0.108 (-2.9, +3.0%) | – | – |
| Fidelity | Transparent | 0.025 (-12.8, -4.5%) | – | – |
| Fidelity | Mixed 5,000 | 0.395 (-4.8, +3.7%) | – | – |
| Fidelity | Mix | 0.255 (+12.2, -1.0%) | 0.260 (+13.5, +2.8%) | 0.243 (+8.2, -5.8%) |
| Fidelity | Complex | 0.276 (+19.7, -2.9%) | 0.294 (+28.5, +4.1%) | 0.277 (+22.0, -0.8%) |
| Performance | Static | 0.017 (-12.2, -0.3%) | 0.018 (-10.9, -2.2%) | 0.017 (-13.9, -2.9%) |
| Performance | Lighting | 0.011 (-13.9, +1.8%) | 0.011 (-16.7, -2.8%) | 0.011 (-12.3, -4.5%) |
| Performance | Materials 5,000 | 0.200 (-11.4, -1.2%) | 0.207 (-9.1, -1.1%) | 0.203 (-10.3, -1.4%) |
| Performance | ShadowLights 10,000 | 0.279 (-6.1, -2.7%) | 0.280 (-9.9, +2.4%) | 0.284 (-4.5, -7.2%) |
| Performance | Outdoor 10,000 | 0.319 (+0.1, +4.5%) | 0.328 (+8.6, +2.0%) | 0.290 (-4.3, +1.0%) |
| Performance | Animated | 0.120 (+7.1, +4.4%) | – | – |
| Performance | Transparent | 0.025 (-13.1, -3.0%) | – | – |
| Performance | Mixed 5,000 | 0.398 (-3.4, +1.8%) | – | – |
| Performance | Mix | 0.249 (+10.7, -5.7%) | 0.245 (-2.0, -3.3%) | 0.247 (+9.6, -5.2%) |
| Performance | Complex | 0.278 (+22.5, -0.2%) | 0.284 (+24.5, +1.5%) | 0.268 (+19.0, -3.1%) |

### Render CPU without synchronisation

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.064 (+3.1, -5.7%) | 0.072 (+5.7, -0.3%) | 0.064 (+4.9, -12.0%) |
| Fidelity | Lighting | 0.059 (-60.5, -1.7%) | 0.054 (-65.0, -3.6%) | 0.059 (-61.6, +1.4%) |
| Fidelity | Materials 5,000 | 0.254 (+5.7, +1.8%) | 0.240 (-2.7, -2.2%) | 0.251 (+7.6, -4.8%) |
| Fidelity | ShadowLights 10,000 | 0.643 (-55.8, +2.0%) | 0.626 (-57.1, -1.8%) | 0.600 (-59.0, -0.4%) |
| Fidelity | Outdoor 10,000 | 0.629 (+3.7, -1.9%) | 0.633 (+2.7, -0.5%) | 0.597 (-3.2, -7.0%) |
| Fidelity | Animated | 0.100 (+1.3, +0.9%) | – | – |
| Fidelity | Transparent | 0.080 (+5.5, -2.6%) | – | – |
| Fidelity | Mixed 5,000 | 0.334 (+1.2, +1.9%) | – | – |
| Fidelity | Mix | 0.379 (+1.2, -1.5%) | 0.386 (+1.8, +0.4%) | 0.402 (+4.7, -0.9%) |
| Fidelity | Complex | 0.438 (+0.2, -1.9%) | 0.447 (+2.2, -0.9%) | 0.463 (+6.7, -0.9%) |
| Performance | Static | 0.066 (+15.8, +7.9%) | 0.069 (+21.7, +0.7%) | 0.061 (+6.7, +0.7%) |
| Performance | Lighting | 0.067 (-36.1, +25.2%) | 0.053 (-46.6, +2.8%) | 0.056 (-39.6, +1.4%) |
| Performance | Materials 5,000 | 0.221 (+1.9, -0.6%) | 0.236 (+5.0, -0.4%) | 0.229 (+3.0, -3.3%) |
| Performance | ShadowLights 10,000 | 0.584 (-40.4, -0.1%) | 0.589 (-38.6, +9.8%) | 0.598 (-37.4, +2.1%) |
| Performance | Outdoor 10,000 | 0.561 (+2.9, -0.8%) | 0.587 (+4.3, -0.4%) | 0.590 (+6.4, -1.7%) |
| Performance | Animated | 0.092 (-3.0, -0.9%) | – | – |
| Performance | Transparent | 0.073 (+6.8, -0.7%) | – | – |
| Performance | Mixed 5,000 | 0.307 (+4.0, +0.3%) | – | – |
| Performance | Mix | 0.341 (+2.4, -2.1%) | 0.346 (-2.3, -3.5%) | 0.350 (+6.0, -0.6%) |
| Performance | Complex | 0.389 (+0.3, -1.3%) | 0.394 (+1.9, -2.0%) | 0.393 (+2.3, -1.7%) |

### Render CPU and synchronisation

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 0.081 (-1.1, -5.4%) | 0.090 (+1.9, -0.6%) | 0.081 (+0.7, -10.6%) |
| Fidelity | Lighting | 0.070 (-56.8, -2.2%) | 0.065 (-61.1, -3.4%) | 0.070 (-58.0, +0.7%) |
| Fidelity | Materials 5,000 | 0.461 (-1.3, -0.0%) | 0.439 (-7.5, -2.7%) | 0.447 (-2.5, -4.6%) |
| Fidelity | ShadowLights 10,000 | 0.939 (-46.6, +3.2%) | 0.910 (-48.3, -0.7%) | 0.878 (-50.4, -2.8%) |
| Fidelity | Outdoor 10,000 | 0.923 (+1.4, -1.5%) | 0.925 (-0.2, -0.5%) | 0.888 (-3.7, -5.4%) |
| Fidelity | Animated | 0.208 (-1.4, +2.0%) | – | – |
| Fidelity | Transparent | 0.106 (+0.5, -3.2%) | – | – |
| Fidelity | Mixed 5,000 | 0.728 (-2.1, +2.9%) | – | – |
| Fidelity | Mix | 0.634 (+5.4, -1.3%) | 0.646 (+6.2, +1.3%) | 0.645 (+5.8, -1.8%) |
| Fidelity | Complex | 0.713 (+6.8, -2.4%) | 0.744 (+11.5, +1.4%) | 0.733 (+11.1, -1.6%) |
| Performance | Static | 0.083 (+8.6, +6.1%) | 0.087 (+13.9, +0.2%) | 0.078 (+1.4, -0.1%) |
| Performance | Lighting | 0.078 (-33.6, +21.2%) | 0.064 (-43.2, +1.8%) | 0.067 (-36.4, +0.5%) |
| Performance | Materials 5,000 | 0.421 (-5.0, -1.1%) | 0.440 (-2.5, -2.4%) | 0.433 (-3.7, -2.4%) |
| Performance | ShadowLights 10,000 | 0.863 (-32.4, -0.9%) | 0.870 (-31.3, +7.4%) | 0.886 (-29.3, -0.2%) |
| Performance | Outdoor 10,000 | 0.880 (+1.5, +1.0%) | 0.911 (+5.1, -0.0%) | 0.877 (+2.5, -1.3%) |
| Performance | Animated | 0.215 (+2.6, +1.4%) | – | – |
| Performance | Transparent | 0.098 (+1.0, -1.3%) | – | – |
| Performance | Mixed 5,000 | 0.705 (-0.3, +1.1%) | – | – |
| Performance | Mix | 0.589 (+5.5, -3.4%) | 0.591 (-2.1, -3.4%) | 0.595 (+7.1, -4.4%) |
| Performance | Complex | 0.670 (+8.9, -0.3%) | 0.674 (+9.7, -1.1%) | 0.661 (+8.4, -2.8%) |

### GPU memory of the process, MB

| Renderer | Scene | 1080p | 1440p | 4K |
|---|---|---|---|---|
| Fidelity | Static | 187 (-30.5, +0.0%) | 233 (-26.1, +0.0%) | 352 (-18.9, +0.0%) |
| Fidelity | Lighting | 220 (-18.2, +0.0%) | 266 (-15.6, +0.0%) | 385 (-11.3, +0.0%) |
| Fidelity | Materials 5,000 | 194 (-29.8, +0.0%) | 240 (-25.5, +0.0%) | 359 (-18.6, +0.0%) |
| Fidelity | ShadowLights 10,000 | 227 (-17.8, +0.0%) | 273 (-15.3, +0.0%) | 392 (-11.1, +0.0%) |
| Fidelity | Outdoor 10,000 | 194 (-29.8, +0.0%) | 240 (-25.5, +0.0%) | 359 (-18.6, +0.0%) |
| Fidelity | Animated | 194 (-34.6, +0.0%) | – | – |
| Fidelity | Transparent | 187 (-30.5, +0.0%) | – | – |
| Fidelity | Mixed 5,000 | 194 (-34.6, +0.0%) | – | – |
| Fidelity | Mix | 194 (-29.8, +0.0%) | 240 (-25.5, +0.0%) | 359 (-18.6, +0.0%) |
| Fidelity | Complex | 194 (-29.8, +0.0%) | 240 (-25.5, +0.0%) | 359 (-18.6, +0.0%) |
| Performance | Static | 129 (-15.8, +0.0%) | 168 (-12.5, +0.0%) | 270 (-8.2, +0.0%) |
| Performance | Lighting | 137 (-15.0, +0.0%) | 176 (-12.0, +0.0%) | 278 (-8.0, +0.0%) |
| Performance | Materials 5,000 | 135 (-15.1, +0.0%) | 175 (-12.1, +0.0%) | 277 (-8.0, +0.0%) |
| Performance | ShadowLights 10,000 | 152 (-9.3, +5.9%) | 183 (-11.6, +0.0%) | 285 (-7.8, +0.0%) |
| Performance | Outdoor 10,000 | 135 (-15.1, +0.0%) | 175 (-12.1, +0.0%) | 277 (-8.0, +0.0%) |
| Performance | Animated | 135 (-24.6, +0.0%) | – | – |
| Performance | Transparent | 129 (-15.8, +0.0%) | – | – |
| Performance | Mixed 5,000 | 135 (-24.6, +0.0%) | – | – |
| Performance | Mix | 135 (-15.1, +0.0%) | 175 (-12.1, +0.0%) | 277 (-8.0, +0.0%) |
| Performance | Complex | 135 (-15.1, +0.0%) | 175 (-12.1, +0.0%) | 277 (-8.0, +0.0%) |

## Not checked

- Linux, macOS, AMD, Intel, and GPUs with less memory.
- The first start with a processor without AVX2: the engine and games need it, as before.
- Glow maps on a compiled material graph were checked in the code, not in a picture.
- Modeler with a person working in it for longer.

Glow maps have gaps that came with Foundations: they are not saved for materials set on an entity itself, not available through automation, and not imported from glTF.

## Recommendations for C9

1. Run one round on Linux, on an AMD or Intel GPU and on an 8 GB GPU. The sun shadow timing should be looked at there too.
2. Decide how Modeler should light its view (as before with ray-traced light, or the even High preset), then move it to this engine with the patch.
3. Close the glow map gaps before calling the feature complete.
4. Upload only the changed part of an edited mesh if Modeler is to work on dense meshes.
5. Review and merge the branch as a whole. Keep the performance tables here as the baseline for volumetrics.
