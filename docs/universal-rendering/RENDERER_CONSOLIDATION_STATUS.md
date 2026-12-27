# Renderer Consolidation: status and results

Updated 2026-12-28. Companion to the [integration design](RENDERER_CONSOLIDATION_PLAN.md). "Universal" is 19839aa, "Foundations" is 971d813.

| Milestone | State |
|---|---|
| C0 Baselines | Done |
| C1 Preparation | Done: d855130 |
| C2 Merge to 3f34e33 | Done: the merge commit that adds this file |
| C3 to C9 | Not started |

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
| `.hemshader` interface version 2 | Version 3 | Replaced; Foundations' version 2 files are refused with a message |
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
- **Fidelity GPU time rises 4 to 5% in the instanced scenes** (0.007 to 0.031 ms). It is in the sun shadow pass and stays with Universal's shader binaries, so the likely cause is the vertex growing from 44 to 52 bytes for the lightmap UVs. The same pass got faster in Performance. A position-only stream for shadow passes would remove it.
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

- Foundations' 2.4 ms of CPU in the Lighting scene is not explained. Profile it before C5 and C6.
- Inline scene materials do not save lightmaps, and the asset reference index does not list lightmap and layer textures. Both are the same in Foundations.
- `.hemshader` files saved by Foundations builds must be saved again. Packaging does it by itself.
