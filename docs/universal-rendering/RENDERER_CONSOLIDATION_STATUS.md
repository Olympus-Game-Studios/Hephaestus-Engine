# Renderer Consolidation: status and results

Updated 2026-12-28. Companion to the [integration design](RENDERER_CONSOLIDATION_PLAN.md). "Universal" is 19839aa, "Foundations" is 971d813.

| Milestone | State |
|---|---|
| C0 Baselines | Done |
| C1 Preparation | Done: d855130 |
| C2 Merge to 3f34e33 | Done: e33c3fe, fixes in 938f99d |
| C3 Merge to 515521d | Done: e232229 |
| C4 Merge to ca1c9a0 | Done: the merge commit after it |
| C5 to C9 | Not started. Work is stopped for review |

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
