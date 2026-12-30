# Renderer Consolidation: final report

31 December 2026. Result of milestone C9, its closeout, and the end of the [Renderer Consolidation](RENDERER_CONSOLIDATION_PLAN.md). The course of the work is in the [status document](RENDERER_CONSOLIDATION_STATUS.md).

- **Universal** is 19839aa (`feature/universal-rendering`), **Foundations** is 971d813 (`fix/no-qt-lottie`). Both are contained in `integration/renderer-consolidation`.
- C9 (ca429e3 to 80e1e37) and the closeout after it are pushed. Nothing is merged into main.
- Everything was measured on one computer: Windows 11, i9-13900KF, 64 GB, RTX 4090 with driver 621.47. **No other graphics card has run this code.** A Linux build was tested in a container with a software driver.

## Contents

1. [Readiness](#1-readiness)
2. [What C9 changed](#2-what-c9-changed)
3. [Features](#3-features)
4. [Architecture](#4-architecture)
5. [Performance](#5-performance)
6. [Memory](#6-memory)
7. [Layered materials](#7-layered-materials)
8. [Pictures](#8-pictures)
9. [Stability](#9-stability)
10. [Hardware](#10-hardware)
11. [Integration audit](#11-integration-audit)
12. [Open defects](#12-open-defects)
13. [Performance exceptions](#13-performance-exceptions)
14. [Modeler](#14-modeler)
15. [Migration](#15-migration)
16. [Merging and rolling back](#16-merging-and-rolling-back)
17. [Technical debt](#17-technical-debt)
18. [Volumetrics](#18-volumetrics)
19. [Not checked](#19-not-checked)
20. [Closeout: CI](#20-closeout-ci)
21. [Closeout: memory over time](#21-closeout-memory-over-time)
22. [Closeout: dynamic resolution](#22-closeout-dynamic-resolution)
23. [Closeout: project validation](#23-closeout-project-validation)
24. [Closeout: damaged compressed textures](#24-closeout-damaged-compressed-textures)
25. [Recommendation and tasks after the merge](#25-recommendation-and-tasks-after-the-merge)

## 1. Readiness

| Purpose | Ready? | Why, and what is missing |
|---|---|---|
| **Continued engine development** | **Yes** | Both histories are one engine, all tests pass, and the performance limits are met but for the listed exceptions |
| **Merging into main** | **Yes, after CI has passed** | main has no commits of its own since the branches split, so there are no conflicts. See [CI](#20-closeout-ci) |
| **Internal game production** | **Yes, on Windows with NVIDIA cards** | Old projects open and package. Teams with other cards should first run the [validation package](#10-hardware) |
| **External developer testing** | **Not yet** | Needs one passing run each of the validation package on AMD, on Intel and on a card with 8 GB or less |
| **Public release** | **No** | As above, and in addition: Linux on a real graphics card and macOS tested or declared unsupported, a processor without AVX2 refused with a message, and a person's judgement of the pictures in real game content |

## 2. What C9 changed

| Commit | Change |
|---|---|
| ca429e3 | `--user-data <dir>` for packaged games. Tests started by hand no longer write into personal folders |
| 6e1b3f2 | Modeler patch: ray-traced lighting is a view option and off at first |
| 7d77063 | The first discrete GPU is chosen instead of the first one listed |
| 92cbf25 | Layered surfaces no longer read a glow map they do not show |
| ee9711c | Undo history ends with its scene |
| 6f41f3a | Material textures stay within the limits of smaller graphics drivers |
| abeda60 | Linux builds again and finds the built-in meshes |
| b0ebafe | Textures compressed at the same time come out right |
| 1a1a958 | Validation package for other computers |
| 80e1e37 | This report, the volumetrics plan revised |

**Checking on other systems and for a long time found eight faults.** All but the glow map read are older than the consolidation. Seven are fixed:

| Fault | Effect | Shown by |
|---|---|---|
| **Texture compression raced** | The first textures packaged or imported together had a few wrong blocks, up to 75 of 255 off, different ones each time. AMD's encoder marks its tables ready before it fills them | A test: 12 to 15 of 16 textures wrong before, 0 now |
| **More textures than small drivers allow** | The surface shader has 512 textures. Some drivers allow 200 images or 64 samplers for each shader stage, others 16 samplers. What happens beyond that is undefined | Simulated limits: 14 validation errors before, 0 now, same pictures |
| **Linux did not build** | One missing include | GCC 13 |
| **Linux did not draw built-in shapes** | `builtin://cube` lost a slash, and tests crashed on the missing mesh | Three test programs crashed before and pass now |
| **Undo could restore another scene** | Undo steps were kept by the scene's memory address and never removed. A later scene at the same address received them. They also filled memory: 4.6 GB after 180 edited and saved scenes | A test that fails without the fix |
| **Laptops would use the integrated GPU** when it is listed first | Slow without a message | By reading; there is no such computer here |
| **Layered surfaces read a glow map they do not show** | 0.001 to 0.003 ms | Measured |

The eighth, GPU memory growing when a window is resized, turned out to be a counter of Windows and not memory, see [memory over time](#21-closeout-memory-over-time).

**Games packaged before b0ebafe should be packaged again,** see [damaged compressed textures](#24-closeout-damaged-compressed-textures).

**The closeout fixed one more fault:** upgrading a project on Linux left paths with backslashes unchanged.

## 3. Features

| Area | From Universal | From Foundations |
|---|---|---|
| Renderers | Standard Fidelity and Standard Performance, registry, capabilities, quality profiles, live quality changes | Settings of its passes, in the same table |
| Scene | `RenderScene`, incremental synchronisation, spatial index | FrameScene as input for applications without an ECS |
| Drawing | Instancing, culling, persistent instance rows and materials | Automatic mesh levels, surface detail, up to 4 camera views, render targets |
| Materials | Universal materials, graphs, compiler, cooking, compatibility reports | Layers, lightmaps, Multiply, vertex waves, glow maps |
| Temporal | – | Motion vectors, temporal accumulation, engine upscaler, FSR 1, FSR 3.1, dynamic resolution, depth of field, motion blur |
| Lighting | Shadow culling | Light grid, area lights, emissive lights, light importance, cached shadow tiles, camera-following GI, ray-traced reflections, screen-space reflections |
| Pipelines | Prepared before the first draw, checked cache file | Joined to the same preparation |
| Animation | – | Curves, clips, Sequencer, cinematics, physical cameras |
| Assets | – | `.he*` names, project upgrade, compressed textures and skies, automatic import, OpenEXR, background loading |
| Runtime | Scene load tracing, faster scene writer | Game modules, archives, video, runtime meshes, UI paths, UI in render targets, graphics settings screen |
| Tools | `renderer.*` automation, percentiles, baseline script | Frame benchmark, picture regression tests, Linux build |
| Libraries | – | `HephaestusFoundation`, `HephaestusQtViewport`, boundary tests |

Where both had their own version, one was chosen: Universal's for scene, batching, materials, pipelines and quality settings, Foundations' for passes, temporal work, lighting and assets. The full list of replaced code is in the status document, one table per milestone.

## 4. Architecture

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

An arrow points from a library to what uses it. A frame:

```mermaid
flowchart LR
  ECS -->|SceneSync, changes only| RS[RenderScene]
  FS[FrameScene] -->|SyncFrameScene, compared by value| RS
  RS --> R{Registry}
  R --> F[Standard Fidelity]
  R --> P[Standard Performance]
  F & P --> S[Shadows] --> G[GI, reflections<br/>if enabled] --> M[Main pass] --> T[Temporal and<br/>upscaling if enabled] --> O[Post effects,<br/>tone map, overlays]
```

**Boundaries, each held by a test or the build:**

| Rule | Held by |
|---|---|
| Foundation includes no ECS, physics, scripting, game UI or Qt | Source test, and a program that links Foundation alone and draws in both renderers |
| Renderers draw only a `RenderScene` | Interface: `RenderFrame` takes nothing else |
| The engine never builds a `FrameScene` | Not enforced. True today: only the adapter and two tests name the type |
| The game has no Qt dependency | CI looks at the finished program |
| The material compiler is not in packages | Packaging test |
| Modeler links only Foundation and the viewport | Its own dependency check |

One specialization constant removes layers, lightmaps, glow maps, cut-outs and blending from the surface shader for materials that need none. No further variants exist or are recommended.

## 5. Performance

Frame time and GPU time in ms, medians, High, no frame limit, windowed. Scenes marked \* are new in C8 and have material layers, which Universal ignores and Foundations' build did not have as a scene, see [exceptions](#13-performance-exceptions).

**Standard Fidelity, 1080p**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.306 | -1.4% | -50.8% | -0.8% | 0.055 | -7.1% | -85.8% |
| Lighting | 0.320 | -9.9% | -87.6% | -7.2% | 0.070 | -33.0% | -87.6% |
| Materials 5,000 | 0.469 | -2.0% | -88.6% | -1.2% | 0.057 | -4.3% | -94.2% |
| Shadow lights 10,000 | 0.944 | -47.1% | -95.6% | -41.8% | 0.513 | -22.9% | -90.1% |
| Outdoor 10,000 | 0.937 | +0.8% | -90.9% | +1.8% | 0.253 | -7.5% | -92.3% |
| Animated | 0.476 | +2.0% | -78.9% | +1.2% | 0.082 | -27.4% | -95.4% |
| Transparent | 0.322 | -1.6% | -72.6% | -1.5% | 0.071 | -7.2% | -93.2% |
| Mixed 5,000 | 1.126 | +0.7% | -83.5% | +1.7% | 0.162 | -8.4% | -88.5% |
| Mix \* | 0.653 | +3.4% | – | +8.7% | 0.090 | -2.4% | – |
| Complex \* | 0.744 | +11.2% | – | +12.4% | 0.090 | -2.0% | – |

**Standard Performance, 1080p**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.290 | -0.3% | -45.0% | -0.2% | 0.039 | -2.4% | -62.5% |
| Lighting | 0.303 | -4.4% | -88.2% | -2.2% | 0.052 | -20.7% | -83.1% |
| Materials 5,000 | 0.454 | -2.5% | -87.1% | -2.0% | 0.039 | -6.7% | -87.8% |
| Shadow lights 10,000 | 0.877 | -32.1% | -94.2% | -27.1% | 0.387 | -8.6% | -90.1% |
| Outdoor 10,000 | 0.894 | +0.3% | -90.1% | +2.9% | 0.199 | -2.7% | -88.3% |
| Animated | 0.477 | +1.7% | -17.5% | +1.6% | 0.066 | -29.1% | -48.2% |
| Transparent | 0.303 | -1.1% | -46.5% | +1.6% | 0.052 | -6.3% | -59.8% |
| Mixed 5,000 | 1.100 | -0.1% | -82.6% | +1.3% | 0.136 | +0.3% | -88.8% |
| Mix \* | 0.618 | +3.4% | – | +8.4% | 0.063 | -7.9% | – |
| Complex \* | 0.690 | +9.6% | – | +12.4% | 0.067 | -3.8% | – |

**Standard Fidelity, 4K**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.426 | -1.1% | -65.8% | -1.0% | 0.143 | -3.0% | -82.2% |
| Lighting | 0.502 | -6.3% | -79.6% | +7.5% | 0.216 | -12.9% | -75.6% |
| Materials 5,000 | 0.477 | +0.7% | -87.6% | -0.6% | 0.127 | -2.5% | -86.0% |
| Shadow lights 10,000 | 1.163 | -35.2% | -94.5% | -23.7% | 0.869 | -13.4% | -86.7% |
| Outdoor 10,000 | 0.943 | +0.5% | -90.7% | +4.3% | 0.438 | -5.9% | -84.7% |
| Mix \* | 0.652 | +3.9% | – | +5.9% | 0.194 | -4.2% | – |
| Complex \* | 0.749 | +8.2% | – | +11.3% | 0.195 | -4.1% | – |

**Standard Performance, 4K**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.385 | -0.2% | -26.4% | -1.3% | 0.102 | -1.0% | -61.8% |
| Lighting | 0.450 | -1.6% | -82.0% | +0.2% | 0.165 | -4.1% | -71.7% |
| Materials 5,000 | 0.433 | -6.5% | -87.2% | -0.6% | 0.090 | -3.4% | -81.3% |
| Shadow lights 10,000 | 0.885 | -32.0% | -94.3% | -14.9% | 0.567 | -10.1% | -90.5% |
| Outdoor 10,000 | 0.901 | +1.1% | -89.8% | +5.1% | 0.319 | +0.3% | -82.7% |
| Mix \* | 0.616 | +3.4% | – | +5.8% | 0.141 | -6.7% | – |
| Complex \* | 0.689 | +7.3% | – | +13.8% | 0.147 | -4.0% | – |

Shadow lights and all layered scenes have 3 rounds, Animated 16, the others at 1080p 8. At 4K Lighting and Outdoor have 8 and the others 3. Foundations has 1 round. Animated and the repeated 4K scenes use the final build, the others the one before the last three engine changes; the final build was compared with that one in four scenes and is within 1.5% in frame time and 0.5% in GPU time, which is noise.

**Against the thresholds, without the layered scenes:**

| Requirement | Result | Met |
|---|---|---|
| GPU frame, +3% | -33 to +0.3% | **Yes** |
| Frame time, +3% | -47 to +2.0% | **Yes** |
| GPU memory, +5% | -32 to -8% | **Yes** |
| Main pass, +3% | -24 to +2.1%, but Mixed 5,000 in Performance at 1080p | **No**, 0.002 ms |
| Slowest 1% of frames, +5% | -42 to +4.3%, but Lighting in Fidelity +7.5% and Outdoor in Performance +5.1%, both at 4K | **No**, 0.06 ms each |
| Render CPU without synchronisation, +3% | up to +10% | **No**, at most 0.017 ms |
| Synchronisation and render CPU together | -61 to +3.6% | For information |
| Pipelines built while drawing, 0 | 0 | **Yes** |

**Start of a packaged game** until the first scene is ready (Mix, 6 rounds):

| | Fidelity C7 | Fidelity C9 | Performance C7 | Performance C9 |
|---|---|---|---|---|
| The driver has never seen the shaders | 1.51 s | 1.66 s | 1.14 s | 1.24 s |
| Warm, with the pipeline cache | 0.44 s | 0.45 s | 0.44 s | 0.44 s |

The first start is 0.1 to 0.15 s longer because of the lightweight surface variant approved in C8. Universal was not measured here, because it cannot keep its pipeline cache away from the personal one.

## 6. Memory

GPU memory of the process in MB, as Windows counts it. In brackets: against Universal, against Foundations. The limit was +5%.

| Scene | Fidelity 1080p | Performance 1080p | Fidelity 4K | Performance 4K |
|---|---|---|---|---|
| Static | 187 (-30.5%, -72.0%) | 137 (-10.2%, -79.5%) | 352 (-18.9%, -72.1%) | 270 (-8.2%, -78.6%) |
| Lighting | 220 (-18.2%, -67.1%) | 145 (-9.7%, -78.3%) | 385 (-11.3%, -69.5%) | 278 (-8.0%, -77.9%) |
| Materials 5,000 | 194 (-29.8%, -71.0%) | 135 (-15.1%, -79.7%) | 359 (-18.6%, -71.6%) | 277 (-8.0%, -78.0%) |
| Shadow lights 10,000 | 227 (-17.8%, -66.1%) | 143 (-14.4%, -78.5%) | 392 (-11.1%, -69.0%) | 285 (-7.8%, -77.4%) |
| Outdoor 10,000 | 194 (-29.8%, -71.0%) | 135 (-15.1%, -79.7%) | 359 (-18.6%, -71.6%) | 277 (-8.0%, -78.0%) |
| Animated | 202 (-31.7%, -78.1%) | 135 (-24.6%, -85.4%) | – | – |
| Transparent | 187 (-30.5%, -72.0%) | 137 (-10.2%, -79.5%) | – | – |
| Mixed 5,000 | 202 (-31.7%, -78.1%) | 135 (-24.6%, -85.4%) | – | – |
| Mix * | 194 (-29.8%, –) | 135 (-15.1%, –) | 359 (-18.6%, –) | 277 (-8.0%, –) |
| Complex * | 194 (-29.8%, –) | 135 (-15.1%, –) | 359 (-18.6%, –) | 277 (-8.0%, –) |

The architecture brings the reduction, not lower settings: large targets have their own allocations, shadow maps, bloom and GI targets exist only while used, and upload buffers are released.

## 7. Layered materials

Measured with a wall that fills a 4K picture, High. Milliseconds of the main pass.

| Material | Fidelity | Performance |
|---|---|---|
| Lit, no layers | 0.301 | 0.136 |
| 1, 2, 3, 4 layers of one colour | 0.100, 0.131, 0.159, 0.184 | 0.074, 0.102, 0.128, 0.153 |
| 1, 2, 3, 4 layers with a texture | 0.125, 0.179, 0.230, 0.284 | 0.095, 0.142, 0.188, 0.235 |
| 1, 2, 3, 4 layers with every feature | 0.148, 0.208, 0.273, 0.339 | 0.114, 0.172, 0.231, 0.292 |

- **Each layer adds the same:** about 0.027 ms with a colour, 0.05 ms with a texture and 0.06 ms with every feature. There is no cliff up to the maximum of 4.
- Layered surfaces are not lit by the scene, so in Fidelity three textured layers cost less than one lit surface.
- Scrolling, rotation, turbulence, environment mapping and alpha test cost nothing measurable. Stretch, waves, noise, specular and picture sequences cost 0.003 to 0.006 ms each.

**Against C7 with equal materials** (4K, Performance): lit surfaces -5% through the lightweight shader, one textured layer +2%, four +6% (0.013 ms on a full 4K screen). One cause was found and removed, the unused glow map read (0.001 to 0.003 ms). The rest was not traced. In Fidelity both are equal. The scenes Mix and Complex, with 5,000 materials each, are within 2% of C7 in Fidelity and 2 to 6% faster in Performance.

**CPU: the one thing to know about scale.** Materials written into the scene are compared with their previous value every frame, and layers make them larger. 5,000 objects that never change:

| Material of each object | Synchronisation | Main pass | GPU memory |
|---|---|---|---|
| Without layers | 0.20 ms | 0.040 ms | 194 MB |
| 1, 2, 3, 4 colour layers | 0.29, 0.37, 0.43, 0.50 ms | 0.047 ms with 4 | |
| 4 textured layers | 0.65 ms | 0.070 to 0.074 ms | 242 MB |
| **4 textured layers from a `.hematerial` file** | **0.16 ms** | 0.056 ms | |

That is about 18 ns for each object and layer. **Use material files for layered materials on many objects:** they are compared by name, and equal ones are drawn together. 5,000 different values instead of equal ones cost no more CPU time and up to 62 MB.

**Glow maps on compiled graphs work.** A graph that needs its own shader program was compared with the same surface as a plain material, both with a glow map: identical in the editor and in a Release package, in both renderers, without validation messages. By design the glow map belongs to the material, not to the graph, and multiplies the graph's emissive colour.

## 8. Pictures

| Comparison | Pictures | Result |
|---|---|---|
| C9 against C8 | 24: 12 scenes, Fidelity at Ultra and Performance at High | **Identical in every pixel** |
| Compiled graph against the same plain material, with a glow map | Editor and package, both renderers | Identical |
| Old project as it was against the same project upgraded | 12: 6 scenes of two projects, packaged | Identical. Before the texture fix, up to 0.14% of the pixels differed |
| Small driver limits simulated against real ones | 4 | Identical |
| Linux with a software driver against Windows | 6 | At most 0.25% of the pixels are more than 8 of 255 off, all on the animated character; mean difference 0.001 to 0.066 |
| The engine's own picture tests | 16 | Pass on Windows and on Linux |

Every one of these runs had the Vulkan validation layer loaded, except the graph comparison in the editor, and it reported nothing. The one known message is FSR 3.1's, see [hardware](#10-hardware). C8 compared the pictures with Universal and Foundations, and the differences explained there still hold, because C9 is identical to C8.

Nobody has judged real game content yet, only test scenes and the projects in [project validation](#23-closeout-project-validation).

## 9. Stability

Release builds. The packaged game changed its scene about every four seconds, and in between the quality, upscaler, GI, shadow size and window size, with moving cameras and lights, a character and up to four camera views. In the editor, automation opened, edited, played, saved and resized.

| Run | Length | Scene loads | Result |
|---|---|---|---|
| Package, Fidelity | 60 min, 4.5 million frames | 855 | No error, clean end |
| Package, Fidelity and Performance | 20 min each | 285 each | No error, clean end |
| Package, Performance, FSR 1 and FSR 3.1 switched as well | 20 min | 285 | No error, clean end |
| Package with validation, both renderers and without ray tracing | 5, 5, 3 and 3 min | 181 in the first three | Nothing reported but FSR 3.1's known message |
| Editor, 120 scenes opened, 260 material edits, play, save | 10 min | 120 | No error |
| Editor with validation | 40 rounds | 40 | Nothing reported |
| Editor, project opened and closed | 6 times | | 6.7 s to open, 0.4 s to close, exit code 0 |

| Watched over the 60 minutes | First quarter | Last quarter |
|---|---|---|
| GPU memory, highest | 676 MB | 673 MB |
| Private memory, median | 1,068 MB | 1,134 MB |
| Working set, median | 423 MB | 490 MB |
| Handles, GDI and user objects | 904, 16, 30 | 906, 16, 30 |

- **GPU memory and descriptors do not grow.** All pools have a fixed size, and running out would have been an error.
- **Main memory rose slowly,** by about 1 MB each minute after the first 20 minutes. This is explained and is not a leak, see [memory over time](#21-closeout-memory-over-time).
- **Frame spikes:** in the 20-minute runs every frame over 100 ms belongs to a scene load, most of them of the scene with 5,000 objects and inline layers. No spike came from drawing, a changed setting or a pipeline. One frame took 2.7 s, when the GI pipelines were compiled for the first time on this computer. The 60-minute run cannot say anything about spikes: builds ran beside it.
- **The first two 20-minute runs never used FSR,** because of a mistake in my test script. It was corrected for the 60-minute run and the third 20-minute run.
- The editor's memory levels off at 900 MB since the undo fix.

## 10. Hardware

| Platform | State |
|---|---|
| Windows 11, NVIDIA RTX 4090 24 GB | **Tested** in every way described here |
| The same without ray tracing (`HEPHAESTUS_DISABLE_RAY_TRACING=1`) | **Tested**: pictures, validation, long run. This checks the fallback, not another card |
| AMD on Windows | **Not tested.** Foundations' author ran FSR on an AMD integrated GPU before the merge |
| Intel on Windows | **Not tested** |
| Cards with 8 GB or less | **Not tested.** The largest measured use was 759 MB, in the long run with windows up to 3,278 pixels wide at Ultra with GI; see [memory](#6-memory) |
| Linux, software driver | **Tested in part:** Ubuntu 24.04, GCC 13, Mesa llvmpipe, without the editor. It builds, all 129 tests pass (one, which compares times, only when nothing else runs beside it), among them all picture tests, and a Release package draws three scenes in both renderers with a clean validation layer. Its pictures differ from Windows by at most 0.07 of 255 on average |
| Linux, real graphics card, and the editor on Linux | **Not tested** |
| macOS | **Not tested.** The preset exists and nobody has built it since the merge |

This computer has one graphics card and no integrated GPU, and no Mac is available.

**What is needed elsewhere is prepared.** [`tools/gpu_validation`](../../tools/gpu_validation/README.md) makes a folder that needs no installation: a packaged game with ten test scenes, the engine's picture tests, the Vulkan validation layer, a script and reference pictures. One command checks pictures, validation, every quality profile, the upscalers, speed, memory, the pipeline cache and a longer run, and writes one zip with `results.json`, a readable report and the hardware capabilities. It was run twice on this computer: 58 game starts and the 16 picture tests, with nothing to report. A wrong picture and a missing validation layer were given to it on purpose, and it reported both. The finished package is 35 MB as a zip, was unpacked elsewhere and run again, and is not in Git: `D:/OlympusGames/build/consolidation/hephaestus-gpu-validation.zip`.

**What could differ on other hardware**, from reading the code:

- *Memory:* the sun shadow atlas has 67 MB at High and 268 MB at Ultra, even if the sun is ray traced. On 8 GB cards Ultra at 4K with GI is the case to watch.
- *Ray queries* are used in the fragment shader when available. Intel and older AMD cards may be much slower there. The profiles do not know the vendor; `HEPHAESTUS_DISABLE_RAY_TRACING=1` or the settings turn it off.
- *Number of textures:* of 202 Windows drivers in a public database, some allow 200 images and 64 samplers. Every macOS report allows 256 images or fewer, and nearly all allow 16 samplers. The engine now uses descriptor pools with separate limits there. LunarG's desktop baseline of 2024 was simulated on this computer and is clean in both renderers. The baseline of 2022 is not enough, and the log says so.
- *FSR 3.1:* AMD's library declares one of its images (`rw_luma_history`) with another format than it has, which Vulkan calls undefined. The validation layer reports it on this card too. It is inside AMD's signed file and cannot be fixed here. On the simulated baseline a second message says that the output format needs a feature the baseline does not promise.
- *Depth formats* are asked for, not assumed. Subgroup operations are not used.

## 11. Integration audit

| Area | Result |
|---|---|
| Branches | Every branch on origin is contained, except `HTML-UI` (3 commits, January 2026, a removed HTML editor), `feature/steam-assets` (2, store pictures only) and **`feature/unreal-bridge`** (2, separate as decided) |
| Names | All tests, build targets, options, environment variables, automation tools, module functions, Lua functions, command-line options, editor actions and panels of both parents were compared by script. Nothing is missing without a replacement |
| Replaced | `RenderQualityTests` by `GraphicsSettingsTests`. The settings `upscaling`, `upscaler`, `targetFps`, `dynamicMin` and `meshDetail` by graphics settings, imported from both old files. `FrameSceneAdapter` by `SceneSync` and `FrameSync` |
| Shaders and materials | Interface version 5, material format 3. Older files are read; programs of older packages are compiled again |
| Scenes, prefabs, projects | Two projects from C4 and C7 were opened without and with the upgrade, played and packaged, with validation. The packages draw the same pictures |
| Graphics settings | `graphics.ini` and old project settings are imported once, tested |
| Plugins, game modules, runtime UI, Animation, Sequencer | Their test suites pass in Release and Debug. No sequence was made by hand in C9 |
| Editor and package | Same pictures for the same scene (at most 2 of 255, C8) |
| Renderer choice, profiles | Every profile in both renderers was drawn with validation, and switched every few seconds in the long run |
| Hardware detection | Adapter list, ray queries and memory are reported. Adapter choice corrected, see above |
| Cleanup | Clean end after every run, no Vulkan object left when the editor closes |
| Packaging | Release and Development packages build and run. 27.6 MB without scenes |
| Modeler | See [Modeler](#14-modeler) |

**Still excluded:** Unreal Bridge (it conflicts in six files at present: the changelog, `CMakeLists.txt`, two documents, and `AssetIntake.cpp` with its test), `HTML-UI`, and the store pictures.

## 12. Open defects

| Defect | Effect | Origin |
|---|---|---|
| Glow maps are not saved for materials set on the entity itself, not reachable through automation, and not imported from glTF | The feature works for material files only | Foundations |
| Child lights use their local position | A light parented to a moving object stays behind | Both |
| Environment and ProbeVolume components are left out of prefabs | They have to be added again | Both |
| FSR 3.1 writes to an image declared with the wrong format | None seen on this card, undefined in principle. Inside AMD's library | Foundations |
| 5,000 objects with layers written into the scene take 0.25 s to load | A visible pause at scene changes; material files avoid it | Foundations |

Two entries of the first version are gone: the growing GPU memory was not a defect of the engine, and the upgrade on Linux is fixed.

## 13. Performance exceptions

**Accepted** on 31 December 2026. They stay documented here with threshold, absolute cost, cause and justification. The thresholds were not changed and still apply to later work. The figures come from the repeated runs.

The original thresholds, against Universal: GPU frame, frame time, main pass and render CPU +3%, slowest 1% of frames and GPU memory +5%.

| # | Exception | Threshold | Relative | Absolute | Cause and justification |
|---|---|---|---|---|---|
| 1 | Render CPU alone, without synchronisation | +3% | Up to +10% (Transparent), Static +6.5 to +8%, Materials +3.5%, Mixed +3 to +5%, Outdoor +2 to +3% | 0.004 to 0.017 ms | Work moved here from synchronisation, which became faster. Both together are at most +3.6%, 0.007 ms. Two series of the same build differ by 6 to 9% |
| 2 | Frame time of layered scenes (Mix, Complex) | +3%, slowest 1% +5% | +3 to +11%, slowest 1% up to +14% | 0.02 to 0.08 ms with 5,000 materials | They draw something Universal does not. Without layers the same number of materials takes no longer. Files instead of inline materials avoid most of it |
| 3 | Main pass of Mixed 5,000 in Performance at 1080p | +3% | +9.5% in 8 rounds, +5% before | 0.002 ms of 0.024 ms | The steps of the GPU clock are half as large as the difference. The whole GPU frame is +0.3%. At 4K no main pass measured is above +0.4% |
| 4 | Slowest 1% at 4K: Lighting in Fidelity, Outdoor in Performance | +5% | +7.5%, +5.1% | 0.064 ms, 0.059 ms | New in C9. Lighting's median is 6% faster, so the distance grows while the frame does not get slower than 0.92 ms. **The cause was not found.** At 1080p both are within the limit |

**The two variations asked about are not regressions:**

- **Sun shadow pass.** It takes 0.359 to 0.431 ms depending on the window size, with the same shadow map. Universal varies in the same way (0.359 to 0.422 ms). The means are 0.391 and 0.386 ms, +1.3%. The likely cause is where the driver places the image in memory; that was not proven.
- **GPU time of Mixed 5,000.** 0.115 to 0.139 ms against 0.105 to 0.137 ms in Universal over eight window sizes, means 0.122 and 0.121 ms. With 8 rounds the difference is -8.4% in Fidelity and +0.3% in Performance.

Outdoor was +4.6% in a series of 3 rounds and is +0.8% and +0.3% with 8. Series of 3 rounds are not enough to judge 3%.

## 14. Modeler

The original repository was not changed. [MODELER_C8.md](MODELER_C8.md) has every number. To move Modeler to this engine:

1. After the merge, note the merge commit on main. A pin on this branch would be lost if the branch is deleted.
2. In Modeler, on a new branch from e81dfb8 with nothing uncommitted:

   ```text
   git submodule update --init external/Hephaestus-Engine
   git -C external/Hephaestus-Engine fetch origin
   git -C external/Hephaestus-Engine checkout <merge commit>
   git apply external/Hephaestus-Engine/docs/universal-rendering/modeler-c8.patch
   cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DHEPHAESTUS_QT_ROOT=C:/Qt
   cmake --build build --config Release
   ctest --test-dir build -C Release
   ```

3. Look at one real document, with *View > Ray-Traced Lighting* off and on.
4. Commit the submodule and the six files under `src/` **together**: neither builds without the other.
5. `HephaestusFoundation` and `HephaestusQtViewport` stay the only engine libraries it links. Its README says that the pinned engine lacks them; that paragraph can go.

**To go back,** revert that commit. The submodule returns to 158129bf, which is what e81dfb8 pins. The comparisons here used 971d813, seven commits later on the same line.

The patch was checked again on 31 December 2026: it applies to a fresh clone of e81dfb8 without changes.

**Decision implemented:** ray-traced lighting is off while modelling, and the menu entry turns on what the original drew with. At equal settings the consolidated engine needs 6 to 49% less CPU and 9 to 67% less GPU time, except for a mesh of 16,000 faces, which is equal. Of the GPU memory, the architecture saves 156 MB with 25 objects (387 to 232 MB) and turning the light off another 122 MB. The final engine was built into the isolated copy again: its 2 tests and all 49 checks of its real window pass.

## 15. Migration

| What | How |
|---|---|
| Projects from before | Open them. The editor offers to upgrade files to the `.he*` names. Without the upgrade they work as before |
| Upgrade | One transaction with a backup in `.hephaestus/transactions/`. **Commit the project first:** the older engine cannot read upgraded files |
| Graphics settings | Imported once into `.hephaestus/graphics.json`. `graphics.ini` is kept. A newer `graphics.json` is never overwritten |
| Light shadows | New lights have a shadow strength of 1.0. Stored lights keep their value, those without one keep 0.7 |
| Ray-traced GI | Existing projects keep what they had |
| Materials with layers on many objects | Put them into `.hematerial` files, see [layered materials](#7-layered-materials) |
| Applications with a `FrameScene` | `CreateRenderer`, `SyncFrameScene`, then `RenderFrame`. See the [note on frame scenes](../code-notes/frame-scene.md) |
| Tests and scripts | `HEPHAESTUS_USER_DATA_ROOT` for editor, launcher and tests, `--user-data <dir>` for Release packages |

## 16. Merging and rolling back

**Before:** CI runs only for main and pull requests. Its configuration without Qt was built and tested on this computer instead: 130 of 130 tests pass, also in a fresh clone without a Vulkan driver. The configuration with Qt passes 135 of 135 in Release and in Debug. CI uses Visual Studio on windows-2022 and Qt 6.10.2, so its first run can still find something.

1. The commits are on `origin/integration/renderer-consolidation`.
2. Open a pull request to main. CI then runs for the first time, see [CI](#20-closeout-ci).
3. Merge with a merge commit (`--no-ff`), not a squash. The stages stay searchable, and the whole can be taken back with one command. main is an ancestor, so there is nothing to resolve.
4. Tag main before and after (for example `pre-consolidation`, `renderer-consolidation-1.0`).
5. Move Modeler, then merge Unreal Bridge on its own.
6. Keep `feature/universal-rendering` and `fix/no-qt-lottie` until the first release after the merge.

**Rolling back**

| When | How |
|---|---|
| Before other work lands on main | `git revert -m 1 <merge>`, or a new branch from the tag |
| Later | Fix forward. If one stage is at fault, `git bisect` over the stage commits finds it; the stages are listed in the status document |
| Projects already upgraded | Restore the backup in `.hephaestus/transactions/`, or the project's own commit from before |
| Modeler | Revert its commit with the submodule and the patch, see [Modeler](#14-modeler) |

A revert of the merge also means that merging the same branch again later needs a revert of that revert.

## 17. Technical debt

- `EngineFrameRenderer.cpp` has 11,046 lines. Volumetrics should add its passes as files of their own.
- The sun shadow atlas is allocated when the sun is ray traced and the map is not needed (67 to 268 MB).
- Inline materials are compared by value every frame. A change counter on the component would make it free; it is not needed below several thousand layered objects.
- An edited mesh is uploaded whole.
- Renderer diagnostics and material graphs are part of Foundation (0.5 MB of a host's program).
- The validation script has not been run on Linux or macOS.

## 18. Volumetrics

The [plan](ATMOSPHERE_AND_VOLUMETRICS_PLAN.md) was revised for this engine, in a copy on this branch. Your original in the other checkout is unchanged. **Nothing blocks the start of V0.** What was missing before now exists: sampled scene depth, separate passes, motion vectors and history resets, camera views, the light grid, and settings in one table.

| Step | Genuinely needed first |
|---|---|
| V0 | The merge, and your approval of the revised plan |
| V1 | A render pass file of its own instead of more code in `EngineFrameRenderer.cpp`; a decision how fog time behaves while the game is paused |
| V2 | The volume's history joined to the existing reset function; its targets created on demand, like bloom |
| V3 | Results from a second graphics card, because froxel sizes are chosen by cost |

Room in memory: Fidelity at 4K uses 352 to 392 MB, 49 to 82 MB less than Universal. Fog as planned fits into what the consolidation saved.

## 19. Not checked

- Any graphics card but this one, Linux beyond what the table in [hardware](#10-hardware) says, and macOS.
- A person working in the editor or Modeler for hours. The long editor run used automation.
- A real game: no game project was on this computer, on the network share or in the repository's branches. See [project validation](#23-closeout-project-validation).
- Sound, input devices and networking under load.
- Why four textured layers cost 0.013 ms more than in C7 in Standard Performance.

## 20. Closeout: CI

The result is on [pull request 26](https://github.com/Olympus-Game-Studios/Hephaestus-Engine/pull/26). **The merge waits for both jobs.** The first run on 31 December 2026 did not start: GitHub reported that the account is locked because of a billing issue.

**What the configuration covers.** `.github/workflows/ci.yml` has two jobs on windows-2022, for main and for pull requests to it:

| Job | Builds | Tests |
|---|---|---|
| Runtime and tests (no Qt) | Release without the editor, Visual Studio 2022. Checks that the game does not need Qt | All of this configuration |
| Editor and tests (Qt) | The preset `windows-release` with Qt 6.10.2 | All of this configuration, editor tests included |

- **Four tests skip themselves there** because the machines have no GPU: StandaloneHost, TemporalMotion, RenderRegression and UIRenderTarget. CI therefore says nothing about pictures. They were run on this computer and on Linux with a software driver.
- **Debug, Linux and packaging are not in CI.** Debug and Linux were tested by hand.
- **Main itself is red:** its last runs, on 18 November 2026, failed in both jobs in the step *Test*. The last success was on 7 November. The cause is one test, RuntimeSceneLifecycle, which this branch still had: the temporary folder of the CI machine has a short name (`RUNNER~1`), scenes store the full one on purpose, and three checks compared the two. They now expect the full path, as the others in that test do. With such a folder all tests pass here, 130 and 135.

**The same configurations on this computer**

| | Result |
|---|---|
| No Qt, fresh clone, no Vulkan driver, as in CI | 130 of 130, with 4 skipped |
| With Qt, no Vulkan driver | 135 of 135, with 4 skipped |
| With Qt, with the graphics card, after the closeout | 135 of 135 in Release and in Debug, none skipped |
| Linux, GCC 13, Mesa llvmpipe | 129 of 129, see below |

**The two failures on Linux:**

| Test | Cause | Solution |
|---|---|---|
| ProjectUpgrade | **A fault in the engine.** Paths written on Windows (`assets\models\Crate.obj`) were not recognised | Fixed in `ProjectUpgrade.cpp` |
| AppPaths | The test expected the Windows folder | On other systems it now expects exactly the folder the engine uses there. The Windows check is unchanged |

**Four tests measure time and failed at times when others ran beside them:** FrameSync once on Linux, AnimationEditing and SequencerUi in Debug on Windows. SceneLoadScaling works the same way. They pass alone, and CTest now runs them alone. Their limits are unchanged. CI runs one test at a time anyway, but its machines are slower than this one, so these are the first to look at if CI fails.

## 21. Closeout: memory over time

### Main memory

The packaged game was measured on its own in each condition, then with a counter in every allocation.

| Condition | Length | Private memory |
|---|---|---|
| Scene standing still | 39 min | 486 MB, flat |
| The same with the benchmark recorder | 39 min | +6 MB |
| 2,122 scene loads, nothing else | 39 min | 795 to 790 MB |
| Settings changed, nothing else | 39 min | No growth |
| 554 scene loads and changed settings together | 39 min | 973 to 1,077 MB, then back to 1,000 and 889 MB by itself |
| About 2,600 scene loads and changed settings, as fast as possible, more than three times those of the long C9 run | 37 min | 967 to 1,012 MB in the first half, 985 MB at the end. Working set constant at 432 MB from the tenth minute |

| Counted in every allocation | Scene loads | Loads and settings |
|---|---|---|
| Living blocks after each round | 37,580, always the same | 54,042, always the same |
| Their size | 32.33 MB, always the same | 37.2 to 37.9 MB |
| Reserved by the Windows heap | 320 to 375 MB | |

**No leak.** The rise in the long C9 run had two causes:

1. **The measurement.** The benchmark recorder keeps 8 bytes for every frame, and the run had 4.5 million frames. Only games started with a benchmark option do this.
2. **The Windows heap** keeps freed memory for later and returns it at its own time. The engine's living memory does not change.

The 0.7 MB in the last column are lists with a fixed limit: visibility stamps (views times objects) and the log's last lines. Textures, GPU allocations and handles stay constant. Nothing needed fixing, so no regression test was added.

### GPU memory when resizing

**It was not memory.** Only one figure rises: *Dedicated Usage* in Windows' process counters, which Task Manager shows. Everything else stays:

| Resized 1,000 times | Dedicated Usage | Committed | The engine's own allocations |
|---|---|---|---|
| Packaged game, two sizes | 173 to 207 MB | 243.1 MB, constant | 106.273 MB, constant |
| Packaged game, always another size | 173 to 212 MB | 243.1 MB, constant | 106.273 MB, constant |
| Editor, two sizes | 144 to 257 MB | 212.5 to 228.6 MB, then constant | 81.654 MB, constant |
| Editor, always another size | 145 to 242 MB | the same | 81.654 MB, constant |
| Modeler, two sizes | 175 to 312 MB | 241.8 to 243.8 MB, then constant | 95.819 MB, constant |
| Modeler, always another size | 175 to 268 MB | the same | 95.819 MB, constant |

The editor's step of 16 MB is one block of the allocator, taken once.

**The evidence that it comes from outside the engine:** a program of its own with only Win32 and Vulkan, without any engine code, does the same. After about 20,000 swapchains Dedicated Usage showed 1,789 MB. At the same time the process had 110 MB committed, DXGI reported a constant 68.3 MB, and the whole card, asked through NVIDIA's own interface, stayed between 2.2 and 2.6 GB. The figure remained after the device was destroyed and nothing was committed. The same program with Direct3D 11 does not show it.

So each replaced Vulkan swapchain adds to this counter without occupying memory. Whether Windows or NVIDIA's driver counts wrongly is **not known**, nor whether other cards do it. The audit of swapchain, images, views, descriptors, temporal targets and delayed destruction found nothing that remains. **Use Committed or the engine's own figure to judge memory after resizing.**

## 22. Closeout: dynamic resolution

A Release package at 1440p with a limit of 7.5 ms for each frame. Between seconds 5 and 14 a scene of 120 transparent layers over the whole picture was switched on.

| Checked | Result |
|---|---|
| Reduction | From 1.0 to 0.76 to 0.80 within one second |
| Stability under load | Standing still 0.72 to 0.80, with 4 changes in 6 seconds. With a moving camera down to 0.56 |
| Frame time | 95% of frames need 7.0 to 7.5 ms on the GPU |
| Recovery | Full size within 0.13 s after the load ends |
| Limit | A target that cannot be reached stops at the set minimum, 0.5 |
| Upscalers and renderers | Engine, FSR 1 and FSR 3.1, in both renderers |
| Memory | Constant. The targets keep their full size and only the part drawn into changes, so nothing is allocated |
| History and motion vectors | With a moving camera at least 49.6 dB against native resolution, the same as the fixed Quality and Performance modes. A change of scale causes no larger step between two pictures than a fixed scale has. The one frame in which the load is switched has 37 dB, with fixed scales too |
| Validation | Only FSR 3.1's known message |

FSR 1 has one small visible step when it switches on (0.29 of 255 on average), because it does nothing at full size. Dynamic resolution was tested with an artificial load on a fast card. A slow card remains to be tested.

## 23. Closeout: project validation

**No real game project was available:** none is on this computer or the network share, and the branches of the repository hold only engine code. Two projects in the format of main were therefore put together in separate folders from main's own test project and content. No original was changed.

| Project | Content | Editor | Packages |
|---|---|---|---|
| First-person game | The FPS plugin with its test level: walking, jumping, shooting, reloading, changing weapons, looking | Upgraded, played, stopped, saved. No script error, clean validation | Release in Fidelity, in Performance and with Quality upscaling, and Development. All ran and ended normally, no warning, clean validation |
| Technology scenes | An HDR environment with reflections, a scene with many materials, a character imported from FBX with four animations | Upgraded, imported, played, saved. Clean validation | Both renderers, clean validation. The pictures were looked at and are right |

Large scenes and thousands of materials are covered by the benchmark scenes in [performance](#5-performance) and [stability](#9-stability).

- **Older projects allow only Standard Fidelity.** Asking such a package for Performance ends with a message, by design. Tick it in *Project Settings > Graphics*.
- **Validation stops a Release package when references are missing.** Main's test project has some, partly on purpose. These files were left out of the copy.
- These packages were made with the command-line tool, which cannot compress textures and says so. Compressed packages were tested with the other scenes.
- **What this does not show:** a finished game of someone else, with its own plugins and content.

## 24. Closeout: damaged compressed textures

**The defect.** AMD's BC7 encoder fills shared tables when it is first used, but marks them ready before they are. If a program compressed several textures at the same moment, the first ones were made with incomplete tables and got a few wrong 4 x 4 blocks, up to 75 of 255 off, most visible in flat areas. They differed each time. The editor compresses in the background, several at once, keeps the results in the project's cache, and packaging copies them from there.

| | |
|---|---|
| **Affected** | Editors built from 535e056 (2 December 2026) up to, not including, b0ebafe (31 December 2026), and the packages and project caches they made. That is the Foundations line: `feature/rendering-foundations`, `feature/game-modules`, `feature/ui-vector-paths`, `fix/no-qt-lottie`, and this branch before b0ebafe |
| **Not affected** | main and everything released from it: it has no texture compression. Packages from the command-line tool, which does not compress. Source images and `.hetexture` assets, which are kept without loss |
| **Formats** | BC7 only: colour, packed masks and object-space normals. BC4, BC5 and BC6H (grey masks, normal maps, HDR and skies) do not use these tables |

**Recovery**

1. Open the project in an editor with the fix. Nothing has to be deleted. The version of the encoder is part of the name of each cached texture and was raised from 1 to 2, so old ones are never read again and every texture is compressed anew.
2. Package again and replace **the whole folder** of the game. The compressed copies are the `*.hctex` files, or `*.htex` in packages from early December.
3. To free the space of the old cache, `.hephaestus/ddc/texture` in the project may be deleted.

**A package cannot repair itself.** Games read the compressed files as they are, and a wrong block is still a valid block. No released game was replaced or published again; which ones are affected follows from the engine commit they were built with.

**The test** (`TextureBuild`) packages 16 textures at the same time through the function the editor's packaging uses, reads the packaged files and compares them with one compressed alone and with the pixels of the source image. The test picture is reproduced exactly by a correct encoder, so the limit is 0. Without the fix 11 to 14 of the 16 are wrong in each of five runs, with it none, on Windows and Linux. It also checks that a texture cached by version 1 is not found.

## 25. Recommendation and tasks after the merge

**Merge into main as soon as both CI jobs pass,** with a merge commit. Nothing found in the closeout speaks against it: the two growing memory figures are explained and are not leaks, dynamic resolution works, projects from main open, play and package, and the four performance exceptions are accepted.

**This does not make the engine ready for a public release.** It has run on one graphics card.

**After the merge**

1. Tag main, then move Modeler with the steps in [Modeler](#14-modeler).
2. Merge Unreal Bridge on its own.
3. **Before a public release:** the validation package on AMD, on Intel, on a card with 8 GB or less, and on Linux with a real card. It stays at `D:/OlympusGames/build/consolidation/hephaestus-gpu-validation.zip`, with [instructions](../../tools/gpu_validation/README.md). A finished game should be tried too.
4. Package again what was built with an affected editor and published.
5. Add a Linux build and a job with a software Vulkan driver to CI. Both Linux faults and the picture tests would have been covered by it.
6. Close the [open defects](#12-open-defects): glow maps first, then child lights.
7. Volumetrics, V0, after your approval of the revised plan.
